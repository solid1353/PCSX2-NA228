// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"
#include "common/Timer.h"

#include <memory>
#include <optional>
#include <vector>

// CPU-owned ring. The GS owns each graphics half until the queue drains. A slot is identified
// by its full frame number on both threads, not just its position in the ring.
class RollbackSnapshots final
{
public:
	static constexpr u32 CAPACITY = 8;
	explicit RollbackSnapshots(u32 capacity = CAPACITY);
	~RollbackSnapshots();

	bool Capture(u32 frame);
	bool Restore(u32 frame);
	// A replay can rewind to its confirmed prefix to begin an overlapping trial.
	// Account for that extra restore separately from the corrections being measured.
	bool RestorePosition(u32 frame);
	bool ProveRestore(u32 frame);
	void ReportProof(u32 frames) const;
	void ReportMetrics() const;
	// Query only after the final GS queue drain.
	bool GraphicsCaptured() const { return !m_graphics_error; }
	u32 Capacity() const { return static_cast<u32>(m_slots.size()); }

	using Timer = Common::Timer;
	struct Timing
	{
		Timer::Value total = 0;
		Timer::Value longest = 0;
		u32 longest_frame = 0;
		u32 count = 0;
		Timer::Value Add(u32 frame, Timer::Value start, Timer::Value excluded = 0);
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
	};
	struct Evidence
	{
		bool cpu = false;
		bool gs = false;
	};

	bool Restore(u32 frame, Evidence* proof, bool positioning = false);
	std::vector<Slot> m_slots;
	size_t m_cpu_capacity;
	size_t m_gs_capacity;
	bool m_graphics_error = false;
	Timing m_capture_cpu, m_capture_gs, m_drain, m_probe_setup, m_restore_cpu, m_restore_gs, m_join, m_restore;
	Timing m_position;
	u32 m_restored = 0;
	u32 m_cpu_overwrites = 0;
	u32 m_gs_overwrites = 0;
};
