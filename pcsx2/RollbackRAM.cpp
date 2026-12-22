// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "RollbackRAM.h"

#include "Common.h"
#include "Achievements.h"
#include "IopMem.h"
#include "Recording/CaptureScript.h"
#include "RollbackSnapshot.h"
#include "SPU2/defs.h"
#include "vtlb.h"

#include "common/Console.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>
#include <vector>

namespace RollbackRAM
{
	using namespace vtlb_private;

	static_assert(RollbackSnapshots::CAPACITY <= 8 && VTLB_PAGE_SIZE == 4096);
	// A bit means this physical page may differ from that slot. A write dirties
	// every generation. Only a fresh copy or restoration can clear its own bit.
	alignas(64) u8 dirty_slots[Ps2MemSize::TotalRam / VTLB_PAGE_SIZE];
	alignas(64) u8 virtual_writes[VTLB_VMAP_ITEMS];
	bool tracking = false;

	static constexpr u32 SPU2_BYTES = 0x200000u;
	static constexpr u32 SPU2_PAGE_SIZE = 4096u;
	static constexpr u32 SPU2_PAGES = SPU2_BYTES / SPU2_PAGE_SIZE;
	static constexpr u32 SPU2_BLOCKS_PER_PAGE = SPU2_PAGE_SIZE / (pcm_WordsPerBlock * sizeof(s16));
	static_assert(SPU2_BLOCKS_PER_PAGE * SPU2_PAGES == pcm_BlockCount);
	alignas(64) u8 spu2_dirty_slots[SPU2_PAGES];

	static constexpr u32 IOP_PAGE_SIZE = 4096u;
	static constexpr u32 MAX_IOP_PAGES = Ps2MemSize::TotalIopRam / IOP_PAGE_SIZE;
	alignas(64) u8 iop_dirty_slots[MAX_IOP_PAGES];

	static bool s_ranges_dirty = true;
	static std::vector<std::pair<u32, u32>> s_scan_ranges;
	static u32 s_fold_rebuilds = 0;

	static bool s_audit;
	static u8 s_known;
	static u8 s_iop_known;
	static u8 s_spu2_known;
	static u8 s_target;
	static u32 s_frame;

