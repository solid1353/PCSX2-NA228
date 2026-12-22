// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "RollbackRAM.h"

#include "Common.h"
#include "Achievements.h"
#include "Recording/CaptureScript.h"
#include "RollbackSnapshot.h"
#include "RollbackPerfBench.h"
#include "vtlb.h"

#include "common/Console.h"

#include <algorithm>
#include <array>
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

	// A discarded frame tag does not discard the bytes in the slot. Keep tracking
	// writes against that backing until the next use, including writes by Restore.
	static std::array<const u8*, RollbackSnapshots::CAPACITY> s_bases;
	static u32 s_capture_slot;
	static struct
	{
		u32 captures;
		u32 seeded;
		u32 incremental;
		u32 fallback;
		u32 audited;
		u32 missed;
		u64 pages;
		u64 copied;
		u64 skipped;
		u64 runs;
		u64 audited_pages;
		RollbackSnapshots::Timing audit;
	} s_capture_stats;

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
		s_bases = {};
		s_capture_stats = {};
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
		s_bases = {};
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
		u32 resolved = 0;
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
				resolved++;
				next++;
			} while (next < end && *next);
		}
		const auto dt = s_stats.fold.Add(frame, start);
		if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active)
		{
			if (bench.phase == RollbackPerfBench::Phase::Restore)
			{
				bench.trial.restore_ee_fold += dt;
				bench.trial.fold_dirty_vpages += resolved;
			}
			else if (bench.phase == RollbackPerfBench::Phase::RerunCap)
			{
				bench.trial.rerun_cap_ee_fold += dt;
				bench.trial.fold_dirty_vpages += resolved;
			}
			else if (bench.phase == RollbackPerfBench::Phase::NormalCap)
			{
				bench.trial.norm_cap_ee_fold += dt;
			}
		}
	}

	void PrepareCapture(u32 frame, u32 slot)
	{
		Fold(frame);
		s_capture_slot = slot;
	}

	void Capture(u8* saved)
	{
		const auto start = Common::Timer::GetCurrentValue();
		const u8 bit = static_cast<u8>(1u << s_capture_slot);
		const u8* const previous = s_bases[s_capture_slot];
		const u32 pages = Ps2MemSize::ExposedRam / VTLB_PAGE_SIZE;
		u32 copied = 0;
		u32 runs = 0;
		if (tracking && (s_known & bit) && saved == previous)
		{
			s_capture_stats.incremental++;
			for (u32 p = 0; p < pages;)
			{
				if (!(dirty_slots[p] & bit))
				{
					p++;
					continue;
				}
				const u32 first = p++;
				while (p < pages && (dirty_slots[p] & bit))
					p++;
				const u32 offset = first * VTLB_PAGE_SIZE;
				std::memcpy(saved + offset, eeMem->Main + offset, (p - first) * VTLB_PAGE_SIZE);
				copied += p - first;
				runs++;
			}
		}
		else
		{
			if (tracking && !previous)
				s_capture_stats.seeded++;
			else
				s_capture_stats.fallback++;
			std::memcpy(saved, eeMem->Main, Ps2MemSize::ExposedRam);
			copied = pages;
			runs = 1;
		}

		// A copy establishes equality for this slot alone. Leave every other slot's bits intact.
		s_bases[s_capture_slot] = saved;
		if (tracking)
		{
			for (u32 p = 0; p < pages; p++)
				dirty_slots[p] &= ~bit;
			s_known |= bit;
		}
		s_capture_stats.captures++;
		s_capture_stats.pages += pages;
		s_capture_stats.copied += copied;
		s_capture_stats.skipped += pages - copied;
		s_capture_stats.runs += runs;
		if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active)
		{
			const u64 dt = Common::Timer::GetCurrentValue() - start;
			if (bench.phase == RollbackPerfBench::Phase::RerunCap)
			{
				bench.trial.rerun_cap_ee_ram += dt;
				bench.trial.cap_ee_copied += copied;
			}
			else if (bench.phase == RollbackPerfBench::Phase::NormalCap)
			{
				bench.trial.norm_cap_ee_ram += dt;
			}
		}
	}

	bool FinishCapture(u32 frame, bool good)
	{
		if (good && s_audit)
		{
			// Compare the entire finished EE image independently of the page marks.
			const u8* const saved = s_bases[s_capture_slot];
			const auto start = Common::Timer::GetCurrentValue();
			good = std::memcmp(saved, eeMem->Main, Ps2MemSize::ExposedRam) == 0;
			const auto adt = s_capture_stats.audit.Add(frame, start);
			if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active && bench.phase == RollbackPerfBench::Phase::RerunCap)
				bench.trial.rerun_cap_audit += adt;
			s_capture_stats.audited++;
			s_capture_stats.audited_pages += Ps2MemSize::ExposedRam / VTLB_PAGE_SIZE;
			if (!good)
			{
				s_capture_stats.missed++;
				const auto mismatch = std::mismatch(saved, saved + Ps2MemSize::ExposedRam, eeMem->Main);
				const u32 offset = static_cast<u32>(mismatch.first - saved);
				Console.ErrorFmt("Netplay EE capture: difference frame={} slot={} page={} offset=0x{:08x}",
					frame, s_capture_slot, offset / VTLB_PAGE_SIZE, offset);
				Report();
			}
		}
		if (!good)
			s_known &= static_cast<u8>(~(1u << s_capture_slot));
		return good;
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
		const auto start = Common::Timer::GetCurrentValue();
		u64 audit_ticks = 0;
		u32 local_marked = 0;
		u32 local_changed = 0;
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
					const auto a0 = Common::Timer::GetCurrentValue();
					s_stats.audited_pages++;
					if (std::memcmp(dest, saved + offset, VTLB_PAGE_SIZE) != 0)
					{
						s_stats.missed++;
						if (s_stats.missed == 1)
							Console.ErrorFmt("Netplay EE tracker: unmarked difference frame={} page={} offset=0x{:08x}", s_frame, p, offset);
					}
					audit_ticks += Common::Timer::GetCurrentValue() - a0;
				}
				continue;
			}

			s_stats.marked += marked;
			local_marked += marked;
			if (std::memcmp(dest, saved + offset, VTLB_PAGE_SIZE) != 0)
			{
				s_stats.changed++;
				local_changed++;
				mmap_PrepareRamRestore(offset);
				std::memcpy(dest, saved + offset, VTLB_PAGE_SIZE);
				// This write matters to every surviving snapshot other than the target.
				dirty_slots[p] = 0xff;
			}
			dirty_slots[p] &= ~s_target;
		}
		if (tracking)
			s_known |= s_target;
		if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active && bench.phase == RollbackPerfBench::Phase::Restore)
		{
			const u64 dt = Common::Timer::GetCurrentValue() - start;
			bench.trial.restore_ee_audit += audit_ticks;
			bench.trial.restore_ee_ram += (dt > audit_ticks ? dt - audit_ticks : 0);
			bench.trial.res_ee_marked += local_marked;
			bench.trial.res_ee_changed += local_changed;
		}
		if (s_stats.missed)
			Report();
	}

	bool Verified()
	{
		return s_stats.missed == 0 && s_capture_stats.missed == 0;
	}

	void Report()
	{
		Console.WriteLnFmt("Netplay EE tracker: restores={} audited={} pages={} audited_pages={} marked={} changed={} missed={} unknown={} fallback={}",
			s_stats.restores, s_stats.audited, s_stats.pages, s_stats.audited_pages, s_stats.marked, s_stats.changed,
			s_stats.missed, s_stats.unknown, s_stats.fallback);
		s_stats.fold.Report("ee_fold");
		Console.WriteLnFmt("Netplay EE capture: captures={} seeded={} incremental={} fallback={} pages={} copied={} skipped={} "
		                   "runs={} audited={} audited_pages={} missed={}",
			s_capture_stats.captures, s_capture_stats.seeded, s_capture_stats.incremental, s_capture_stats.fallback,
			s_capture_stats.pages, s_capture_stats.copied, s_capture_stats.skipped, s_capture_stats.runs,
			s_capture_stats.audited, s_capture_stats.audited_pages, s_capture_stats.missed);
		s_capture_stats.audit.Report("ee_capture_audit");
	}
}
