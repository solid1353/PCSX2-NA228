// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "RollbackCore.h"

#include "fmt/format.h"

#include <algorithm>

RollbackCore::RollbackCore(Execute execute, PublishCheck publish)
	: m_execute(execute), m_publish(publish)
{
}

RollbackCore::Correction RollbackCore::Correct(u32 frame, const Inputs& inputs)
{
	if (frame >= m_frame)
		return Correction::Unplayed;
	if (m_frame - frame > CAPACITY)
		return Correction::OutsideRing;
	if (frame < m_requested)
		return Correction::Confirmed;

	Entry& entry = m_log[frame % CAPACITY];
	if (entry.frame != frame)
		return Correction::OutsideRing;
	if (entry.inputs == inputs)
		return Correction::Unchanged;

	entry.inputs = inputs;
	m_dirty = std::min(frame, m_dirty.value_or(frame));
	return Correction::Changed;
}

void RollbackCore::Publish()
{
	while (m_confirmed < m_requested && m_confirmed < m_frame)
	{
		const auto& entry = m_log[m_confirmed % CAPACITY];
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

bool RollbackCore::Capture()
{
	if (!m_captured)
		m_captured = m_snapshots.Capture(m_frame);
	return m_captured;
}

bool RollbackCore::Run(Entry& entry, bool repeated)
{
	entry.check.reset();
	if (entry.frame != m_frame || !m_execute(m_frame, entry.inputs, repeated, entry.check))
		return false;
	m_frame++;
	m_captured = false;
	if (repeated)
		m_repeated++;
	Publish();

	// At full depth the next boundary aliases the oldest unconfirmed input.
	// Keep that input's snapshot until a confirmation makes room for this one.
	return m_frame - m_confirmed == CAPACITY || Capture();
}

bool RollbackCore::Advance(const std::optional<Inputs>& inputs)
{
	if (m_dirty)
	{
		const u32 end = m_frame;
		const u32 first = *m_dirty;
		const auto start = Common::Timer::GetCurrentValue();
		if (!m_snapshots.Restore(first))
			return false;
		m_restored++;
		m_frame = first;
		m_captured = true;
		m_dirty.reset();
		while (m_frame < end)
		{
			if (!Run(m_log[m_frame % CAPACITY], true))
				return false;
		}
		m_correction_time[end - first - 1].Add(first, start);
	}

	if (!inputs)
		return true;
	if (m_frame - m_confirmed >= CAPACITY || !Capture())
		return false;
	Entry& entry = m_log[m_frame % CAPACITY];
	entry = {m_frame, *inputs, std::nullopt};
	return Run(entry, false);
}

bool RollbackCore::ReturnToConfirmed()
{
	if (m_dirty || m_confirmed != m_requested)
		return false;
	if (m_frame == m_confirmed)
		return true;
	if (!m_snapshots.RestorePosition(m_confirmed))
		return false;
	m_frame = m_confirmed;
	m_captured = true;
	return true;
}

void RollbackCore::ReportMetrics() const
{
	m_snapshots.ReportMetrics();
	for (u32 depth = 1; depth <= CAPACITY; depth++)
	{
		const auto& timing = m_correction_time[depth - 1];
		if (timing.count)
			timing.Report(fmt::format("correction_depth_{}", depth).c_str());
	}
}
