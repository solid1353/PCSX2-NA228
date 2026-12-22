// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

// One CPU thread, one snapshot pool. Only the live match and restore proofs create a pool.
namespace RollbackRAM
{
	void Start(bool audit);
	void Stop();
	void Disable();
	void Invalidate();
	void Report();

	// Host writes use the real destination, including unaligned accesses and DMA.
	extern bool tracking;
	void MarkRange(const void* dest, size_t size);
	inline void Mark(const void* dest, size_t size)
	{
		if (tracking)
			MarkRange(dest, size);
	}

	// The EE recompiler embeds these stable addresses, never a pointer into a slot.
	alignas(64) extern u8 virtual_writes[];
	alignas(64) extern u8 dirty_slots[];
	void BeforeRemap(u32 virtual_page);
	void OnMapChanged();

	// SPU2 2 MiB RAM dirty-page tracking (512 x 4 KiB pages).
	alignas(64) extern u8 spu2_dirty_slots[];
	void InvalidateSpu2();
	void MarkSpu2Range(u32 byte_offset, size_t byte_size);
	inline void MarkSpu2Word(u32 word_addr)
	{
		if (tracking)
			spu2_dirty_slots[(word_addr & 0xfffffu) >> 11] = 0xff;
	}
	inline void MarkSpu2Bytes(u32 byte_offset, size_t byte_size)
	{
		if (tracking)
			MarkSpu2Range(byte_offset, byte_size);
	}

	// IOP 2 MiB RAM dirty-page tracking (4 KiB pages).
	alignas(64) extern u8 iop_dirty_slots[];
	void InvalidateIop();
	void MarkIopRange(const void* dest, size_t size);
	void MarkIopPhysRange(u32 addr, size_t size);
	inline void MarkIop(const void* dest, size_t size)
	{
		if (tracking)
			MarkIopRange(dest, size);
	}
	inline void MarkIopBytes(u32 addr, size_t size)
	{
		if (tracking)
			MarkIopPhysRange(addr, size);
	}

	void PrepareCapture(u32 frame, u32 slot);
	void Capture(u8* saved);
	void CaptureIop(u8* saved);
	void CaptureSpu2(u8* saved);
	bool FinishCapture(u32 frame, bool good);
	void PrepareRestore(u32 frame, u32 slot);
	void Restore(const u8* saved);
	size_t CollectRestoreIopPages(const u8* saved, u32* dirty_offsets);
	void RestoreSpu2(const u8* saved);
	bool Verified();
}
