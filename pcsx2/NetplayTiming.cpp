// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "NetplayTiming.h"
#include "NetplayFiles.h"
#include "NetplayTrace.h"
#include "MTGS.h"

#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/HostSys.h"
#include "common/Threading.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <zstd.h>

namespace NetplayTiming
{
	namespace
	{
		// File layout and interval ownership: docs/netplay_timing.md.
		struct Header
		{
			char magic[8] = {'N', 'A', '2', '2', '8', 'T', 'I', 'M'};
			u32 version = 1, header_size = 96, cpu_size = 208, gs_size = 112;
			u32 delay, cap_and_host;
			u64 frequency, start, end, cpu_count, gs_count, cpu_drops, gs_drops, errors;
		};

		struct Tick
		{
			u32 type = 1, frame, flags, remote_until, confirmed, corrections, max_depth, repeated;
			u64 begin, end, sample, deadline, wait_begin, wait_end, exec_begin, exec_end, rollback_inclusive;
			u64 ticks[static_cast<size_t>(CPU::Disabled)];
		};

		struct Graphics
		{
			u32 type = 2, ordinal, tick, frame, flags, presents, shaders, pipelines;
			u64 queued, start, vsync, end, present_begin, present_end;
			u64 ticks[static_cast<size_t>(GS::Work)];
		};

		static_assert(std::endian::native == std::endian::little);
		static_assert(sizeof(Header) == Header{}.header_size && sizeof(Tick) == Header{}.cpu_size &&
			sizeof(Graphics) == Header{}.gs_size);

		// One producer per ring. The consumer keeps ownership of its contiguous prefix
		// through compression, so even a stalled disk can only cost diagnostic records.
		template <typename Row>
		struct Queue
		{
			static constexpr u32 CAPACITY = 2048;
			std::array<Row, CAPACITY> rows;
			alignas(64) std::atomic<u32> head{0};
			alignas(64) std::atomic<u32> tail{0};
			u64 drops = 0;

			void Push(const Row& row)
			{
				const u32 pos = head.load(std::memory_order_relaxed);
				if (pos - tail.load(std::memory_order_acquire) == CAPACITY)
				{
					drops++;
					return;
				}
				rows[pos % CAPACITY] = row;
				head.store(pos + 1, std::memory_order_release);
			}
		};

		struct Recorder
		{
			Header header{};
			Queue<Tick> cpu;
			Queue<Graphics> gs;
			Threading::Thread writer;
			std::mutex mutex;
			std::condition_variable wake;
			bool stopping = false;
			std::FILE* file = nullptr;
			ZSTD_CCtx* compressor = nullptr;
			static constexpr u32 BATCH = 128;
			std::array<u8, ZSTD_COMPRESSBOUND(BATCH * sizeof(Tick))> compressed;

			~Recorder()
			{
				ZSTD_freeCCtx(compressor);
				if (file && std::fclose(file) != 0)
					Console.Warning("Netplay timing: file close failed.");
			}

			template <typename Row>
			void Drain(Queue<Row>& queue, u64& count, u64& lost)
			{
				u32 pos = queue.tail.load(std::memory_order_relaxed);
				const u32 limit = queue.head.load(std::memory_order_acquire);
				while (pos != limit)
				{
					const u32 at = pos % queue.CAPACITY;
					const u32 n = std::min({limit - pos, BATCH, queue.CAPACITY - at});
					if (header.errors)
						lost += n;
					else
					{
						const size_t size = ZSTD_compressCCtx(compressor, compressed.data(), compressed.size(),
							&queue.rows[at], n * sizeof(Row), 1);
						if (ZSTD_isError(size) || std::fwrite(compressed.data(), 1, size, file) != size || std::fflush(file))
						{
							lost += n;
							header.errors++;
							Console.Warning("Netplay timing: sidecar write failed.");
						}
						else
							count += n;
					}
					pos += n;
					queue.tail.store(pos, std::memory_order_release);
				}
			}

			void Run()
			{
				Threading::SetNameOfCurrentThread("Netplay Timing");
				for (;;)
				{
					std::unique_lock lock(mutex);
					const bool last = wake.wait_for(lock, std::chrono::milliseconds(500), [this] { return stopping; });
					lock.unlock();
					Drain(cpu, header.cpu_count, header.cpu_drops);
					Drain(gs, header.gs_count, header.gs_drops);
					if (last)
						break;
				}

				header.cpu_drops += cpu.drops;
				header.gs_drops += gs.drops;
				if (std::fseek(file, 0, SEEK_SET) || std::fwrite(&header, sizeof(header), 1, file) != 1 || std::fflush(file))
				{
					header.errors++;
					Console.Warning("Netplay timing: could not finalize header.");
				}
			}
		};

