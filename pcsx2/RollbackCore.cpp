// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "RollbackCore.h"
#include "RollbackPerfBench.h"

#include "common/Console.h"
#include "fmt/format.h"

#include <algorithm>

RollbackCore::RollbackCore(Execute execute, PublishCheck publish, u32 capacity)
	: m_snapshots(capacity), m_execute(execute), m_publish(publish)
{
}

RollbackCore::Correction RollbackCore::Correct(u32 frame, const Inputs& inputs)
{
	if (frame >= m_frame)
		return Correction::Unplayed;
	if (m_frame - frame > m_snapshots.Capacity())
		return Correction::OutsideRing;
	if (frame < m_requested)
		return Correction::Confirmed;

	Entry& entry = m_log[frame % LOG_CAPACITY];
	if (entry.frame != frame)
		return Correction::OutsideRing;
	if (entry.inputs == inputs)
		return Correction::Unchanged;

	entry.inputs = inputs;
	m_dirty = std::min(frame, m_dirty.value_or(frame));
	return Correction::Changed;
}

bool RollbackCore::HasChangedInput(u32 frame, const Inputs& inputs) const
{
	if (frame >= m_frame || frame < m_requested || m_frame - frame > m_snapshots.Capacity())
		return false;
	const Entry& entry = m_log[frame % LOG_CAPACITY];
	return entry.frame == frame && entry.inputs != inputs;
}

void RollbackCore::Publish()
{
	while (m_confirmed < m_requested && m_confirmed < m_frame)
	{
		const auto& entry = m_log[m_confirmed % LOG_CAPACITY];
		if (entry.check)
			m_publish(m_confirmed + 1, *entry.check);
		m_confirmed++;
	}
}

bool RollbackCore::Confirm(u32 boundary)
{
	if (boundary < m_requested || boundary > m_frame)
		return false;
	m_requested = boundary;
	if (!m_dirty)
		Publish();
	return true;
}

void RollbackCore::Record(u32 boundary, Action action, bool previous, Timer::Value capture, Timer::Value predicted)
{
	const bool correction = m_last_mode != RunMode::Normal || action == Action::Discarded;
	const u64 ordinal = m_ordinal.load(std::memory_order_relaxed);
	m_history[ordinal % m_history.size()] = {ordinal + 1, m_last_exec, m_capture_median, capture, predicted,
		boundary, m_confirmed, m_requested, correction ? m_restored : 0, correction ? m_first : 0,
		static_cast<u8>(correction ? m_end - m_first : 0), m_last_mode, action, previous};
	m_ordinal.store(ordinal + 1, std::memory_order_release);
}

bool RollbackCore::DecideCapture()
{
	// At full depth keep the oldest anchor. Confirmation can make room later,
	// so leave this boundary undecided until then.
	if (m_decided || m_frame - m_confirmed >= m_snapshots.Capacity())
		return true;

	const bool previous = m_frame != 0 && m_snapshots.Has(m_frame - 1);
	if (m_last_mode == RunMode::Repeated && m_frame < m_requested)
	{
		m_skipped_confirmed++;
		Record(m_frame, Action::SkipConfirmed, previous);
	}
	else if (previous && m_last_exec && m_last_exec * 5 < m_capture_median * 4)
	{
		// Even the first unconfirmed boundary can use the preceding image.
		// Requiring that exact image limits reconstruction to a single frame.
		if (m_last_mode == RunMode::Repeated)
			m_skipped_fast_rerun++;
		else
			m_skipped_fast_normal++;
		Record(m_frame, Action::SkipFast, true);
	}
	else
	{
		// Capturing the confirmed boundary itself replaces its old anchor. At
		// capacity one this may be the only slot available.
		u32 keep_from = m_confirmed;
		if (m_frame > m_confirmed)
		{
			const auto anchor = m_snapshots.FindAnchor(m_confirmed);
			if (!anchor || m_confirmed - *anchor > 1)
				return false;
			keep_from = *anchor;
		}
		const auto elapsed = m_snapshots.Capture(m_frame, keep_from);
		if (!elapsed)
			return false;
		if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active && bench.in_correction)
			bench.trial.rerun_caps++;
		Record(m_frame, Action::Capture, previous, *elapsed);
		if (*elapsed)
		{
			m_capture_history[m_capture_samples++ % m_capture_history.size()] = *elapsed;
			if (m_capture_samples >= m_capture_history.size())
			{
				auto sorted = m_capture_history;
				std::sort(sorted.begin(), sorted.end());
				m_capture_median = sorted[sorted.size() / 2];
			}
		}
	}
	m_decided = true;
	return true;
}

bool RollbackCore::BeginFrame(const Inputs& inputs)
{
	if (m_running || m_dirty || m_frame - m_confirmed >= m_snapshots.Capacity() || !DecideCapture())
		return false;
	m_log[m_frame % LOG_CAPACITY] = {m_frame, inputs, std::nullopt};
	m_running = true;
	return true;
}

bool RollbackCore::FinishFrame(std::optional<u64> check, Timer::Value exec_ticks, RunMode mode)
{
	if (!m_running)
		return false;
	Entry& entry = m_log[m_frame % LOG_CAPACITY];
	entry.check = check;
	entry.exec_ticks = exec_ticks;
	m_last_exec = exec_ticks;
	m_last_mode = mode;
	if (exec_ticks)
		(mode == RunMode::Repeated ? m_active_rerun : m_active_normal).Record(m_frame, exec_ticks);
	m_running = false;
	m_frame++;
	m_decided = false;
	Publish();
	return true;
}

