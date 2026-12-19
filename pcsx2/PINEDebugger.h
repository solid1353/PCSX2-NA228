// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace PINEServer
{
	// Valid only on the PINE client thread.
	bool ClientConnected();

	namespace Debugger
	{
		struct Request
		{
			u8 command;
			u8 cpu = 0;
			u8 kind = 0; // point kind or step mode
			u32 argument = 0; // address, thread ID, point ID or VBlank limit
			u32 size = 0;
			std::string expression;
		};

		std::optional<Request> ParseRequest(u8 opcode, std::span<const u8> payload, u32& consumed);

		struct Access
		{
			u32 address;
			u32 size;
		};
		Access GetAccess(u32 base, u32 op, u32 flags);

		bool Command(u64 owner, u8 opcode, std::span<const u8> payload, u32& consumed, std::vector<u8>& reply);
		void OnClientDisconnected(u64 owner);

		// All debugger state and instruction hooks below are CPU-thread only.
		void Reset();
		void OnVMPaused();
		void OnVMResumed();
		void OnInputFrameProcessed();

		extern u8 g_active_cpus;
		inline bool Active(u8 cpu) { return (g_active_cpus & cpu) != 0; }
		bool NeedsCheck(u8 cpu, u32 pc);
		bool Check(u8 cpu);
	}
}
