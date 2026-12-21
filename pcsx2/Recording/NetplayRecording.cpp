// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "NetplayRecording.h"

#include <algorithm>
#include <cstdio>

NetplayRecording::~NetplayRecording()
{
	Stop();
}

bool NetplayRecording::Start(std::unique_ptr<InputRecordingFile> movie, FileSystem::ManagedCFilePtr checks)
{
	// Opening and metadata setup happen before boot. No controller, VM or GS calls on the writer.
	if (m_movie || !movie || !checks || !movie->writeHeader() || !movie->flush())
		return false;
	m_movie = std::move(movie);
	m_checks = std::move(checks);
	return m_writer.Start([this]() { Run(); });
}

bool NetplayRecording::Fail(const char* reason)
{
	const char* expected = nullptr;
	m_error.compare_exchange_strong(expected, reason);
	return false;
}

bool NetplayRecording::Enqueue(u32 first, std::span<const Inputs> pairs, std::optional<Check> check)
{
	if (m_error.load(std::memory_order_acquire) || m_overflow)
		return false;
	if (first != m_accepted || pairs.size() > RollbackCore::CAPACITY ||
		(check && (check->frame < first || check->frame > first + pairs.size())))
		return Fail("invalid confirmation range");

	const u32 pos = m_head.load(std::memory_order_relaxed);
	const u32 used = pos - m_tail.load(std::memory_order_acquire);
	if (used == CAPACITY)
	{
		// Never resume after a gap. The consumer can still finalize everything accepted.
		m_overflow = true;
		return false;
	}
	Batch& batch = m_queue[pos % CAPACITY];
	std::copy(pairs.begin(), pairs.end(), batch.pairs.begin());
	batch.count = static_cast<u32>(pairs.size());
	batch.check = check;
	m_accepted += batch.count;
	m_peak = std::max(m_peak, used + 1);
	m_head.store(pos + 1, std::memory_order_release);
	// A checkpoint wakes the writer immediately. Between checkpoints amortize wakeups.
	if (check || (pos + 1) % 32 == 0)
		m_wake.NotifyOfWork();
	return true;
}

bool NetplayRecording::Checkpoint(const Check* check)
{
	// The frame count is the commit point. It can extend beyond the check boundary
	// when several missing inputs arrived together, but never beyond complete pairs.
	if (!m_movie->flush())
		return Fail("input flush");
	if (check)
	{
		std::FILE* fp = m_checks.get();
		if (std::fprintf(fp, "%u %016llx\n", check->frame, static_cast<unsigned long long>(check->checksum)) < 0 ||
			std::fflush(fp) != 0 || std::ferror(fp))
			return Fail("sync write or flush");
		m_check_count++;
	}
	if (m_written != m_committed && !m_movie->commitFrameCount(m_written))
		return Fail("frame count update");
	m_committed = m_written;
	return true;
}

bool NetplayRecording::Write(const Batch& batch)
{
	static_assert(sizeof(Inputs) == 36);
	if (batch.count && !m_movie->appendFrames(std::as_bytes(std::span(batch.pairs).first(batch.count))))
		return Fail("input write");
	m_written += batch.count;
	return !batch.check || Checkpoint(&*batch.check);
}

void NetplayRecording::Run()
{
	Threading::SetNameOfCurrentThread("Netplay Replay");
	u32 pos = 0;
	bool okay = true;
	while (okay)
	{
		m_wake.WaitForWork();
		const bool last = m_stopping.load(std::memory_order_acquire);
		const u32 limit = m_head.load(std::memory_order_acquire);
		while (pos != limit)
		{
			if (!Write(m_queue[pos % CAPACITY]))
			{
				okay = false;
				break;
			}
			m_tail.store(++pos, std::memory_order_release);
		}
		if (last)
			break;
	}
	if (okay && m_written != m_committed)
		Checkpoint(nullptr);
	if (std::fclose(m_checks.release()) != 0)
		Fail("sync close");
	if (!m_movie->close())
		Fail("recording close");
}

NetplayRecording::Result NetplayRecording::Stop()
{
	if (m_writer.Joinable())
	{
		m_stopping.store(true, std::memory_order_release);
		m_wake.NotifyOfWork();
		m_writer.Join();
	}
	return {m_committed, m_check_count, m_peak, m_overflow, m_error.load(std::memory_order_acquire)};
}