	// A discarded frame tag does not discard the bytes in the slot. Keep tracking
	// writes against that backing until the next use, including writes by Restore.
	static std::array<const u8*, RollbackSnapshots::CAPACITY> s_bases;
	static std::array<const u8*, RollbackSnapshots::CAPACITY> s_iop_bases;
	static std::array<const u8*, RollbackSnapshots::CAPACITY> s_spu2_bases;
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
	} s_spu2_capture_stats;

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
	} s_spu2_stats;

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
	} s_iop_capture_stats;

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
	} s_iop_stats;

	void Start(bool audit)
	{
		s_audit = audit;
		s_known = 0;
		s_iop_known = 0;
		s_spu2_known = 0;
		s_bases = {};
		s_iop_bases = {};
		s_spu2_bases = {};
		s_capture_stats = {};
		s_stats = {};
		s_iop_capture_stats = {};
		s_iop_stats = {};
		s_spu2_capture_stats = {};
		s_spu2_stats = {};
		s_ranges_dirty = true;
		s_scan_ranges.clear();
		s_fold_rebuilds = 0;
		std::memset(virtual_writes, 0, sizeof(virtual_writes));
		std::memset(dirty_slots, 0, sizeof(dirty_slots));
		std::memset(iop_dirty_slots, 0xff, sizeof(iop_dirty_slots));
		std::memset(spu2_dirty_slots, 0xff, sizeof(spu2_dirty_slots));
		tracking = true;
		// These external writers can change RAM without going through the CPU.
		if (Achievements::IsUsingRAIntegration() || CaptureScript::Runtime::IsActive())
			Disable();
	}

	void Stop()
	{
		tracking = false;
		s_known = 0;
		s_iop_known = 0;
		s_spu2_known = 0;
		s_bases = {};
		s_iop_bases = {};
		s_spu2_bases = {};
		s_scan_ranges.clear();
		s_ranges_dirty = true;
	}

	void Invalidate()
	{
		if (!tracking)
			return;
		s_stats.unknown++;
		s_iop_stats.unknown++;
		s_spu2_stats.unknown++;
		s_known = 0;
		s_iop_known = 0;
		s_spu2_known = 0;
		s_ranges_dirty = true;
		std::memset(virtual_writes, 0, sizeof(virtual_writes));
		std::memset(iop_dirty_slots, 0xff, sizeof(iop_dirty_slots));
		std::memset(spu2_dirty_slots, 0xff, sizeof(spu2_dirty_slots));
	}

	void Disable()
	{
		Invalidate();
		tracking = false;
	}

	void OnMapChanged()
	{
		s_ranges_dirty = true;
	}

	void InvalidateIop()
	{
		if (!tracking)
			return;
		s_iop_stats.unknown++;
		s_iop_known = 0;
		std::memset(iop_dirty_slots, 0xff, sizeof(iop_dirty_slots));
	}

	void MarkIopRange(const void* dest, size_t size)
	{
		if (!iopMem || !size)
			return;
		const uptr offset = reinterpret_cast<uptr>(dest) - reinterpret_cast<uptr>(iopMem->Main);
		if (offset >= Ps2MemSize::ExposedIopRam)
			return;
		const u32 first = static_cast<u32>(offset) >> 12;
		const u32 last = static_cast<u32>(offset + std::min<size_t>(size, Ps2MemSize::ExposedIopRam - offset) - 1u) >> 12;
		std::memset(iop_dirty_slots + first, 0xff, last - first + 1u);
	}

	void MarkIopPhysRange(u32 addr, size_t size)
	{
		if (!size)
			return;
		const u32 iop_size = Ps2MemSize::ExposedIopRam;
		if (size >= iop_size)
		{
			std::memset(iop_dirty_slots, 0xff, iop_size / IOP_PAGE_SIZE);
			return;
		}
		const u32 off = addr & (iop_size - 1u);
		const u32 len1 = static_cast<u32>(std::min<size_t>(size, iop_size - off));
		const u32 first1 = off >> 12;
		const u32 last1 = (off + len1 - 1u) >> 12;
		std::memset(iop_dirty_slots + first1, 0xff, last1 - first1 + 1u);
		if (size > len1)
		{
			const u32 len2 = static_cast<u32>(size - len1);
			const u32 last2 = (len2 - 1u) >> 12;
			std::memset(iop_dirty_slots, 0xff, last2 + 1u);
		}
	}

	void InvalidateSpu2()
	{
		if (!tracking)
			return;
		s_spu2_stats.unknown++;
		s_spu2_known = 0;
		std::memset(spu2_dirty_slots, 0xff, sizeof(spu2_dirty_slots));
	}

	void MarkSpu2Range(u32 byte_offset, size_t byte_size)
	{
		if (!byte_size)
			return;
		if (byte_size >= SPU2_BYTES)
		{
			std::memset(spu2_dirty_slots, 0xff, sizeof(spu2_dirty_slots));
			return;
		}
		const u32 off = byte_offset & (SPU2_BYTES - 1u);
		const u32 len1 = static_cast<u32>(std::min<size_t>(byte_size, SPU2_BYTES - off));
		const u32 first1 = off >> 12;
		const u32 last1 = (off + len1 - 1u) >> 12;
		std::memset(spu2_dirty_slots + first1, 0xff, last1 - first1 + 1u);
		if (byte_size > len1)
		{
			const u32 len2 = static_cast<u32>(byte_size - len1);
			const u32 last2 = (len2 - 1u) >> 12;
			std::memset(spu2_dirty_slots, 0xff, last2 + 1u);
		}
	}

	void MarkRange(const void* dest, size_t size)
	{
		if (!size)
			return;
		const uptr offset = reinterpret_cast<uptr>(dest) - reinterpret_cast<uptr>(eeMem->Main);
		if (offset < Ps2MemSize::ExposedRam)
		{
			const u32 first = static_cast<u32>(offset) >> VTLB_PAGE_BITS;
			const u32 last = static_cast<u32>(offset + std::min<size_t>(size, Ps2MemSize::ExposedRam - offset) - 1) >> VTLB_PAGE_BITS;
			std::memset(dirty_slots + first, 0xff, last - first + 1);
			return;
		}
		MarkIopRange(dest, size);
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

	static bool IsTrackedVMapPage(u32 page)
	{
		const u32 addr = page << VTLB_PAGE_BITS;
		const auto& entry = vtlbdata.vmap[page];
		if (entry.isHandler(addr))
			return false;
		const uptr ptr = entry.assumePtr(addr);
		if (ptr - reinterpret_cast<uptr>(eeMem->Main) < Ps2MemSize::ExposedRam)
			return true;
		if (iopMem && ptr - reinterpret_cast<uptr>(iopMem->Main) < Ps2MemSize::ExposedIopRam)
			return true;
		return false;
	}

	static void RebuildScanRanges()
	{
		s_scan_ranges.clear();
		u32 p = 0;
		while (p < VTLB_VMAP_ITEMS)
		{
			const bool tracked = IsTrackedVMapPage(p) || (p + 1 < VTLB_VMAP_ITEMS && IsTrackedVMapPage(p + 1));
			if (!tracked)
			{
				p++;
				continue;
			}
			const u32 lo = p++;
			while (p < VTLB_VMAP_ITEMS && (IsTrackedVMapPage(p) || (p + 1 < VTLB_VMAP_ITEMS && IsTrackedVMapPage(p + 1))))
				p++;
			s_scan_ranges.emplace_back(lo, p);
		}
		s_ranges_dirty = false;
		s_fold_rebuilds++;
	}

	static void Fold(u32 frame)
	{
		if (!tracking)
			return;
		const auto start = Common::Timer::GetCurrentValue();
		if (s_ranges_dirty)
			RebuildScanRanges();
		for (const auto& [lo, hi] : s_scan_ranges)
		{
			u8* next = virtual_writes + lo;
			u8* const end = virtual_writes + hi;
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
		}
		s_stats.fold.Add(frame, start);
	}

	void PrepareCapture(u32 frame, u32 slot)
	{
		Fold(frame);
		s_capture_slot = slot;
	}

	void Capture(u8* saved)
	{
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
	}

	void CaptureIop(u8* saved)
	{
		const u8 bit = static_cast<u8>(1u << s_capture_slot);
		const u8* const previous = s_iop_bases[s_capture_slot];
		const u8* const live = iopMem->Main;
		const u32 pages = Ps2MemSize::ExposedIopRam / IOP_PAGE_SIZE;
		u32 copied = 0;
		if (tracking && (s_iop_known & bit) && saved == previous)
		{
			s_iop_capture_stats.incremental++;
			for (u32 p = 0; p < pages;)
			{
				if (!(iop_dirty_slots[p] & bit))
				{
					p++;
					continue;
				}
				const u32 first = p++;
				while (p < pages && (iop_dirty_slots[p] & bit))
					p++;
				const u32 offset = first * IOP_PAGE_SIZE;
				std::memcpy(saved + offset, live + offset, (p - first) * IOP_PAGE_SIZE);
				copied += p - first;
			}
		}
		else
		{
			if (tracking && !previous)
				s_iop_capture_stats.seeded++;
			else
				s_iop_capture_stats.fallback++;
			std::memcpy(saved, live, Ps2MemSize::ExposedIopRam);
			copied = pages;
		}

		s_iop_bases[s_capture_slot] = saved;
		if (tracking)
		{
			for (u32 p = 0; p < pages; p++)
				iop_dirty_slots[p] &= ~bit;
			s_iop_known |= bit;
		}
		s_iop_capture_stats.captures++;
		s_iop_capture_stats.pages += pages;
		s_iop_capture_stats.copied += copied;
		s_iop_capture_stats.skipped += pages - copied;
	}

	void CaptureSpu2(u8* saved)
	{
		const u8 bit = static_cast<u8>(1u << s_capture_slot);
		const u8* const previous = s_spu2_bases[s_capture_slot];
		const u8* const live = reinterpret_cast<const u8*>(_spu2mem);
		u32 copied = 0;
		if (tracking && (s_spu2_known & bit) && saved == previous)
		{
			s_spu2_capture_stats.incremental++;
			for (u32 p = 0; p < SPU2_PAGES;)
			{
				if (!(spu2_dirty_slots[p] & bit))
				{
					p++;
					continue;
				}
				const u32 first = p++;
				while (p < SPU2_PAGES && (spu2_dirty_slots[p] & bit))
					p++;
				const u32 offset = first * SPU2_PAGE_SIZE;
				std::memcpy(saved + offset, live + offset, (p - first) * SPU2_PAGE_SIZE);
				copied += p - first;
			}
		}
		else
		{
			if (tracking && !previous)
				s_spu2_capture_stats.seeded++;
			else
				s_spu2_capture_stats.fallback++;
			std::memcpy(saved, live, SPU2_BYTES);
			copied = SPU2_PAGES;
		}

		s_spu2_bases[s_capture_slot] = saved;
		if (tracking)
		{
			for (u32 p = 0; p < SPU2_PAGES; p++)
				spu2_dirty_slots[p] &= ~bit;
			s_spu2_known |= bit;
		}
		s_spu2_capture_stats.captures++;
		s_spu2_capture_stats.pages += SPU2_PAGES;
		s_spu2_capture_stats.copied += copied;
		s_spu2_capture_stats.skipped += SPU2_PAGES - copied;
	}

	bool FinishCapture(u32 frame, bool good)
	{
		if (good && s_audit)
		{
			// Compare the entire finished EE image independently of the page marks.
			const u8* const saved = s_bases[s_capture_slot];
			const auto start = Common::Timer::GetCurrentValue();
			good = std::memcmp(saved, eeMem->Main, Ps2MemSize::ExposedRam) == 0;
			s_capture_stats.audit.Add(frame, start);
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

			if (good && s_iop_bases[s_capture_slot])
			{
				const u8* const iop_saved = s_iop_bases[s_capture_slot];
				const u8* const iop_live = iopMem->Main;
				s_iop_capture_stats.audited++;
				if (std::memcmp(iop_saved, iop_live, Ps2MemSize::ExposedIopRam) != 0)
				{
					good = false;
					s_iop_capture_stats.missed++;
					const auto mismatch = std::mismatch(iop_saved, iop_saved + Ps2MemSize::ExposedIopRam, iop_live);
					const u32 offset = static_cast<u32>(mismatch.first - iop_saved);
					Console.ErrorFmt("Netplay IOP capture: difference frame={} slot={} page={} offset=0x{:08x}",
						frame, s_capture_slot, offset / IOP_PAGE_SIZE, offset);
					Report();
				}
			}

			if (good && s_spu2_bases[s_capture_slot])
			{
				const u8* const spu2_saved = s_spu2_bases[s_capture_slot];
				const u8* const spu2_live = reinterpret_cast<const u8*>(_spu2mem);
				s_spu2_capture_stats.audited++;
				if (std::memcmp(spu2_saved, spu2_live, SPU2_BYTES) != 0)
				{
					good = false;
					s_spu2_capture_stats.missed++;
					const auto mismatch = std::mismatch(spu2_saved, spu2_saved + SPU2_BYTES, spu2_live);
					const u32 offset = static_cast<u32>(mismatch.first - spu2_saved);
					Console.ErrorFmt("Netplay SPU2 capture: difference frame={} slot={} page={} offset=0x{:08x}",
						frame, s_capture_slot, offset / SPU2_PAGE_SIZE, offset);
					Report();
				}
			}
		}
		if (!good)
		{
			const u8 mask = static_cast<u8>(~(1u << s_capture_slot));
			s_known &= mask;
			s_iop_known &= mask;
			s_spu2_known &= mask;
		}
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

	size_t CollectRestoreIopPages(const u8* saved, u32* dirty_offsets)
	{
		const bool known = tracking && (s_iop_known & s_target);
		const u32 pages = Ps2MemSize::ExposedIopRam / IOP_PAGE_SIZE;
		const u8* const live = iopMem->Main;
		size_t count = 0;
		s_iop_stats.restores++;
		s_iop_stats.fallback += !known;
		s_iop_stats.audited += s_audit;
		s_iop_stats.pages += pages;
		for (u32 p = 0; p < pages; p++)
		{
			const bool marked = known && (iop_dirty_slots[p] & s_target);
			const u32 offset = p * IOP_PAGE_SIZE;
			if (known && !marked)
			{
				if (s_audit)
				{
					s_iop_stats.audited_pages++;
					if (std::memcmp(live + offset, saved + offset, IOP_PAGE_SIZE) != 0)
					{
						s_iop_stats.missed++;
						if (s_iop_stats.missed == 1)
							Console.ErrorFmt("Netplay IOP tracker: unmarked difference frame={} page={} offset=0x{:08x}", s_frame, p, offset);
					}
				}
				continue;
			}

			s_iop_stats.marked += marked;
			if (std::memcmp(live + offset, saved + offset, IOP_PAGE_SIZE) != 0)
			{
				s_iop_stats.changed++;
				dirty_offsets[count++] = offset;
				iop_dirty_slots[p] = 0xff;
			}
			iop_dirty_slots[p] &= ~s_target;
		}
		if (tracking)
			s_iop_known |= s_target;
		if (s_iop_stats.missed)
			Report();
		return count;
	}

	void RestoreSpu2(const u8* saved)
	{
		const bool known = tracking && (s_spu2_known & s_target);
		u8* const live = reinterpret_cast<u8*>(_spu2mem);
		s_spu2_stats.restores++;
		s_spu2_stats.fallback += !known;
		s_spu2_stats.audited += s_audit;
		s_spu2_stats.pages += SPU2_PAGES;
		if (!known)
		{
			for (PcmCacheEntry& entry : pcm_cache_data)
				entry.Validated = false;
		}
		for (u32 p = 0; p < SPU2_PAGES; p++)
		{
			const bool marked = known && (spu2_dirty_slots[p] & s_target);
			const u32 offset = p * SPU2_PAGE_SIZE;
			u8* const dest = live + offset;
			if (known && !marked)
			{
				if (s_audit)
				{
					s_spu2_stats.audited_pages++;
					if (std::memcmp(dest, saved + offset, SPU2_PAGE_SIZE) != 0)
					{
						s_spu2_stats.missed++;
						if (s_spu2_stats.missed == 1)
							Console.ErrorFmt("Netplay SPU2 tracker: unmarked difference frame={} page={} offset=0x{:08x}", s_frame, p, offset);
					}
				}
				continue;
			}

			s_spu2_stats.marked += marked;
			if (std::memcmp(dest, saved + offset, SPU2_PAGE_SIZE) != 0)
			{
				s_spu2_stats.changed++;
				std::memcpy(dest, saved + offset, SPU2_PAGE_SIZE);
				if (known)
				{
					PcmCacheEntry* const block = pcm_cache_data + (p * SPU2_BLOCKS_PER_PAGE);
					for (u32 i = 0; i < SPU2_BLOCKS_PER_PAGE; i++)
						block[i].Validated = false;
				}
				spu2_dirty_slots[p] = 0xff;
			}
			spu2_dirty_slots[p] &= ~s_target;
		}
		if (tracking)
			s_spu2_known |= s_target;
		if (s_spu2_stats.missed)
			Report();
	}

	bool Verified()
	{
		return s_stats.missed == 0 && s_capture_stats.missed == 0 &&
			s_iop_stats.missed == 0 && s_iop_capture_stats.missed == 0 &&
			s_spu2_stats.missed == 0 && s_spu2_capture_stats.missed == 0;
	}

	void Report()
	{
		Console.WriteLnFmt("Netplay EE tracker: restores={} audited={} pages={} audited_pages={} marked={} changed={} missed={} unknown={} fallback={} fold_rebuilds={}",
			s_stats.restores, s_stats.audited, s_stats.pages, s_stats.audited_pages, s_stats.marked, s_stats.changed,
			s_stats.missed, s_stats.unknown, s_stats.fallback, s_fold_rebuilds);
		s_stats.fold.Report("ee_fold");
		Console.WriteLnFmt("Netplay EE capture: captures={} seeded={} incremental={} fallback={} pages={} copied={} skipped={} "
		                   "runs={} audited={} audited_pages={} missed={}",
			s_capture_stats.captures, s_capture_stats.seeded, s_capture_stats.incremental, s_capture_stats.fallback,
			s_capture_stats.pages, s_capture_stats.copied, s_capture_stats.skipped, s_capture_stats.runs,
			s_capture_stats.audited, s_capture_stats.audited_pages, s_capture_stats.missed);
		s_capture_stats.audit.Report("ee_capture_audit");
		Console.WriteLnFmt("Netplay IOP tracker: restores={} audited={} pages={} audited_pages={} marked={} changed={} missed={} unknown={} fallback={}",
			s_iop_stats.restores, s_iop_stats.audited, s_iop_stats.pages, s_iop_stats.audited_pages,
			s_iop_stats.marked, s_iop_stats.changed, s_iop_stats.missed, s_iop_stats.unknown, s_iop_stats.fallback);
		Console.WriteLnFmt("Netplay IOP capture: captures={} seeded={} incremental={} fallback={} pages={} copied={} skipped={} audited={} missed={}",
			s_iop_capture_stats.captures, s_iop_capture_stats.seeded, s_iop_capture_stats.incremental, s_iop_capture_stats.fallback,
			s_iop_capture_stats.pages, s_iop_capture_stats.copied, s_iop_capture_stats.skipped,
			s_iop_capture_stats.audited, s_iop_capture_stats.missed);
		Console.WriteLnFmt("Netplay SPU2 tracker: restores={} audited={} pages={} audited_pages={} marked={} changed={} missed={} unknown={} fallback={}",
			s_spu2_stats.restores, s_spu2_stats.audited, s_spu2_stats.pages, s_spu2_stats.audited_pages,
			s_spu2_stats.marked, s_spu2_stats.changed, s_spu2_stats.missed, s_spu2_stats.unknown, s_spu2_stats.fallback);
		Console.WriteLnFmt("Netplay SPU2 capture: captures={} seeded={} incremental={} fallback={} pages={} copied={} skipped={} audited={} missed={}",
			s_spu2_capture_stats.captures, s_spu2_capture_stats.seeded, s_spu2_capture_stats.incremental, s_spu2_capture_stats.fallback,
			s_spu2_capture_stats.pages, s_spu2_capture_stats.copied, s_spu2_capture_stats.skipped,
			s_spu2_capture_stats.audited, s_spu2_capture_stats.missed);
	}
}
