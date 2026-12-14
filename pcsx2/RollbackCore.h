// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "RollbackSnapshot.h"

#include <array>

// A session supplies one frame executor and receives checks only for the confirmed
// prefix. No knowledge of prediction, packets, input delay or replay scheduling.
class RollbackCore final
{
public:
	static constexpr u32 CAPACITY = RollbackSnapshots::CAPACITY;
	using Input = std::array<u8, 18>;
	using Inputs = std::array<Input, 2>;
	using Execute = bool (*)(u32 frame, const Inputs& inputs, bool repeated, std::optional<u64>& check);
	using PublishCheck = void (*)(u32 boundary, u64 checksum);

	enum class Correction
	{
		Changed,
		Unchanged,
		OutsideRing,
		Confirmed,
		Unplayed,
	};

	RollbackCore(Execute execute, PublishCheck publish, u32 capacity = CAPACITY);
	Correction Correct(u32 frame, const Inputs& inputs);
	// Inputs strictly before boundary are final. Checks waiting on a correction
	// become publishable only after the corrected frame actually returns.
	bool Confirm(u32 boundary);
	// A session with no further input can finish pending corrections at its current boundary.
	bool Advance(const std::optional<Inputs>& inputs);
	// A presented frame runs in the normal dispatcher. Begin after draining any
	// corrections, then finish at the next returned event test with its VSync check.
	bool BeginFrame(const Inputs& inputs);
	bool FinishFrame(std::optional<u64> check);

	u32 Frame() const { return m_frame; }
	u32 Confirmed() const { return m_confirmed; }
	u32 Restored() const { return m_restored; }
	u64 Repeated() const { return m_repeated; }
	struct Depth
	{
		u32 restored = 0;
		u64 repeated = 0;
		RollbackSnapshots::Timing timing;
	};
	const Depth& AtDepth(u32 depth) const { return m_depths[depth - 1]; }
	bool ReturnToConfirmed();
	bool GraphicsCaptured() const { return m_snapshots.GraphicsCaptured(); }
	void ReportMetrics() const;

private:
	struct Entry
	{
		u32 frame;
		Inputs inputs;
		std::optional<u64> check;
	};
	bool Run(Entry& entry, bool repeated);
	bool Capture();
	void Publish();

	RollbackSnapshots m_snapshots;
	std::array<Entry, CAPACITY> m_log = {};
	Execute m_execute;
	PublishCheck m_publish;
	u32 m_frame = 0;
	u32 m_confirmed = 0;
	u32 m_requested = 0;
	std::optional<u32> m_dirty;
	bool m_captured = false;
	bool m_running = false;
	u32 m_restored = 0;
	u64 m_repeated = 0;
	std::array<Depth, CAPACITY> m_depths = {};
};
