// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"
#include "common/Timer.h"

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
			Resolved, Memory, ControllerActivity, Exit,
			ControllerCost, RestoreCost, ExecutionCost, ServiceCost
		};

		enum class ControllerPhase : u32
		{
			Notification = 1, QueueLatency, SDLReload, XInputReload, DInputReload,
			PollEvent, PollEmpty, ReloadPollEvent, ReloadPollEmpty, Dispatch, ReloadDispatch,
			OpenDevice, CloseDevice, Vibration
		};

		bool Enabled();
		Common::Timer::Value QueueDeviceChange();
		void DequeueDeviceChange(Common::Timer::Value queued);

		struct ControllerCalls
		{
			u32 count = 0;
			Common::Timer::Value total = 0, longest = 0;

			void Add(Common::Timer::Value duration)
			{
				++count;
				total += duration;
				if (duration > longest)
					longest = duration;
			}
			void Report(ControllerPhase phase) const;
		};

		class ControllerScope
		{
		public:
			explicit ControllerScope(ControllerPhase phase);
			~ControllerScope();

		private:
			ControllerPhase m_phase;
			Common::Timer::Value m_start;
		};

		struct CorrectionCosts
		{
			Common::Timer::Value restore, rerun;
			Common::Timer::Value cpu_restore, gs_drain;
			Common::Timer::Value reconstruction, active_rerun;
			Common::Timer::Value service, cpu_capture;
		};
		void Correction(u32 first, u32 depth, const CorrectionCosts& costs);

		void Start(const std::string& path);
		void Stop(MatchMetrics* metrics = nullptr);
		void Frame(u32 frame);
		void Event(Kind kind, u32 a = 0, u32 b = 0, u32 c = 0, u32 d = 0);
		void SampleGraphics(); // GS thread
	}
} // namespace Netplay
