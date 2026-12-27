// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"
#include "common/Timer.h"

#include <memory>
#include <optional>
#include <vector>

// The pool is fixed after construction. The CPU chooses slots by the CPU tag alone.
// The GS owns each graphics half until the queue drains.
class RollbackSnapshots final
{
public:
	using Timer = Common::Timer;
	static constexpr u32 CAPACITY = 8;
	explicit RollbackSnapshots(u32 capacity = CAPACITY);
	~RollbackSnapshots();

	bool Has(u32 frame) const;
	std::optional<u32> FindAnchor(u32 frame) const;
	// Returns the CPU capture cost on success. Never evict a frame at or after keep_from.
	std::optional<Timer::Value> Capture(u32 frame, u32 keep_from);
	bool Restore(u32 frame);
	// A replay can rewind to its confirmed prefix to begin an overlapping trial.
	// Account for that extra restore separately from the corrections being measured.
	bool RestorePosition(u32 frame);
	// Only immediately after a successful restore, with both threads drained.
	void InvalidateAfter(u32 frame);
	bool ProveRestore(u32 frame);
	void ReportProof(u32 frames) const;
	void ReportMetrics() const;
	// Query only after the final GS/VU1 queue drain.
	bool GraphicsCaptured() const { return !m_graphics_error; }
	bool VU1Captured() const { return !m_vu1_error; }
	u32 Capacity() const { return static_cast<u32>(m_slots.size()); }

	// CPU-thread totals only. GS and VU1 captures may still be in flight.
	struct Costs
	{
		Timer::Value cpu_restore, gs_drain, cpu_capture;
	};
	Costs GetCosts() const { return {m_restore_cpu.total, m_drain.total, m_capture_cpu.total}; }

	struct Timing
	{
		Timer::Value total = 0;
		Timer::Value longest = 0;
		u32 longest_frame = 0;
		u32 count = 0;
		Timer::Value Add(u32 frame, Timer::Value start, Timer::Value excluded = 0);
		void Record(u32 frame, Timer::Value elapsed);
		void Report(const char* label) const;
	};

private:
	struct Image
	{
		std::unique_ptr<u8[]> data;
		std::optional<u32> frame;
		size_t size = 0;
		size_t high_water = 0;
	};
	struct Slot
	{
		Image cpu;
		Image gs;
		Image vu1;
		RollbackSnapshots* owner = nullptr;
	};
	struct Evidence
	{
		bool cpu = false;
		bool gs = false;
		bool vu1 = false;
	};

	static void CaptureVU1Thunk(void* arg, u32 frame);
	Slot* Find(u32 frame);
	bool Restore(u32 frame, Evidence* proof, bool positioning = false);
	const bool m_mtvu;
	std::vector<Slot> m_slots;
	size_t m_cpu_capacity;
	size_t m_gs_capacity;
	size_t m_vu1_capacity = 0;
	bool m_graphics_error = false;
	bool m_vu1_error = false;
	Timing m_capture_cpu, m_capture_gs, m_capture_vu1, m_vu1_drain, m_drain, m_probe_setup, m_restore_cpu, m_restore_gs, m_restore_vu1, m_join, m_restore;
	Timing m_position;
	u32 m_restored = 0;
	u32 m_cpu_overwrites = 0;
	u32 m_gs_overwrites = 0;
	u32 m_vu1_overwrites = 0;
};