		std::unique_ptr<Recorder> s_recorder;
		Tick s_tick{};
		u32 s_ordinal, s_emulated_frame;
		u64 s_last_cpu, s_sample, s_deadline;
		bool s_correcting;

		Graphics s_graphics{};
		u64 s_last_gs;

		thread_local u32 s_graphics_wait_depth = 0;
		thread_local u64 s_graphics_wait_start = 0;
		thread_local u64 s_graphics_wait_ticks = 0;

		void ChargeCPU(u64 now)
		{
			const u64 elapsed = now - s_last_cpu;
			s_tick.ticks[static_cast<size_t>(cpu_phase)] += elapsed;
			if (s_correcting)
				s_tick.rollback_inclusive += elapsed;
			s_last_cpu = now;
		}

		void ChargeGS(u64 now)
		{
			if (gs_phase < GS::Work)
				s_graphics.ticks[static_cast<size_t>(gs_phase)] += now - s_last_gs;
			s_last_gs = now;
		}

		void FinishTick(u64 now, bool partial)
		{
			ChargeCPU(now);
			if (!s_tick.begin)
				return;
			s_tick.end = now;
			s_tick.flags |= (partial ? 1u : 0u) | (s_correcting ? 8u : 0u);
			if (s_tick.wait_begin && !s_tick.wait_end)
				s_tick.wait_end = now;
			s_recorder->cpu.Push(s_tick);
		}

		void FinishGraphics()
		{
			if (gs_phase == GS::Disabled)
				return;
			const u64 now = GetCPUTicks();
			ChargeGS(now);
			// A deferred present may arrive after the final VSync.
			s_graphics.flags |= 32;
			s_graphics.ordinal = s_ordinal + 1;
			s_graphics.frame = s_graphics.tick = ~0u;
			s_graphics.end = now;
			s_recorder->gs.Push(s_graphics);
			gs_phase = GS::Disabled;
		}
	} // namespace

	void Start(const std::string& recording, bool host, u32 delay, u32 cap)
	{
		if (s_recorder)
			return;

		std::unique_ptr<Recorder> recorder(new (std::nothrow) Recorder);
		if (recorder)
		{
			Header& header = recorder->header;
			header.frequency = GetTickFrequency();
			header.start = GetCPUTicks();
			header.delay = delay;
			header.cap_and_host = cap | (host ? 0x80000000u : 0u);
			recorder->compressor = ZSTD_createCCtx();
			recorder->file = FileSystem::OpenSharedCFile(Netplay::MatchFiles{recording}.Timing().c_str(), "wb", FileSystem::FileShareMode::DenyWrite);
		}
		if (!recorder || !recorder->file || !recorder->compressor ||
			std::fwrite(&recorder->header, sizeof(Header), 1, recorder->file) != 1 || std::fflush(recorder->file) ||
			!recorder->writer.Start([ptr = recorder.get()] { ptr->Run(); }))
		{
			Console.Warning("Netplay timing: could not start diagnostics, continuing the match.");
			return;
		}

		s_recorder = std::move(recorder);
		s_tick = {};
		s_ordinal = 0;
		s_correcting = false;
		s_sample = s_deadline = 0;
		s_last_cpu = GetCPUTicks();
		cpu_phase = CPU::Other;
	}

	void Stop()
	{
		if (cpu_phase == CPU::Disabled)
			return;

		const u64 now = GetCPUTicks();
		FinishTick(now, true);
		cpu_phase = CPU::Disabled;
		if (MTGS::IsOpen() && s_ordinal)
		{
			MTGS::RunOnGSThread(FinishGraphics);
			MTGS::WaitGS(false);
		}

		Recorder& recorder = *s_recorder;
		{
			std::lock_guard lock(recorder.mutex);
			recorder.header.end = now;
			recorder.stopping = true;
		}
		recorder.wake.notify_one();
		recorder.writer.Join();
		const Header& h = recorder.header;
		Console.WriteLnFmt("Netplay timing: cpu={} gs={} cpu_drops={} gs_drops={} errors={}",
			h.cpu_count, h.gs_count, h.cpu_drops, h.gs_drops, h.errors);
		s_recorder.reset();
	}

	void Switch(CPU phase)
	{
		ChargeCPU(GetCPUTicks());
		cpu_phase = phase;
	}

	GraphicsWait::GraphicsWait(bool active) : m_active(active)
	{
		if (m_active && s_graphics_wait_depth++ == 0)
			s_graphics_wait_start = GetCPUTicks();
	}

	GraphicsWait::~GraphicsWait()
	{
		if (m_active && --s_graphics_wait_depth == 0)
			s_graphics_wait_ticks += GetCPUTicks() - s_graphics_wait_start;
	}

