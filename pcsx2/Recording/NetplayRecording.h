// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "Recording/InputRecordingFile.h"
#include "RollbackCore.h"
#include "common/FileSystem.h"
#include "common/Threading.h"

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <span>

// One producer on the emulation thread and one file owner. Queue each complete
// confirmation together with the periodic check (if any) that it makes final.
class NetplayRecording final
{
public:
	using Inputs = RollbackCore::Inputs;
	struct Check
	{
		u32 frame;
		u64 checksum;
	};
	struct Result
	{
		u32 frames;
		u32 checks;
		u32 peak;
		bool overflow;
		const char* error;
	};

	// More than 16 seconds even when a new batch is confirmed every VSync.
	static constexpr u32 CAPACITY = 1024;
	~NetplayRecording();
	bool Start(std::unique_ptr<InputRecordingFile> movie, FileSystem::ManagedCFilePtr checks);
	bool Enqueue(u32 first, std::span<const Inputs> pairs, std::optional<Check> check);
	Result Stop();

private:
	struct Batch
	{
		std::array<Inputs, RollbackCore::CAPACITY> pairs;
		u32 count;
		std::optional<Check> check;
	};

	void Run();
	bool Write(const Batch& batch);
	bool Checkpoint(const Check* check);
	bool Fail(const char* reason);

	std::array<Batch, CAPACITY> m_queue;
	alignas(64) std::atomic<u32> m_head{0};
	u32 m_accepted = 0;
	u32 m_peak = 0;
	bool m_overflow = false;
	alignas(64) std::atomic<u32> m_tail{0};
	std::atomic<bool> m_stopping{false};
	std::atomic<const char*> m_error{nullptr};
	Threading::WorkSema m_wake;
	Threading::Thread m_writer;

	// Only the writer touches these after startup. Stop reads the totals after joining.
	std::unique_ptr<InputRecordingFile> m_movie;
	FileSystem::ManagedCFilePtr m_checks;
	u32 m_written = 0;
	u32 m_committed = 0;
	u32 m_check_count = 0;
};
