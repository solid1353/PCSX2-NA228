// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "RollbackSnapshot.h"

#include <array>
#include <atomic>
#include <functional>

// A session supplies one frame executor and receives checks only for the confirmed
// prefix. No knowledge of prediction, packets, input delay or replay scheduling.
class RollbackCore final
{
public:
	static constexpr u32 CAPACITY = RollbackSnapshots::CAPACITY;
	using Timer = RollbackSnapshots::Timer;
	enum class RunMode : u8
	{
		Normal,
		Repeated,
		Reconstruct,
	};
	using Input = std::array<u8, 18>;
	using Inputs = std::array<Input, 2>;
	using Execute = bool (*)(u32 frame, const Inputs& inputs, RunMode mode, std::optional<u64>& check);
	using PublishCheck = void (*)(u32 boundary, u64 checksum);
	using BetweenJobs = std::function<void()>;

	enum class Correction
	{
		Changed,
		Unchanged,
		OutsideRing,
		Confirmed,
		Unplayed,
	};

	RollbackCore(Execute execute, PublishCheck publish, u32 capacity = CAPACITY);
	void ResetAtFrame(u32 frame)
	{
		m_snapshots.ResetAllTags();
		m_frame = frame;
		m_confirmed = frame;
		m_requested = frame;
		m_dirty.reset();
		m_decided = false;
		m_running = false;
	}
	Correction Correct(u32 frame, const Inputs& inputs);
	bool HasChangedInput(u32 frame, const Inputs& inputs) const;
	// Inputs strictly before boundary are final. Checks waiting on a correction
	// become publishable only after the corrected frame actually returns.
	bool Confirm(u32 boundary);
	// A session with no further input can finish pending corrections at its current boundary.
	bool Advance(const std::optional<Inputs>& inputs, const BetweenJobs& between_jobs = {});
	// A presented frame runs in the normal dispatcher. Begin after draining any
	// corrections, then finish at the next returned event test with its VSync check.
	bool BeginFrame(const Inputs& inputs);
	bool FinishFrame(std::optional<u64> check, Timer::Value exec_ticks, RunMode mode = RunMode::Normal);

	u32 Frame() const { return m_frame; }
	u32 Confirmed() const { return m_confirmed; }
	u32 CorrectionEnd() const { return m_end; }
	u32 Restored() const { return m_restored; }
	u64 Repeated() const { return m_repeated; }
	struct Depth
	{
		u32 restored = 0;
		u32 reconstructed = 0;
		u64 repeated = 0;
		RollbackSnapshots::Timing timing;
	};
	const Depth& AtDepth(u32 depth) const { return m_depths[depth - 1]; }
	bool ReturnToConfirmed();
	bool GraphicsCaptured() const { return m_snapshots.GraphicsCaptured(); }
	bool VU1Captured() const { return m_snapshots.VU1Captured(); }
	void ReportMetrics() const;

private:
	// At maximum depth the input immediately before the oldest correctable frame
	// can still be needed to reconstruct its starting state.
	static constexpr u32 LOG_CAPACITY = 2 * CAPACITY;
	struct Entry
	{
		u32 frame;
		Inputs inputs;
		std::optional<u64> check;
		Timer::Value exec_ticks = 0;
	};
	bool Run(RunMode mode);
	bool DecideCapture();
	bool RestoreBoundary(u32 boundary, bool positioning);
	void Publish();

	// Bounded CPU-side history. Each decision belongs to one generation of a
	// boundary, including the endpoint reused at the next BeginFrame.
	enum class Action : u8
	{
		Capture,
		SkipConfirmed,
		SkipFast,
		Reconstruct,
		Reposition,
		Discarded,
	};
	struct Sample
	{
		u64 ordinal;
		Timer::Value active, median, capture, predicted;
		u32 boundary, confirmed, requested, correction, first;
		u8 depth;
		RunMode mode;
		Action action;
		bool previous;
	};
	void Record(u32 boundary, Action action, bool previous, Timer::Value capture = 0, Timer::Value predicted = 0);

	RollbackSnapshots m_snapshots;
	std::array<Entry, LOG_CAPACITY> m_log = {};
	Execute m_execute;
	PublishCheck m_publish;
	u32 m_frame = 0;
	u32 m_confirmed = 0;
	u32 m_requested = 0;
	std::optional<u32> m_dirty;
	bool m_decided = false;
	bool m_running = false;
	u32 m_restored = 0;
	u64 m_repeated = 0;
	std::array<Depth, CAPACITY> m_depths = {};

	RunMode m_last_mode = RunMode::Normal;
	Timer::Value m_last_exec = 0;
	std::array<Timer::Value, 15> m_capture_history = {};
	u32 m_capture_samples = 0;
	Timer::Value m_capture_median = 0;
	u32 m_first = 0;
	u32 m_end = 0;
	u32 m_skipped_confirmed = 0;
	u32 m_skipped_fast_normal = 0;
	u32 m_skipped_fast_rerun = 0;
	u32 m_reconstructed = 0;
	RollbackSnapshots::Timing m_reconstruct, m_reposition_reconstruct;
	RollbackSnapshots::Timing m_active_normal, m_active_rerun;
	std::atomic<u64> m_ordinal{0};
	std::array<Sample, 64> m_history = {};
};
