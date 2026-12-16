// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "RollbackRAM.h"

#include "Common.h"
#include "Achievements.h"
#include "Recording/CaptureScript.h"
#include "RollbackSnapshot.h"
#include "vtlb.h"

#include "common/Console.h"

#include <algorithm>
#include <cstring>

namespace RollbackRAM
{
	using namespace vtlb_private;

	static_assert(RollbackSnapshots::CAPACITY <= 8 && VTLB_PAGE_SIZE == 4096);
	// A bit means this physical page may differ from that slot. A write dirties
	// every generation. Only a fresh copy or restoration can clear its own bit.
	alignas(64) u8 dirty_slots[Ps2MemSize::TotalRam / VTLB_PAGE_SIZE];
	alignas(64) u8 virtual_writes[VTLB_VMAP_ITEMS];
	bool tracking = false;

	static bool s_audit;
	static u8 s_known;
	static u8 s_target;
	static u32 s_frame;

	static struct
	{
		u32 restores;
		u32 audited;
		u32 unknown;
		u32 fallback;
		u64 pages;
		u64 audited_pages;
		u64 marked;
		u64 changed;
		u64 missed;
		RollbackSnapshots::Timing fold;
	} s_stats;

	void Start(bool audit)
	{
		s_audit = audit;
		s_known = 0;
		s_stats = {};
		std::memset(virtual_writes, 0, sizeof(virtual_writes));
		std::memset(dirty_slots, 0, sizeof(dirty_slots));
		tracking = true;
		// These external writers can change RAM without going through the CPU.
		if (Achievements::IsUsingRAIntegration() || CaptureScript::Runtime::IsActive())
			Disable();
	}

	void Stop()
	{
		tracking = false;
		s_known = 0;
	}

	void Invalidate()
	{
		if (!tracking)
			return;
		s_stats.unknown++;
		s_known = 0;
		std::memset(virtual_writes, 0, sizeof(virtual_writes));
	}

	void Disable()
	{
		Invalidate();
		tracking = false;
	}

	void MarkRange(const void* dest, size_t size)
	{
		const uptr offset = reinterpret_cast<uptr>(dest) - reinterpret_cast<uptr>(eeMem->Main);
		if (offset >= Ps2MemSize::ExposedRam || !size)
			return;

		const u32 first = static_cast<u32>(offset) >> VTLB_PAGE_BITS;
		const u32 last = static_cast<u32>(offset + std::min<size_t>(size, Ps2MemSize::ExposedRam - offset) - 1) >> VTLB_PAGE_BITS;
		std::memset(dirty_slots + first, 0xff, last - first + 1);
	}

	static void MarkMapping(u32 page, size_t size)
	{
		const u32 addr = page << VTLB_PAGE_BITS;
		const auto& entry = vtlbdata.vmap[page];
		if (!entry.isHandler(addr))
			MarkRange(reinterpret_cast<void*>(entry.assumePtr(addr)), size);
	}

	static void Resolve(u32 page)
	{
		virtual_writes[page] = 0;
		// The byte records only the starting page. An unaligned store can reach
		// the next host page (direct VTLB access) or the next VA (fastmem).
		MarkMapping(page, VTLB_PAGE_SIZE + 15);
		if (page + 1 < VTLB_VMAP_ITEMS)
			MarkMapping(page + 1, 15);
	}

	void BeforeRemap(u32 page)
	{
		// Consume both possible starts with the OLD mappings still installed.
		if (page && virtual_writes[page - 1])
			Resolve(page - 1);
		if (virtual_writes[page])
			Resolve(page);
	}

	static void Fold(u32 frame)
	{
		if (!tracking)
			return;
		const auto start = Common::Timer::GetCurrentValue();
		u8* next = virtual_writes;
		u8* const end = virtual_writes + VTLB_VMAP_ITEMS;
		while (next < end)
		{
			// Skip untouched regions with the platform's vectorized byte search.
			next = static_cast<u8*>(std::memchr(next, 0xff, end - next));
			if (!next)
				break;
			do
			{
				Resolve(static_cast<u32>(next - virtual_writes));
				next++;
			} while (next < end && *next);
		}
		s_stats.fold.Add(frame, start);
	}

	void Capture(u32 frame, u32 slot)
	{
		Fold(frame);
		if (!tracking)
			return;
		const u8 bit = static_cast<u8>(1u << slot);
		for (u32 p = 0; p < Ps2MemSize::ExposedRam / VTLB_PAGE_SIZE; p++)
			dirty_slots[p] &= ~bit;
		s_known |= bit;
	}

	void PrepareRestore(u32 frame, u32 slot)
	{
		// Resolve before TransferConsole can replace RAM or change a TLB entry.
		Fold(frame);
		s_frame = frame;
		s_target = static_cast<u8>(1u << slot);
	}

	void Restore(const u8* saved)
	{
		const bool known = tracking && (s_known & s_target);
		const u32 pages = Ps2MemSize::ExposedRam / VTLB_PAGE_SIZE;
		s_stats.restores++;
		s_stats.fallback += !known;
		s_stats.audited += s_audit;
		s_stats.pages += pages;
		for (u32 p = 0; p < pages; p++)
		{
			const bool marked = known && (dirty_slots[p] & s_target);
			const u32 offset = p * VTLB_PAGE_SIZE;
			u8* const dest = eeMem->Main + offset;
			if (known && !marked)
			{
				if (s_audit)
				{
					s_stats.audited_pages++;
					if (std::memcmp(dest, saved + offset, VTLB_PAGE_SIZE) != 0)
					{
						s_stats.missed++;
						if (s_stats.missed == 1)
							Console.ErrorFmt("Netplay EE tracker: unmarked difference frame={} page={} offset=0x{:08x}", s_frame, p, offset);
					}
				}
				continue;
			}

			s_stats.marked += marked;
			if (std::memcmp(dest, saved + offset, VTLB_PAGE_SIZE) != 0)
			{
				s_stats.changed++;
				mmap_PrepareRamRestore(offset);
				std::memcpy(dest, saved + offset, VTLB_PAGE_SIZE);
				// This write matters to every surviving snapshot other than the target.
				dirty_slots[p] = 0xff;
			}
			dirty_slots[p] &= ~s_target;
		}
		if (tracking)
			s_known |= s_target;
		if (s_stats.missed)
			Report();
	}

	bool Verified()
	{
		return s_stats.missed == 0;
	}

	void Report()
	{
		Console.WriteLnFmt("Netplay EE tracker: restores={} audited={} pages={} audited_pages={} marked={} changed={} missed={} unknown={} fallback={}",
			s_stats.restores, s_stats.audited, s_stats.pages, s_stats.audited_pages, s_stats.marked, s_stats.changed,
			s_stats.missed, s_stats.unknown, s_stats.fallback);
		s_stats.fold.Report("ee_fold");
	}
}