	u64 GetGraphicsWaitTicks()
	{
		u64 ticks = s_graphics_wait_ticks;
		if (s_graphics_wait_depth > 0)
			ticks += GetCPUTicks() - s_graphics_wait_start;
		return ticks;
	}

	void Deadline(u64 target)
	{
		if (cpu_phase != CPU::Disabled)
			s_deadline = target;
	}

	void Sample()
	{
		if (cpu_phase != CPU::Disabled)
			s_sample = GetCPUTicks();
	}

	void Send(u32 frame, u32 remote_until, u32 confirmed, bool idle)
	{
		if (cpu_phase == CPU::Disabled)
			return;
		const u64 now = GetCPUTicks();
		FinishTick(now, false);
		s_tick = {};
		s_tick.frame = frame;
		s_tick.flags = (idle ? 2u : 0u) | (s_correcting ? 4u : 0u);
		s_tick.remote_until = remote_until;
		s_tick.confirmed = confirmed;
		s_tick.begin = now;
		s_tick.sample = s_sample;
		s_tick.deadline = s_deadline;
		s_deadline = 0;
	}

	void WaitBegin()
	{
		if (cpu_phase == CPU::Disabled)
			return;
		s_tick.wait_begin = GetCPUTicks();
	}

	void WaitEnd()
	{
		if (cpu_phase != CPU::Disabled)
			s_tick.wait_end = GetCPUTicks();
	}

	void CorrectionBegin()
	{
		if (cpu_phase != CPU::Disabled)
		{
			ChargeCPU(GetCPUTicks());
			s_correcting = true;
		}
	}

	void CorrectionEnd(u32 depth)
	{
		if (cpu_phase == CPU::Disabled)
			return;
		ChargeCPU(GetCPUTicks());
		s_correcting = false;
		if (depth)
		{
			s_tick.corrections++;
			s_tick.max_depth = std::max(s_tick.max_depth, depth);
			s_tick.repeated += depth;
		}
	}

	void ExecuteBegin(u32 frame)
	{
		if (cpu_phase == CPU::Disabled)
			return;
		Switch(CPU::Execute);
		s_emulated_frame = frame;
		s_tick.exec_begin = s_last_cpu;
	}

	void ExecuteEnd()
	{
		if (cpu_phase != CPU::Execute)
			return;
		Switch(CPU::Other);
		s_tick.exec_end = s_last_cpu;
	}

	void SilentFrame(u32 frame)
	{
		if (cpu_phase != CPU::Disabled)
			s_emulated_frame = frame;
	}

	void QueueVSync(u32* metadata, u32* clock)
	{
		if (cpu_phase == CPU::Disabled || !s_tick.begin)
		{
			metadata[0] = 0;
			return;
		}
		metadata[0] = ++s_ordinal;
		metadata[1] = s_tick.frame;
		metadata[2] = s_emulated_frame;
		const u64 now = GetCPUTicks();
		std::memcpy(clock, &now, sizeof(now));
	}

	void BeginVSync(const u32* flags, const u32* clock)
	{
		if (!flags[1])
			return;
		const u64 now = GetCPUTicks();
		if (gs_phase == GS::Disabled)
		{
			s_graphics = {};
			s_graphics.start = now;
			s_graphics.flags = 16;
			gs_phase = GS::Work;
		}
		s_graphics.flags |= flags[0];
		s_graphics.ordinal = flags[1];
		s_graphics.tick = flags[2];
		s_graphics.frame = flags[3];
		std::memcpy(&s_graphics.queued, clock, sizeof(u64));
		s_graphics.vsync = now;
	}

	void EndVSync()
	{
		if (gs_phase == GS::Disabled)
			return;
		const u64 now = GetCPUTicks();
		ChargeGS(now);
		s_graphics.end = now;
		s_recorder->gs.Push(s_graphics);
		Netplay::Trace::SampleGraphics();
		s_graphics = {};
		s_graphics.start = now;
	}

	void Switch(GS phase)
	{
		ChargeGS(GetCPUTicks());
		gs_phase = phase;
		if (phase == GS::Shader)
			s_graphics.shaders++;
		else if (phase == GS::Pipeline)
			s_graphics.pipelines++;
	}

	void BeginPresent()
	{
		if (gs_phase == GS::Disabled)
			return;
		Switch(GS::Present);
		if (!s_graphics.present_begin)
			s_graphics.present_begin = s_last_gs;
	}

	void EndPresent(bool presented)
	{
		if (gs_phase != GS::Present)
			return;
		Switch(GS::Work);
		s_graphics.present_end = s_last_gs;
		if (presented)
			s_graphics.presents++;
		else
			s_graphics.flags |= 64;
	}
} // namespace NetplayTiming
