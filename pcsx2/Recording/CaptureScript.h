// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/FileSystem.h"
#include "common/Pcsx2Defs.h"

#include <functional>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CaptureScript
{

	struct Read
	{
		enum class Type
		{
			U32,
			U16,
			S16,
			U8,
			F32 // Logs only: the 32-bit float's bits, printed as a float.
		};
		struct Transform
		{
			bool shift;
			u32 operand;
		};
		Type type = Type::U32;
		std::unique_ptr<Read> pointer;
		u64 offset = 0;
		std::vector<Transform> transforms;
		std::optional<u64> ResolveAddress(std::span<const u8> ram) const;
		std::optional<s64> Evaluate(std::span<const u8> ram) const;
		// The value as a log prints it, or "-" when the read fails.
		std::string Format(std::span<const u8> ram) const;
	};

	struct Comparison
	{
		enum class Operator
		{
			Equal,
			NotEqual,
			Less,
			LessEqual,
			Greater,
			GreaterEqual
		};
		Read read;
		Operator op;
		s64 number;
		bool Evaluate(std::span<const u8> ram) const;
	};

	// OR of AND groups: && binds more tightly than ||.
	using Condition = std::vector<std::vector<Comparison>>;

	// The pad-read hook: an EE instruction, run right after the game copies a pad's packet, at which the script's
	// pad state is written into that copy, so scripted input reaches the game at its own read.
	struct Hook
	{
		u32 pc = 0;
		u32 word = 0; // The instruction expected at pc; a fire over any other word is ignored.
		Read counter; // The game's update counter.
		u32 record_register = 0; // The pad record's pointer is the word at this register plus record_offset.
		u32 record_offset = 0;
		u32 port_offset = 0; // The record's port byte.
		u32 packet_offset = 0; // The record's packet copy: buttons at +2, sticks at +4, pressures at +8.
		u32 nonzero_register = 0; // Zero here means the game copied no packet.
	};

	struct Statement
	{
		enum class Type
		{
			Wait,
			WaitChanges,
			Load,
			Run,
			Hold,
			Sticks,
			Capture,
			Stop,
			Log,
			LogStop,
			Hook,
			Updates,
			At
		};
		Type type;
		u64 frames = 0;
		u32 pad = 0; // Hold and sticks: the pad port they drive.
		u16 buttons = 0;
		std::array<u8, 4> sticks = {127, 127, 127, 127}; // Right X/Y, left X/Y, as stored in PadData.
		Condition condition;
		Read change_read;
		std::string path;
		std::vector<Read> log_reads;
		Hook hook;
		bool on_change = false; // Updates: starts when change_read changes, not on condition.
		u64 update_count = 0; // Updates: how many updates the update-keyed part lasts.
		u64 update = 0; // At: the update, counted from the start, at which it applies.
		Type at_type = Type::Hold; // At: hold or sticks.
	};
	using Program = std::vector<Statement>;
	std::optional<Program> Parse(std::string_view text, std::string* error);

	class Runner
	{
	public:
		// Capture arms the NEXT interval. Stop finalizes the already completed intervals.
		using CaptureAction = std::function<bool(const std::string&)>;
		using StopAction = std::function<bool()>;
		explicit Runner(Program program);
		bool Start(std::span<u8> ram, const CaptureAction& capture, const StopAction& stop);
		bool EndFrame(std::span<u8> ram, const CaptureAction& capture, const StopAction& stop);
		bool IsComplete() const
		{
			return m_statement == m_program.size() && m_error.empty() && m_update_phase != UpdatePhase::Armed &&
			       m_update_phase != UpdatePhase::Running;
		}
		bool IsCapturing() const { return m_capturing; }
		static constexpr u32 NUM_PADS = 2;
		// The bits of the buttons whose pressures the packet holds, in its order: Right, Left, Up, Down, Triangle,
		// Circle, Cross, Square, L1, R1, L2, R2.
		static constexpr unsigned PRESSURE_BITS[] = {5, 7, 4, 6, 12, 13, 14, 15, 10, 11, 8, 9};
		u16 GetButtons(u32 pad = 0) const { return m_buttons[pad]; }
		const std::array<u8, 4>& GetSticks(u32 pad = 0) const { return m_sticks[pad]; }
		u64 GetFrameCount() const { return m_frame; }
		const std::string& GetError() const { return m_error; }
		const Hook* GetHook() const { return m_hook ? &m_program[*m_hook].hook : nullptr; }
		// The hook PC ran: registers are the EE's 32 general registers' low words.
		void OnHook(std::span<u8> ram, std::span<const u32, 32> registers);

	private:
		enum class UpdatePhase
		{
			Idle,
			Armed, // Waiting at the hook for the start condition.
			Running,
			Done
		};
		bool Execute(std::span<u8> ram, const CaptureAction& capture, const StopAction& stop);
		bool Fail(std::string_view reason);
		void WriteLogLine(std::span<const u8> ram);
		bool StartsUpdates(std::span<const u8> ram) const;
		void ApplyAts();
		void WritePacket(std::span<u8> ram, u32 packet, u32 port) const;
		// The hook, the updates statement and the at statements, by index in the program.
		std::optional<size_t> m_hook;
		std::optional<size_t> m_updates;
		std::vector<size_t> m_ats;
		size_t m_next_at = 0;
		UpdatePhase m_update_phase = UpdatePhase::Idle;
		bool m_hook_matched = false; // A fire over the expected word has come since the updates statement ran.
		u64 m_frames_since_fire = 0;
		s64 m_last_counter = 0;
		bool m_rebase_counter = false; // A load ran during the update-keyed part.
		u64 m_update = 0;
		std::optional<s64> m_update_initial;
		FileSystem::ManagedCFilePtr m_update_log;
		// The open log, its reads, and the frames it has logged.
		FileSystem::ManagedCFilePtr m_log;
		const std::vector<Read>* m_log_reads = nullptr;
		u64 m_log_frame = 0;
		Program m_program;
		size_t m_statement = 0;
		u64 m_frame = 0;
		u64 m_elapsed = 0;
		std::optional<s64> m_initial_value;
		std::array<u16, NUM_PADS> m_buttons = {};
		std::array<std::array<u8, 4>, NUM_PADS> m_sticks = {{{127, 127, 127, 127}, {127, 127, 127, 127}}};
		bool m_capturing = false;
		std::string m_error;
	};

	// Launch-only runtime. Configure before CPU reset so RTC starts deterministically.
	namespace Runtime
	{
		bool Configure(std::string_view text, std::string* error);
		bool IsActive();
		bool DidComplete();
		void Start(bool exit_on_completion);
		void PrepareVideoFrame();
		void EndFrame();
		void ApplyInput();
		void CollectAudioSample(const float* sample);
		void Shutdown();
		// The pad-read hook's PC, which the EE recompiler and interpreter call OnHook at, or 1, never an
		// instruction's address, while no script installs one. Set before boot.
		extern u32 g_hook_pc;
		void OnHook();
	} // namespace Runtime
} // namespace CaptureScript
