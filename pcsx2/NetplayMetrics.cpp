// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "NetplayMetrics.h"
#include "NetplayFiles.h"
#include "GS/GS.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSRenderer.h"
#include "common/FileSystem.h"
#include "common/StringUtil.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Netplay
{
	void MatchMetrics::Ping(u64 sent)
	{
		m_pending[m_next++ % m_pending.size()] = sent;
	}

	void MatchMetrics::Pong(u64 sent, double rtt_ms)
	{
		const auto probe = std::find(m_pending.begin(), m_pending.end(), sent);
		if (!sent || probe == m_pending.end() || !std::isfinite(rtt_ms) || rtt_ms < 0)
			return;
		*probe = 0;
		if (!m_rtt.empty())
			m_jitter_sum += std::abs(rtt_ms - m_rtt.back());
		m_rtt.push_back(rtt_ms);
	}

	void MatchMetrics::ReadGraphics()
	{
		if (!g_gs_renderer)
			return;
		renderer = GSGetCurrentRenderer();
		resolution_scale = g_gs_renderer->GetUpscaleMultiplier();
		if (g_gs_device)
			gpu = g_gs_device->GetName();
	}

	static const char* RendererName(std::optional<GSRendererType> renderer)
	{
		switch (renderer.value_or(GSRendererType::Auto))
		{
			case GSRendererType::DX11:
				return "d3d11";
			case GSRendererType::DX12:
				return "d3d12";
			case GSRendererType::OGL:
				return "opengl";
			case GSRendererType::VK:
				return "vulkan";
			case GSRendererType::Metal:
				return "metal";
			case GSRendererType::SW:
				return "software";
			case GSRendererType::Null:
				return "null";
			default:
				return "unknown";
		}
	}

	// Append only. Indices are also the numeric reasons in the network trace.
	static constexpr std::string_view exit_codes[] = {
		"other", "stopped", "left", "out_of_sync", "connection_broke", "stopped_responding", "rollback_failed",
		"boot_failed", "setup_failed", "no_route", "never_connected", "room_missing", "room_taken", "server_unreachable",
		"server_refused", "different_build", "different_game", "different_bios", "different_state", "game_unreadable",
		"bios_unreadable", "state_unreadable"};

	u32 MatchMetrics::ExitCode(std::string_view code)
	{
		for (u32 i = 1; i < std::size(exit_codes); ++i)
		{
			if (code == exit_codes[i])
				return i;
		}
		return 0;
	}

	// Only the CPU package brand and the active device's model are candidates.
	// Omit unrecognized or unsafe labels instead of serializing arbitrary strings.
	static std::string_view Model(std::string_view label)
	{
		label = StringUtil::StripWhitespace(label);
		for (const std::string_view suffix : {" (Rosetta)", "/PCIe/SSE2", "/PCIe"})
		{
			if (label.ends_with(suffix))
				label.remove_suffix(suffix.size());
		}
		if (const auto frequency = label.find(" @ "); frequency != std::string_view::npos)
			label = label.substr(0, frequency);
		if (label.empty() || label.size() > 96 ||
			label.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ()+-") != std::string_view::npos)
			return {};
		// Avoid annotations that some virtual devices append to the brand.
		std::string lower(label);
		for (char& ch : lower)
		{
			if (ch >= 'A' && ch <= 'Z')
				ch += 'a' - 'A';
		}
		for (const std::string_view annotation : {"driver", "serial", "uuid", " guid", " id ", " user"})
		{
			if (lower.find(annotation) != std::string::npos)
				return {};
		}
		for (const std::string_view vendor : {"AMD ", "ATI ", "Intel ", "Intel(R) ", "NVIDIA ", "Apple ", "Qualcomm ", "Radeon ", "GeForce "})
		{
			if (label.starts_with(vendor))
				return label;
		}
		if (label.size() > 9 && label[0] >= '0' && label[0] <= '9' && label.find(" Gen Intel") < 6)
			return label;
		return {};
	}

	std::string MatchMetrics::Serialize(std::string_view code) const
	{
		std::string median = "null", peak = "null", jitter = "null";
		if (!m_rtt.empty())
		{
			std::vector<double> sorted(m_rtt);
			std::sort(sorted.begin(), sorted.end());
			const size_t mid = sorted.size() / 2;
			median = fmt::format("{:.3f}", (sorted[(sorted.size() - 1) / 2] + sorted[mid]) / 2);
			peak = fmt::format("{:.3f}", sorted.back());
			if (sorted.size() > 1)
				jitter = fmt::format("{:.3f}", m_jitter_sum / (sorted.size() - 1));
		}

		const char* route = !relayed ? "unknown" : (*relayed ? "relay" : "direct");
		std::string result = fmt::format(
			"{{\"version\":1,\"host\":{},\"delay\":{},\"cap\":{},\"duration_ms\":{},"
			"\"frames\":{},\"confirmed\":{},\"checks\":{},\"matched\":{},"
			"\"depth_counts\":[{}],\"resimulated\":{},\"speed_pct\":{:.3f},"
			"\"ping_samples\":{},\"ping_median_ms\":{},\"ping_peak_ms\":{},\"jitter_ms\":{},"
			"\"route\":\"{}\",\"end_reason\":\"{}\",\"renderer\":\"{}\",\"resolution_scale\":{}",
			host, timing.delay, timing.cap, duration_ms, frames, confirmed, checks, matched, fmt::join(depth_counts, ","),
			resimulated, std::isfinite(speed_pct) ? speed_pct : 0.0, m_rtt.size(), median, peak, jitter, route,
			exit_codes[ExitCode(code)], RendererName(renderer), std::isfinite(resolution_scale) && resolution_scale > 0 ? resolution_scale : 1.0f);
		result += fmt::format(",\"exit_frame\":{},\"peer_left\":{},\"remote_until\":{},\"peer_ack_until\":{},\"local_until\":{},"
							  "\"predicted\":{},\"resolved\":{},\"wrong\":{},\"corrected\":{},\"propagated\":{},"
							  "\"cap_waits\":{},\"cap_wait_ms\":{:.3f},\"max_cap_wait_ms\":{:.3f}",
			frames, peer_left, remote_until, peer_ack_until, local_until, predicted, resolved, wrong, corrected,
			propagated, cap_waits, cap_wait_ms, max_cap_wait_ms);
		const auto memory = [&](const char* name, const MemoryRange& bytes) {
			if (bytes.start)
				result += fmt::format(",\"{}\":{{\"start\":{},\"peak\":{},\"end\":{}}}", name, bytes.start, bytes.peak, bytes.end);
		};
		memory("process_bytes", process_bytes);
		memory("graphics_bytes", graphics_bytes);
		if (last_matched_frame)
			result += fmt::format(",\"last_matched_frame\":{}", *last_matched_frame);
		if (first_failed_check)
		{
			const FailedCheck& check = *first_failed_check;
			result += fmt::format(",\"first_failed_check\":{{\"frame\":{},\"local\":\"{:016x}\",\"remote\":\"{:016x}\","
								  "\"ee_cycle\":{},\"iop_cycle\":{},\"blocks\":[",
				check.frame, check.local, check.remote, check.cycles[0], check.cycles[1]);
			for (size_t i = 0; i < check.blocks.size(); ++i)
				result += fmt::format("{}\"{:016x}\"", i ? "," : "", check.blocks[i]);
			result += "]}";
		}
		if (const auto name = Model(cpu); !name.empty())
			result += fmt::format(",\"cpu\":\"{}\"", name);
		if (const auto name = Model(gpu); !name.empty())
			result += fmt::format(",\"gpu\":\"{}\"", name);
		result += "}\n";
		return result;
	}

	bool MatchMetrics::Write(const std::string& recording, std::string_view code) const
	{
		const std::string path = MatchFiles{recording}.Metrics();
		const std::string temporary = path + ".tmp";
		const std::string data = Serialize(code);
		std::FILE* fp = FileSystem::OpenCFile(temporary.c_str(), "wbx");
		if (!fp)
			return false;
		const bool written = std::fwrite(data.data(), 1, data.size(), fp) == data.size() && !std::ferror(fp);
		if (std::fclose(fp) == 0 && written && FileSystem::RenamePath(temporary.c_str(), path.c_str()))
			return true;
		FileSystem::DeleteFilePath(temporary.c_str());
		return false;
	}
} // namespace Netplay
