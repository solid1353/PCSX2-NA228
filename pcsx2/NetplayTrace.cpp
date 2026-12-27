// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "NetplayTrace.h"
#include "NetplayMetrics.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/HW/GSTextureCache.h"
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
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>

#ifdef _WIN32
#include "common/RedtapeWindows.h"
#include <psapi.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <time.h>
#include <unistd.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace Netplay::Trace
{
	namespace
	{
		struct Header
		{
			char magic[8] = {'N', 'A', '2', '2', '8', 'N', 'E', 'T'};
			u64 frequency = GetTickFrequency(), start = GetCPUTicks(), dropped = 0;
		};

		struct Row
		{
			u64 ticks;
			u32 frame;
			Kind kind;
			u32 a, b, c, d;
		};
		static_assert(std::endian::native == std::endian::little && sizeof(Header) == 32 && sizeof(Row) == 32);

		u64 ResidentBytes()
		{
#ifdef _WIN32
			PROCESS_MEMORY_COUNTERS counters{};
			if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
				return counters.WorkingSetSize;
#elif defined(__APPLE__)
			mach_task_basic_info_data_t info{};
			mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
			if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS)
				return info.resident_size;
#elif defined(__linux__)
			if (auto file = FileSystem::OpenManagedCFile("/proc/self/statm", "r"))
			{
				unsigned long pages;
				const long page_size = sysconf(_SC_PAGESIZE);
				if (page_size > 0 && std::fscanf(file.get(), "%*s %lu", &pages) == 1)
					return u64(pages) * page_size;
			}
#endif
			return 0;
		}

		struct CPUCounters
		{
#ifdef __APPLE__
			// Mach CPU ticks wrap at 32 bits. Subtract in the same unsigned width.
			using SystemTicks = u32;
#else
			using SystemTicks = u64;
#endif
			SystemTicks total = 0, idle = 0;
			bool system_valid = false;
			std::optional<u64> process_ns;
			u32 processors = 0;
			u64 ticks = 0;

			static CPUCounters Read()
			{
				CPUCounters now;
#ifdef _WIN32
				now.processors = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
				FILETIME idle_time, kernel, user, created, exited;
				// GetSystemTimes includes idle in kernel time and only covers the calling group.
				if (GetActiveProcessorGroupCount() == 1 && GetSystemTimes(&idle_time, &kernel, &user))
				{
					now.total = std::bit_cast<u64>(kernel) + std::bit_cast<u64>(user);
					now.idle = std::bit_cast<u64>(idle_time);
					now.system_valid = true;
				}
				if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
					now.process_ns = (std::bit_cast<u64>(kernel) + std::bit_cast<u64>(user)) * 100;
#elif defined(__APPLE__)
				const long processor_count = sysconf(_SC_NPROCESSORS_ONLN);
				if (processor_count > 0)
					now.processors = static_cast<u32>(processor_count);
				if (const host_t host = mach_host_self())
				{
					host_cpu_load_info_data_t info{};
					mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
					if (host_statistics(host, HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&info), &count) == KERN_SUCCESS)
					{
						now.idle = info.cpu_ticks[CPU_STATE_IDLE];
						now.total = now.idle + info.cpu_ticks[CPU_STATE_USER] + info.cpu_ticks[CPU_STATE_SYSTEM] +
							info.cpu_ticks[CPU_STATE_NICE];
						now.system_valid = true;
					}
					mach_port_deallocate(mach_task_self(), host);
				}
				timespec cpu{};
				if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu) == 0)
					now.process_ns = static_cast<u64>(cpu.tv_sec) * 1000000000 + static_cast<u64>(cpu.tv_nsec);
