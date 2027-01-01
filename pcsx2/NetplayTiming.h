// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

#include <string>
#include <type_traits>

namespace NetplayTiming
{
	// A send interval may cross a nested input poll during rollback. Scopes restore the
	// previous charge after each nested operation, even when a new interval just began.
	enum class CPU : u8
	{
		Other, Execute, Limiter, Host, Poll, Rollback, GSWait, GSQueue, Audio, Record, Remote, Network, Capture, Disabled
	};
	enum class GS : u8
	{
		Idle, Present, Shader, Pipeline, Work, Disabled
	};

	inline thread_local CPU cpu_phase = CPU::Disabled;
	inline thread_local GS gs_phase = GS::Disabled;
	void Switch(CPU phase);
	void Switch(GS phase);

	// Auto-scaling measures only the blocking part of a graphics operation,
	// independently of the broader diagnostic phases and whether we record them.
	class GraphicsWait
	{
	public:
		explicit GraphicsWait(bool active = true);
		~GraphicsWait();
		GraphicsWait(const GraphicsWait&) = delete;
		GraphicsWait& operator=(const GraphicsWait&) = delete;

	private:
		const bool m_active;
	};
	u64 GetGraphicsWaitTicks();

	template <typename Phase>
	class Scope
	{
	public:
		explicit Scope(Phase next) : m_previous(Current())
		{
			if (m_previous != Phase::Disabled && m_previous != next)
				Switch(next);
		}
		~Scope()
		{
			if (m_previous != Phase::Disabled && Current() != Phase::Disabled && Current() != m_previous)
				Switch(m_previous);
		}
		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;

	private:
		static Phase Current()
		{
			if constexpr (std::is_same_v<Phase, CPU>)
				return cpu_phase;
			else
				return gs_phase;
		}
		const Phase m_previous;
	};

	void Start(const std::string& recording, bool host, u32 delay, u32 cap);
	void Stop();
	void Deadline(u64 target);
	void Sample();
	void Send(u32 frame, u32 remote_until, u32 confirmed, bool idle);
	void WaitBegin();
	void WaitEnd();
	void CorrectionBegin();
	void CorrectionEnd(u32 depth);
	void ExecuteBegin(u32 frame);
	void ExecuteEnd();
	void SilentFrame(u32 frame);

	// Metadata travels in unused words of the existing VSync command.
	void QueueVSync(u32* metadata, u32* clock);
	void BeginVSync(const u32* flags, const u32* clock);
	void EndVSync();
	void BeginPresent();
	void EndPresent(bool presented);
} // namespace NetplayTiming
