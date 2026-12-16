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

	void PrepareCapture(u32 frame, u32 slot);
	void Capture(u8* saved);
	bool FinishCapture(u32 frame, bool good);
	void PrepareRestore(u32 frame, u32 slot);
	void Restore(const u8* saved);
	bool Verified();
}
