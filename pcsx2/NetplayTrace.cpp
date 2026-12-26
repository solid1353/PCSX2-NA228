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

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>

#ifdef _WIN32
#include "common/RedtapeWindows.h"
#include <psapi.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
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

			void Push(const Row& row)
			{
				u32 pos;
				for (;;)
				{
					const u32 first = tail.load(std::memory_order_acquire);
					pos = head.load(std::memory_order_relaxed);
					if (pos - first >= CAPACITY)
					{
						drops.fetch_add(1, std::memory_order_relaxed);
						return;
					}
					if (head.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
						break;
				}
				rows[pos % CAPACITY] = row;
				ready[pos % CAPACITY].store(true, std::memory_order_release);
			}

			void Run()
			{
				Threading::SetNameOfCurrentThread("Netplay Trace");
				bool failed = false;
				bool sampled = false;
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
						Push({GetCPUTicks(), current, Kind::Memory, static_cast<u32>(rss >> 10),
							static_cast<u32>(latest_graphics.load(std::memory_order_relaxed) >> 10), 0, 0});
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
	}

	void Stop(MatchMetrics* metrics)
	{
		std::unique_lock lock(s_lifetime);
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
