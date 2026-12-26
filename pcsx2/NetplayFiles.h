// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Path.h"

namespace Netplay
{
	// A match folder reserves inputs.p2m2. Other names are standalone recordings.
	struct MatchFiles
	{
		const std::string& inputs;

		bool Pooled() const { return Path::GetFileName(inputs) == "inputs.p2m2"; }
		std::string Checks() const
		{
			return Pooled() ? Path::Combine(Path::GetDirectory(inputs), "checks.sync") : inputs + ".sync";
		}
		std::string Diagnostic(std::string_view name) const
		{
			return Path::Combine(Path::Combine(Path::GetDirectory(inputs), "diagnostics"), name);
		}
		std::string Metrics() const { return Pooled() ? Diagnostic("metrics.json") : inputs + ".metrics.json"; }
		std::string Timing() const { return Pooled() ? Diagnostic("timing.bin") : inputs + ".timing"; }
		std::string State() const { return Pooled() ? std::string() : inputs + "_SaveState.p2s"; }
	};
} // namespace Netplay
