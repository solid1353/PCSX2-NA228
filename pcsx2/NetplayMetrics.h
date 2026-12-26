// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "Netplay.h"
#include "RollbackCore.h"

enum class GSRendererType : s8;

namespace Netplay
{
	struct MemoryRange
	{
		u64 start = 0, peak = 0, end = 0;

		void Add(u64 bytes)
		{
			if (!bytes)
				return;
			if (!start)
				start = bytes;
			if (bytes > peak)
				peak = bytes;
			end = bytes;
		}
	};

	struct FailedCheck
	{
		u32 frame;
		u64 local, remote;
		std::array<u64, 2> cycles;
		std::vector<u64> blocks;
	};

	// A local, per-match summary for the app. No room, identity, network
	// addresses, input, player data or diagnostic text goes into this structure.
	struct MatchMetrics
	{
		bool host = false;
		LiveTiming timing;
		u64 duration_ms = 0;
		u32 frames = 0;
		u32 confirmed = 0;
		u32 checks = 0;
		u32 matched = 0;
		std::optional<u32> last_matched_frame;
		std::optional<FailedCheck> first_failed_check;
		bool peer_left = false;
		u32 remote_until = 0, peer_ack_until = 0, local_until = 0;
		u32 predicted = 0, resolved = 0, wrong = 0, corrected = 0, propagated = 0;
		u32 cap_waits = 0;
		double cap_wait_ms = 0, max_cap_wait_ms = 0;
		MemoryRange process_bytes, graphics_bytes;
		std::array<u32, RollbackCore::CAPACITY> depth_counts{};
		u64 resimulated = 0;
		double speed_pct = 0;
		std::optional<bool> relayed;
		std::optional<GSRendererType> renderer;
		float resolution_scale = 1.0f;
		std::string cpu;
		std::string gpu;

		static u32 ExitCode(std::string_view code);
		void Ping(u64 sent);
		void Pong(u64 sent, double rtt_ms);
		void ReadGraphics(); // GS thread, before the final drain
		std::string Serialize(std::string_view code) const;
		bool Write(const std::string& recording, std::string_view code) const;

	private:
		// Accept one response per actual live probe, including late arrivals.
		std::array<u64, 64> m_pending{};
		size_t m_next = 0;
		std::vector<double> m_rtt;
		double m_jitter_sum = 0;
	};
} // namespace Netplay
