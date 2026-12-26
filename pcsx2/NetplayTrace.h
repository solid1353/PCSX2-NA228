// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

#include <string>

namespace Netplay
{
	struct MatchMetrics;

	namespace Trace
	{
		// Record only numeric metadata. The transport must never forward packet payloads here.
		enum class Kind : u32
		{
			InputSent = 1, InputReceived, InputFailed, Processed, Ping, Route, Ice, Consent,
			Prediction, Correction, WaitBegin, WaitEnd, Controller, Sent, Received, Failed,
			Resolved, Memory, ControllerActivity, Exit
		};

		void Start(const std::string& path);
		void Stop(MatchMetrics* metrics = nullptr);
		void Frame(u32 frame);
		void Event(Kind kind, u32 a = 0, u32 b = 0, u32 c = 0, u32 d = 0);
		void SampleGraphics(); // GS thread
	}
} // namespace Netplay