#endif
				now.ticks = GetCPUTicks();
				return now;
			}

			void Encode(const CPUCounters& previous, Row& row) const
			{
				if (!previous.ticks || ticks <= previous.ticks || processors != previous.processors)
					return;

				// Both shares use the preceding sample interval. Zero means unavailable.
				const auto encode_share = [](u64 used, double capacity) {
					return 1u + static_cast<u32>(std::min(static_cast<double>(used) / capacity, 1.0) * 1000.0 + 0.5);
				};
				if (system_valid && previous.system_valid)
				{
					const SystemTicks elapsed = total - previous.total;
					const SystemTicks idle_delta = idle - previous.idle;
					if (elapsed && idle_delta <= elapsed)
						row.c = encode_share(elapsed - idle_delta, static_cast<double>(elapsed));
				}
				if (processors && process_ns && previous.process_ns && *process_ns >= *previous.process_ns)
				{
					const double seconds = static_cast<double>(ticks - previous.ticks) / static_cast<double>(GetTickFrequency());
					row.d = encode_share(*process_ns - *previous.process_ns, seconds * 1.0e9 * processors);
				}
			}
		};

		struct Writer
		{
			Header header;
			FileSystem::ManagedCFilePtr file;
			Threading::Thread thread;
			std::mutex mutex;
			std::condition_variable wake;
			bool stopping = false;
			MemoryRange process, graphics;
			std::atomic<u64> latest_graphics{0};

			// Producers reserve a slot, then publish it. Only the writer touches the file.
			static constexpr u32 CAPACITY = 8192;
			std::array<Row, CAPACITY> rows;
			std::array<std::atomic<bool>, CAPACITY> ready{};
			alignas(64) std::atomic<u32> head{0};
			alignas(64) std::atomic<u32> tail{0};
			std::atomic<u64> drops{0};
			std::atomic<u32> frame{~0u};

			bool Push(const Row& row)
			{
				u32 pos;
				for (;;)
				{
					const u32 first = tail.load(std::memory_order_acquire);
					pos = head.load(std::memory_order_relaxed);
					if (pos - first >= CAPACITY)
					{
						drops.fetch_add(1, std::memory_order_relaxed);
						return false;
					}
					if (head.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
						break;
				}
				rows[pos % CAPACITY] = row;
				ready[pos % CAPACITY].store(true, std::memory_order_release);
				return true;
			}

			void Run()
			{
				Threading::SetNameOfCurrentThread("Netplay Trace");
				bool failed = false;
				bool sampled = false;
				CPUCounters previous_cpu;
				for (;;)
				{
					std::unique_lock lock(mutex);
					wake.wait_for(lock, std::chrono::milliseconds(250), [&] {
						return stopping || (!sampled && frame.load(std::memory_order_relaxed) != ~0u);
					});
					const bool last = stopping;
					lock.unlock();
					const u32 current = frame.load(std::memory_order_relaxed);
					if (current != ~0u)
					{
						sampled = true;
						const u64 rss = ResidentBytes();
						process.Add(rss);
						const CPUCounters cpu = CPUCounters::Read();
						Row row{cpu.ticks, current, Kind::Memory, static_cast<u32>(rss >> 10),
							static_cast<u32>(latest_graphics.load(std::memory_order_relaxed) >> 10), 0, 0};
						cpu.Encode(previous_cpu, row);
						// A dropped row must not shorten the interval reported by the next row.
						if (Push(row))
							previous_cpu = cpu;
					}
					u32 pos = tail.load(std::memory_order_relaxed);
					const u32 limit = head.load(std::memory_order_relaxed);
					while (pos != limit)
					{
						const u32 at = pos % CAPACITY;
						u32 count = 0;
						while (pos + count != limit && at + count < CAPACITY && ready[at + count].load(std::memory_order_acquire))
							++count;
						if (!count)
							break;
						if (failed || std::fwrite(&rows[at], sizeof(Row), count, file.get()) != count || std::fflush(file.get()))
						{
							if (!failed)
								Console.Warning("Netplay: network trace write failed.");
							failed = true;
							header.dropped += count;
						}
						for (u32 i = 0; i < count; ++i)
							ready[at + i].store(false, std::memory_order_relaxed);
						pos += count;
						tail.store(pos, std::memory_order_release);
					}
					if (last)
						break;
				}
				header.dropped += drops.load();
				if (std::fseek(file.get(), 0, SEEK_SET) || std::fwrite(&header, sizeof(header), 1, file.get()) != 1 || std::fflush(file.get()))
					Console.Warning("Netplay: could not finalize network trace.");
			}
		};

		// Exclusive access only at session boundaries, never during a disk write.
		std::shared_mutex s_lifetime;
		std::unique_ptr<Writer> s_writer;
		std::atomic<Common::Timer::Value> s_session_start{0};

		u32 Microseconds(Common::Timer::Value duration)
		{
			return static_cast<u32>(std::min(Common::Timer::ConvertValueToMilliseconds(duration) * 1000.0, double(UINT32_MAX)));
		}
	} // namespace

	void Start(const std::string& path)
	{
		std::unique_ptr<Writer> writer(new (std::nothrow) Writer);
		if (writer)
			writer->file = FileSystem::OpenManagedSharedCFile(path.c_str(), "wb", FileSystem::FileShareMode::DenyWrite);
		if (!writer || !writer->file || std::fwrite(&writer->header, sizeof(Header), 1, writer->file.get()) != 1 ||
			std::fflush(writer->file.get()) || !writer->thread.Start([ptr = writer.get()] { ptr->Run(); }))
		{
			Console.Warning("Netplay: could not start network trace.");
			return;
		}
		std::unique_lock lock(s_lifetime);
		s_writer = std::move(writer);
		s_session_start.store(Common::Timer::GetCurrentValue(), std::memory_order_relaxed);
	}

	void Stop(MatchMetrics* metrics)
	{
		std::unique_lock lock(s_lifetime);
		s_session_start.store(0, std::memory_order_relaxed);
		auto writer = std::move(s_writer);
		lock.unlock();
		if (!writer)
			return;
		{
			std::lock_guard guard(writer->mutex);
			writer->stopping = true;
		}
		writer->wake.notify_one();
		writer->thread.Join();
		if (metrics)
		{
			metrics->process_bytes = writer->process;
			metrics->graphics_bytes = writer->graphics;
		}
	}

	void Frame(u32 frame)
	{
		std::shared_lock lock(s_lifetime, std::try_to_lock);
		if (!lock || !s_writer)
			return;
		const bool first = frame == 0 && s_writer->frame.load(std::memory_order_relaxed) == ~0u;
		s_writer->frame.store(frame, std::memory_order_relaxed);
		if (first)
			s_writer->wake.notify_one();
	}

	void Event(Kind kind, u32 a, u32 b, u32 c, u32 d)
	{
		std::shared_lock lock(s_lifetime, std::try_to_lock);
		if (lock && s_writer)
			s_writer->Push({GetCPUTicks(), s_writer->frame.load(std::memory_order_relaxed), kind, a, b, c, d});
	}

	bool Enabled()
	{
		return s_session_start.load(std::memory_order_relaxed) != 0;
	}

	Common::Timer::Value QueueDeviceChange()
	{
		if (!Enabled())
			return 0;
		Event(Kind::ControllerCost, static_cast<u32>(ControllerPhase::Notification), 1);
		return Common::Timer::GetCurrentValue();
	}

	void DequeueDeviceChange(Common::Timer::Value queued)
	{
		// A queued notification may outlive its match.
		const auto start = s_session_start.load(std::memory_order_relaxed);
		if (start && queued >= start)
		{
			const u32 us = Microseconds(Common::Timer::GetCurrentValue() - queued);
			Event(Kind::ControllerCost, static_cast<u32>(ControllerPhase::QueueLatency), 1, us, us);
		}
	}

	void ControllerCalls::Report(ControllerPhase phase) const
	{
		if (count)
			Event(Kind::ControllerCost, static_cast<u32>(phase), count, Microseconds(total), Microseconds(longest));
	}

	ControllerScope::ControllerScope(ControllerPhase phase)
		: m_phase(phase), m_start(Enabled() ? Common::Timer::GetCurrentValue() : 0)
	{
	}

	ControllerScope::~ControllerScope()
	{
		if (m_start)
		{
			const u32 us = Microseconds(Common::Timer::GetCurrentValue() - m_start);
			Event(Kind::ControllerCost, static_cast<u32>(m_phase), 1, us, us);
		}
	}

	void Correction(u32 first, u32 depth, const CorrectionCosts& costs)
	{
		std::shared_lock lock(s_lifetime, std::try_to_lock);
		if (!lock || !s_writer)
			return;

		// Keep the same send frame and tick even if another producer interleaves rows.
		const u64 ticks = GetCPUTicks();
		const u32 frame = s_writer->frame.load(std::memory_order_relaxed);
		const auto push = [&](Kind kind, Common::Timer::Value c, Common::Timer::Value d) {
			s_writer->Push({ticks, frame, kind, first, depth, Microseconds(c), Microseconds(d)});
		};
		push(Kind::Correction, costs.restore, costs.rerun);
		push(Kind::RestoreCost, costs.cpu_restore, costs.gs_drain);
		push(Kind::ExecutionCost, costs.reconstruction, costs.active_rerun);
		push(Kind::ServiceCost, costs.service, costs.cpu_capture);
	}

	void SampleGraphics()
	{
		std::shared_lock lock(s_lifetime, std::try_to_lock);
		if (!lock || !s_writer || !g_gs_device)
			return;
		u64 bytes = g_gs_device->GetPoolMemoryUsage();
		if (g_texture_cache)
			bytes += g_texture_cache->GetSourceMemoryUsage() + g_texture_cache->GetTargetMemoryUsage() +
				g_texture_cache->GetTotalHashCacheMemoryUsage();
		s_writer->graphics.Add(bytes);
		s_writer->latest_graphics.store(bytes, std::memory_order_relaxed);
	}
} // namespace Netplay::Trace