bool RollbackCore::Run(RunMode mode)
{
	const Entry& entry = m_log[m_frame % LOG_CAPACITY];
	if (entry.frame != m_frame)
		return false;
	std::optional<u64> check;
	m_running = true;
	const auto start = Timer::GetCurrentValue();
	if (!m_execute(m_frame, entry.inputs, mode, check))
		return false;
	const auto end = Timer::GetCurrentValue();
	const Timer::Value exec_ticks = end > start ? end - start : 0;
	if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active && mode == RunMode::Repeated)
		bench.trial.rerun_exec += exec_ticks;
	if (!FinishFrame(check, exec_ticks, mode))
		return false;
	if (mode == RunMode::Repeated)
		m_repeated++;
	return DecideCapture();
}

bool RollbackCore::RestoreBoundary(u32 boundary, bool positioning)
{
	const auto anchor = m_snapshots.FindAnchor(boundary);
	if (!anchor || boundary - *anchor > 1)
		return false;
	const bool previous = !m_decided && m_frame && m_snapshots.Has(m_frame - 1);
	if (!(positioning ? m_snapshots.RestorePosition(*anchor) : m_snapshots.Restore(*anchor)))
		return false;
	// The restore drained all earlier GS markers. A skipped replacement must
	// never find a matching frame number from the discarded timeline.
	m_snapshots.InvalidateAfter(boundary);
	if (!positioning)
	{
		m_restored++;
		m_depths[m_end - m_first - 1].restored++;
	}
	if (!m_decided)
		Record(m_frame, Action::Discarded, previous);

	if (*anchor != boundary)
	{
		// The preceding input and its check are unchanged. Rebuild only the
		// machine state, leaving the published prefix and the input log intact.
		const Entry& entry = m_log[*anchor % LOG_CAPACITY];
		if (entry.frame != *anchor)
			return false;
		std::optional<u64> unused;
		const auto start = Timer::GetCurrentValue();
		if (!m_execute(*anchor, entry.inputs, RunMode::Reconstruct, unused))
			return false;
		const auto end = Timer::GetCurrentValue();
		m_last_exec = end > start ? end - start : 0;
		m_last_mode = RunMode::Reconstruct;
		if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active && !positioning)
		{
			bench.trial.reconstruct += m_last_exec;
			bench.trial.reconstructed++;
		}
		if (positioning)
			m_reposition_reconstruct.Record(*anchor, m_last_exec);
		else
		{
			m_reconstructed++;
			m_depths[m_end - m_first - 1].reconstructed++;
			m_reconstruct.Record(*anchor, m_last_exec);
		}
		Record(boundary, positioning ? Action::Reposition : Action::Reconstruct, true, 0, entry.exec_ticks);
	}
	m_frame = boundary;
	// Exact and reconstructed boundaries already had their capture decision.
	m_decided = true;
	return true;
}

bool RollbackCore::Advance(const std::optional<Inputs>& inputs, const BetweenJobs& between_jobs)
{
	if (m_running)
		return false;
	if (m_dirty)
	{
		m_end = m_frame;
		m_first = *m_dirty;
		Depth& depth = m_depths[m_end - m_first - 1];
		const auto start = Timer::GetCurrentValue();
		auto& bench = RollbackPerfBench::Get();
		const bool bench_corr = bench.enabled && bench.trial.active;
		if (bench_corr)
			bench.in_correction = true;
		if (!RestoreBoundary(m_first, false))
		{
			if (bench_corr)
				bench.in_correction = false;
			return false;
		}
		m_dirty.reset();
		if (between_jobs)
			between_jobs();
		while (m_frame < m_end)
		{
			if (!Run(RunMode::Repeated))
			{
				if (bench_corr)
					bench.in_correction = false;
				return false;
			}
			depth.repeated++;
			if (between_jobs && m_frame < m_end)
				between_jobs();
		}
		if (bench_corr)
		{
			bench.trial.corr_total = Timer::GetCurrentValue() - start;
			bench.in_correction = false;
		}
		depth.timing.Add(m_first, start);
	}

	if (!inputs)
		return true;
	return BeginFrame(*inputs) && Run(RunMode::Normal);
}

bool RollbackCore::ReturnToConfirmed()
{
	if (m_running || m_dirty || m_confirmed != m_requested)
		return false;
	if (m_frame == m_confirmed)
		return true;
	return RestoreBoundary(m_confirmed, true);
}

void RollbackCore::ReportMetrics() const
{
	m_snapshots.ReportMetrics();
	Console.WriteLnFmt("Netplay snapshot: skipped_confirmed={} skipped_fast_normal={} skipped_fast_rerun={} "
					   "reconstructed={} replay_reconstructed={}",
		m_skipped_confirmed, m_skipped_fast_normal, m_skipped_fast_rerun, m_reconstructed, m_reposition_reconstruct.count);
	m_active_normal.Report("active_normal");
	m_active_rerun.Report("active_rerun");
	m_reconstruct.Report("reconstruct");
	if (m_reposition_reconstruct.count)
		m_reposition_reconstruct.Report("replay_reconstruct");
	for (u32 depth = 1; depth <= CAPACITY; depth++)
	{
		const Depth& counts = AtDepth(depth);
		if (counts.timing.count)
		{
			counts.timing.Report(fmt::format("correction_depth_{}", depth).c_str());
			Console.WriteLnFmt("Netplay snapshot: depth={} reconstructed={}", depth, counts.reconstructed);
		}
	}
}
