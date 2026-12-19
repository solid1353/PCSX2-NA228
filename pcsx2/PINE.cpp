// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "BuildVersion.h"
#include "Common.h"
#include "Counters.h"
#include "GS/GS.h"
#include "GS/GSCapture.h"
#include "Host.h"
#include "MTGS.h"
#include "Elfheader.h"
#include "GS.h"
#include "ImGui/FullscreenUI.h"
#include "Input/InputManager.h"
#include "MTGS.h"
#include "Netplay.h"
#include "WaitingRoom.h"
#include "Recording/InputRecording.h"
#include "Recording/PadData.h"
#include "SaveState.h"
#include "PINE.h"
#include "PINEDebugger.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Pad/PadDualshock2.h"
#include "SIO/Sio.h"
#include "VMManager.h"
#include "vtlb.h"
#include "common/Error.h"
#include "common/Path.h"
#include "common/Threading.h"

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>
#include <sys/types.h>
#include <thread>

#include "fmt/format.h"

#if defined(_WIN32)
#define read_portable(a, b, c) (recv(a, (char*)b, c, 0))
#define write_portable(a, b, c) (send(a, (const char*)b, c, 0))
#define safe_close_portable(a) \
	do \
	{ \
		if ((a) >= 0) \
		{ \
			closesocket((a)); \
			(a) = INVALID_SOCKET; \
		} \
	} while (0)
#include "common/RedtapeWindows.h"
#include <WinSock2.h>
#else
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define read_portable(a, b, c) (recv(a, b, c, 0))
#ifdef MSG_NOSIGNAL
#define write_portable(a, b, c) (send(a, b, c, MSG_NOSIGNAL))
#else
#define write_portable(a, b, c) (send(a, b, c, 0))
#endif
#define safe_close_portable(a) \
	do \
	{ \
		if ((a) >= 0) \
		{ \
			close((a)); \
			(a) = -1; \
		} \
	} while (0)
#endif

#ifdef _WIN32

static bool InitializeWinsock()
{
	static bool initialized = false;
	if (initialized)
		return true;

	WSADATA wsa = {};
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return false;

	initialized = true;
	std::atexit([]() { WSACleanup(); });
	return true;
}

#endif

namespace PINEServer
{
	namespace AgentControl
	{
		static_assert(MAX_UNIFIED_SLOTS == Pad::NUM_CONTROLLER_PORTS);

		static std::mutex s_mutex;
		static std::condition_variable s_step_condition;
		static OverrideState s_overrides;
		static std::atomic_bool s_has_overrides{false};

		enum class StepStatus
		{
			Idle,
			Pending,
			AwaitingInputFrame,
			AwaitingRestoreBoundary,
			Completing,
			Complete,
			Aborted,
		};

		struct StepState
		{
			u64 sequence = 0;
			u64 owner = 0;
			StepStatus status = StepStatus::Idle;
			StepExecutionMode mode = StepExecutionMode::PausedFrameAdvance;
			u32 start_frame = 0;
			u32 end_frame = 0;
			u32 captured_frames = 0;
			std::optional<RunningStepFrameSequence> running_frames;
			std::vector<PadStateSnapshot> previous_states;
		};

		static StepState s_step;

		const PadStateBytes& GetNeutralPadState()
		{
			static constexpr PadStateBytes state = {
				0xFF,
				0xFF,
				PadData::ANALOG_VECTOR_NEUTRAL,
				PadData::ANALOG_VECTOR_NEUTRAL,
				PadData::ANALOG_VECTOR_NEUTRAL,
				PadData::ANALOG_VECTOR_NEUTRAL,
			};
			return state;
		}

		RunningStepFrameSequence::RunningStepFrameSequence(const u32 frame_count)
			: m_remaining_frames(frame_count)
		{
		}

		bool RunningStepFrameSequence::BeginInputFrame()
		{
			if (m_remaining_frames == 0 || m_awaiting_capture || m_awaiting_restore || m_complete)
				return false;

			m_awaiting_capture = true;
			return true;
		}

		bool RunningStepFrameSequence::FinishInputFrame()
		{
			if (!m_awaiting_capture)
				return false;

			m_awaiting_capture = false;
			m_remaining_frames--;
			if (m_remaining_frames == 0)
				m_awaiting_restore = true;
			return true;
		}

		bool RunningStepFrameSequence::FinishRestoreBoundary()
		{
			if (!m_awaiting_restore)
				return false;

			m_awaiting_restore = false;
			m_complete = true;
			return true;
		}

		bool RunningStepFrameSequence::IsAwaitingCapture() const
		{
			return m_awaiting_capture;
		}

		bool RunningStepFrameSequence::IsAwaitingRestore() const
		{
			return m_awaiting_restore;
		}

		bool RunningStepFrameSequence::IsComplete() const
		{
			return m_complete;
		}

		bool StepExecutionRequiresFrameAdvance(const StepExecutionMode mode)
		{
			return mode == StepExecutionMode::PausedFrameAdvance;
		}

		u32 GetRunningStepExclusiveEndFrame(const u32 captured_frame)
		{
			return captured_frame + 1;
		}

		bool OverrideState::SetStates(const std::span<const PadStateRecord> states, u64 owner)
		{
			if (states.empty() || states.size() > MAX_UNIFIED_SLOTS)
				return false;

			std::array<bool, MAX_UNIFIED_SLOTS> seen = {};
			for (const PadStateRecord& record : states)
			{
				if (record.slot >= MAX_UNIFIED_SLOTS || seen[record.slot] ||
					(IsControlled(record.slot) && m_owners[record.slot] != owner))
					return false;
				seen[record.slot] = true;
			}

			for (const PadStateRecord& record : states)
			{
				m_states[record.slot] = record.state;
				m_owners[record.slot] = owner;
			}
			return true;
		}

		std::vector<PadStateSnapshot> OverrideState::Capture(const std::span<const PadStateRecord> states) const
		{
			std::vector<PadStateSnapshot> snapshot;
			snapshot.reserve(states.size());
			for (const PadStateRecord& record : states)
				snapshot.push_back({record.slot, GetState(record.slot)});
			return snapshot;
		}

		std::vector<u8> OverrideState::Restore(const std::span<const PadStateSnapshot> states)
		{
			std::vector<u8> released;
			for (const PadStateSnapshot& snapshot : states)
			{
				if (snapshot.slot >= m_states.size())
					continue;

				if (snapshot.state.has_value())
				{
					m_states[snapshot.slot] = snapshot.state;
				}
				else if (m_states[snapshot.slot].has_value())
				{
					m_states[snapshot.slot].reset();
					m_owners[snapshot.slot] = 0;
					released.push_back(snapshot.slot);
				}
			}
			return released;
		}

		std::vector<u8> OverrideState::Release(const std::span<const u8> slots, u64 owner)
		{
			std::vector<u8> released;
			const auto release = [&](u8 slot) {
				if (IsControlled(slot) && (!owner || m_owners[slot] == owner))
				{
					released.push_back(slot);
					m_states[slot].reset();
					m_owners[slot] = 0;
				}
			};
			if (slots.empty())
			{
				for (u8 slot = 0; slot < m_states.size(); slot++)
					release(slot);
			}
			else
			{
				for (u8 slot : slots)
					release(slot);
			}
			return released;
		}

		bool OverrideState::IsControlled(const u8 slot) const
		{
			return slot < m_states.size() && m_states[slot].has_value();
		}

		bool OverrideState::HasAny() const
		{
			return std::ranges::any_of(m_states, [](const std::optional<PadStateBytes>& state) {
				return state.has_value();
			});
		}

		std::optional<PadStateBytes> OverrideState::GetState(const u8 slot) const
		{
			return slot < m_states.size() ? m_states[slot] : std::nullopt;
		}

		bool IsAgentControlAllowedForInputRecording(const bool active, const bool recording, const bool replaying)
		{
			return !active || (recording && !replaying);
		}

		static bool IsAgentControlAllowedForCurrentInputRecording()
		{
			const InputRecordingControls& controls = g_InputRecording.getControls();
			return IsAgentControlAllowedForInputRecording(
				g_InputRecording.isActive(), controls.isRecording(), controls.isReplaying());
		}

		static bool IsStepInProgress(const StepStatus status)
		{
			return status == StepStatus::Pending || status == StepStatus::AwaitingInputFrame ||
			       status == StepStatus::AwaitingRestoreBoundary || status == StepStatus::Completing;
		}

		static bool ParseRecords(const std::span<const u8> payload, const size_t count_offset,
			const size_t records_offset, const bool allow_empty, std::vector<PadStateRecord>* records,
			size_t* bytes_consumed)
		{
			if (payload.size() <= count_offset)
				return false;

			const size_t count = payload[count_offset];
			if ((!allow_empty && count == 0) || count > MAX_UNIFIED_SLOTS ||
				payload.size() < records_offset + count * (1 + PAD_STATE_SIZE))
			{
				return false;
			}

			std::array<bool, MAX_UNIFIED_SLOTS> seen = {};
			records->clear();
			records->reserve(count);
			for (size_t i = 0; i < count; i++)
			{
				const size_t offset = records_offset + i * (1 + PAD_STATE_SIZE);
				const u8 slot = payload[offset];
				if (slot >= MAX_UNIFIED_SLOTS || seen[slot])
					return false;

				seen[slot] = true;
				PadStateRecord& record = records->emplace_back();
				record.slot = slot;
				std::copy_n(payload.begin() + offset + 1, PAD_STATE_SIZE, record.state.begin());
			}

			*bytes_consumed = records_offset + count * (1 + PAD_STATE_SIZE);
			return true;
		}

		std::optional<ParsedStateRequest> ParseStateRequest(const std::span<const u8> payload)
		{
			if (payload.empty() || payload[0] != PROTOCOL_VERSION)
				return std::nullopt;

			ParsedStateRequest request;
			if (!ParseRecords(payload, 1, 2, false, &request.states, &request.bytes_consumed))
				return std::nullopt;
			return request;
		}

		std::optional<ParsedStepRequest> ParseStepRequest(const std::span<const u8> payload)
		{
			if (payload.size() < 6 || payload[0] != PROTOCOL_VERSION)
				return std::nullopt;

			ParsedStepRequest request;
			std::memcpy(&request.frame_count, payload.data() + 1, sizeof(request.frame_count));
			if (request.frame_count == 0 ||
				!ParseRecords(payload, 5, 6, false, &request.states, &request.bytes_consumed))
			{
				return std::nullopt;
			}
			return request;
		}

		std::optional<ParsedSlotRequest> ParseSlotRequest(const std::span<const u8> payload, const bool allow_empty)
		{
			if (payload.size() < 2 || payload[0] != PROTOCOL_VERSION)
				return std::nullopt;

			const size_t count = payload[1];
			if ((!allow_empty && count == 0) || count > MAX_UNIFIED_SLOTS || payload.size() < 2 + count)
				return std::nullopt;

			ParsedSlotRequest request;
			request.bytes_consumed = 2 + count;
			request.slots.reserve(count);
			std::array<bool, MAX_UNIFIED_SLOTS> seen = {};
			for (size_t i = 0; i < count; i++)
			{
				const u8 slot = payload[2 + i];
				if (slot >= MAX_UNIFIED_SLOTS || seen[slot])
					return std::nullopt;
				seen[slot] = true;
				request.slots.push_back(slot);
			}
			return request;
		}

		static bool IsUsablePadSlot(const u8 slot)
		{
			PadBase* const pad = (slot < Pad::NUM_CONTROLLER_PORTS) ? Pad::GetPad(slot) : nullptr;
			return pad && pad->GetType() == Pad::ControllerType::DualShock2;
		}

		static void ApplyPadState(const u8 slot, const PadStateBytes& state)
		{
			const auto [port, pad_slot] = sioConvertPadToPortAndSlot(slot);
			PadData(static_cast<int>(port), static_cast<int>(pad_slot), state).OverrideActualController();
		}

		static void NeutralizeSlots(const std::span<const u8> slots)
		{
			for (const u8 slot : slots)
			{
				if (IsUsablePadSlot(slot))
					ApplyPadState(slot, GetNeutralPadState());
			}
		}

		static std::vector<u8> ClearOverridesAndAbortStep(u64 owner)
		{
			std::vector<u8> released;
			{
				std::unique_lock lock(s_mutex);
				released = s_overrides.Release({}, owner);
				s_has_overrides.store(s_overrides.HasAny(), std::memory_order_release);
				if (IsStepInProgress(s_step.status) && (!owner || s_step.owner == owner))
				{
					s_step.status = StepStatus::Aborted;
					s_step.running_frames.reset();
					s_step.previous_states.clear();
					s_step_condition.notify_all();
				}
			}
			return released;
		}

		static void ClearOverridesAndNeutralizeOnCPUThread(u64 owner = 0)
		{
			const std::vector<u8> released = ClearOverridesAndAbortStep(owner);
			NeutralizeSlots(released);
		}

		static bool ValidateStateOperation(const std::span<const PadStateRecord> states, const bool require_paused)
		{
			if (!VMManager::HasValidVM() || (require_paused && VMManager::GetState() != VMState::Paused) ||
				!IsAgentControlAllowedForCurrentInputRecording())
			{
				return false;
			}

			return std::ranges::all_of(states, [](const PadStateRecord& record) { return IsUsablePadSlot(record.slot); });
		}

		static bool InstallStatesOnCPUThread(const std::span<const PadStateRecord> states, u64 owner)
		{
			if (!ValidateStateOperation(states, false))
				return false;

			{
				std::lock_guard lock(s_mutex);
				if (!s_overrides.SetStates(states, owner))
					return false;
				s_has_overrides.store(true, std::memory_order_release);
			}

			for (const PadStateRecord& record : states)
				ApplyPadState(record.slot, record.state);
			return true;
		}

		static bool SetStatesFromServer(const std::span<const PadStateRecord> states, u64 owner)
		{
			bool success = false;
			Host::RunOnCPUThread([&success, states, owner]() { success = InstallStatesOnCPUThread(states, owner); }, true);
			return success;
		}

		struct StepTicket
		{
			u64 sequence;
		};

		static bool StartStepFromServer(const ParsedStepRequest& request, StepTicket* ticket, u64 owner)
		{
			bool success = false;
			Host::RunOnCPUThread(
				[&request, ticket, &success, owner]() {
					if (!ValidateStateOperation(request.states, false))
						return;

					const VMState vm_state = VMManager::GetState();
					if (vm_state != VMState::Running && vm_state != VMState::Paused)
						return;
					const StepExecutionMode mode = (vm_state == VMState::Running) ?
				                                       StepExecutionMode::Running :
				                                       StepExecutionMode::PausedFrameAdvance;

					{
						std::unique_lock lock(s_mutex);
						if (IsStepInProgress(s_step.status))
							return;
						auto previous = s_overrides.Capture(request.states);
						if (!s_overrides.SetStates(request.states, owner))
							return;
						s_step.previous_states = std::move(previous);
						s_has_overrides.store(true, std::memory_order_release);
						s_step.sequence++;
						s_step.owner = owner;
						s_step.status = StepStatus::Pending;
						s_step.mode = mode;
						s_step.start_frame = g_FrameCount;
						s_step.end_frame = g_FrameCount;
						s_step.captured_frames = 0;
						s_step.running_frames = (mode == StepExecutionMode::Running) ?
					                                std::make_optional<RunningStepFrameSequence>(request.frame_count) :
					                                std::nullopt;
						ticket->sequence = s_step.sequence;
					}

					if (StepExecutionRequiresFrameAdvance(mode))
					{
						for (const PadStateRecord& record : request.states)
							ApplyPadState(record.slot, record.state);

						VMManager::FrameAdvance(request.frame_count);
						if (VMManager::GetState() != VMState::Running)
							return;
					}
					success = true;
				},
				true);
			return success;
		}

		static bool WaitForStepFromServer(const StepTicket& ticket, u32* start_frame, u32* end_frame)
		{
			// Waiting must remain off the CPU thread so running input frames or paused frame advance can complete.
			std::unique_lock lock(s_mutex);
			s_step_condition.wait(lock, [&ticket]() {
				return s_step.sequence != ticket.sequence || !IsStepInProgress(s_step.status);
			});

			const bool success =
				(s_step.sequence == ticket.sequence && s_step.status == StepStatus::Complete);
			if (success)
			{
				*start_frame = s_step.start_frame;
				*end_frame = s_step.end_frame;
			}
			if (s_step.sequence == ticket.sequence)
			{
				s_step.status = StepStatus::Idle;
				s_step.running_frames.reset();
			}
			return success;
		}

		static bool ReadStatesFromServer(const std::span<const u8> slots, std::vector<PadStateReadback>* readback)
		{
			bool success = false;
			Host::RunOnCPUThread(
				[slots, readback, &success]() {
					if (!VMManager::HasValidVM() || !IsAgentControlAllowedForCurrentInputRecording() ||
						!std::ranges::all_of(slots, [](const u8 slot) { return IsUsablePadSlot(slot); }))
						return;

					ApplyOverridesAfterInputPoll();
					readback->clear();
					readback->reserve(slots.size());
					for (const u8 slot : slots)
					{
						const auto [port, pad_slot] = sioConvertPadToPortAndSlot(slot);
						bool controlled;
						{
							std::unique_lock lock(s_mutex);
							controlled = s_overrides.IsControlled(slot);
						}
						readback->push_back({slot, controlled,
							PadData(static_cast<int>(port), static_cast<int>(pad_slot)).ToArray()});
					}
					success = true;
				},
				true);
			return success;
		}

		static bool ReleaseFromServer(const std::span<const u8> slots, u64 owner)
		{
			bool success = false;
			Host::RunOnCPUThread(
				[slots, &success, owner]() {
					if (!IsAgentControlAllowedForCurrentInputRecording())
						return;

					std::vector<u8> released;
					{
						std::unique_lock lock(s_mutex);
						released = s_overrides.Release(slots, owner);
						s_has_overrides.store(s_overrides.HasAny(), std::memory_order_release);
					}
					NeutralizeSlots(released);
					success = true;
				},
				true);
			return success;
		}

		static void HandleCommandError(u64 owner)
		{
			Host::RunOnCPUThread([owner]() { ClearOverridesAndNeutralizeOnCPUThread(owner); }, true);
		}

		void ApplyOverridesAfterInputPoll()
		{
			if (!s_has_overrides.load(std::memory_order_acquire))
				return;

			if (!IsAgentControlAllowedForCurrentInputRecording())
			{
				ClearOverridesAndNeutralizeOnCPUThread();
				return;
			}

			std::vector<PadStateRecord> states;
			std::vector<u8> released;
			u64 completing_sequence = 0;
			bool complete_running_step = false;
			bool invalid_running_step = false;
			{
				std::unique_lock lock(s_mutex);
				if (s_step.status == StepStatus::AwaitingRestoreBoundary &&
					s_step.mode == StepExecutionMode::Running)
				{
					// The prior interval has executed; restore before the recorder samples this new boundary.
					if (!s_step.running_frames.has_value() || !s_step.running_frames->FinishRestoreBoundary())
					{
						invalid_running_step = true;
					}
					else
					{
						completing_sequence = s_step.sequence;
						released = s_overrides.Restore(s_step.previous_states);
						s_step.previous_states.clear();
						s_step.running_frames.reset();
						s_has_overrides.store(s_overrides.HasAny(), std::memory_order_release);
						s_step.status = StepStatus::Completing;
						complete_running_step = true;
					}
				}

				if (s_step.status == StepStatus::Pending && s_step.mode == StepExecutionMode::Running)
				{
					if (!s_step.running_frames.has_value() || !s_step.running_frames->BeginInputFrame())
					{
						invalid_running_step = true;
					}
					else
					{
						if (s_step.captured_frames == 0)
							s_step.start_frame = g_FrameCount;
						s_step.status = StepStatus::AwaitingInputFrame;
					}
				}

				for (u8 slot = 0; slot < MAX_UNIFIED_SLOTS; slot++)
				{
					if (std::optional<PadStateBytes> state = s_overrides.GetState(slot); state.has_value())
						states.push_back({slot, std::move(state.value())});
				}
			}
			if (invalid_running_step)
			{
				ClearOverridesAndNeutralizeOnCPUThread();
				return;
			}

			if (!std::ranges::all_of(states, [](const PadStateRecord& record) { return IsUsablePadSlot(record.slot); }))
			{
				ClearOverridesAndNeutralizeOnCPUThread();
				return;
			}
			for (const PadStateRecord& record : states)
				ApplyPadState(record.slot, record.state);
			NeutralizeSlots(released);

			if (complete_running_step)
			{
				std::unique_lock lock(s_mutex);
				if (s_step.sequence == completing_sequence && s_step.status == StepStatus::Completing)
				{
					s_step.status = StepStatus::Complete;
					s_step_condition.notify_all();
				}
			}
		}

		void OnClientDisconnected(u64 owner)
		{
			// Release and neutralize together. A delayed cleanup must never overwrite
			// an override acquired by a subsequent connection.
			if (s_has_overrides.load(std::memory_order_acquire))
				Host::RunOnCPUThread([owner]() { ClearOverridesAndNeutralizeOnCPUThread(owner); });
		}

		void OnVMReset()
		{
			ClearOverridesAndNeutralizeOnCPUThread();
		}

		void OnVMShutdown()
		{
			ClearOverridesAndNeutralizeOnCPUThread();
		}

		void OnVMPaused(const u32 frame_count, const bool frame_advance_completed)
		{
			std::vector<u8> released;
			{
				std::unique_lock lock(s_mutex);
				if (!IsStepInProgress(s_step.status))
					return;

				if (s_step.mode == StepExecutionMode::PausedFrameAdvance &&
					s_step.status == StepStatus::Pending && frame_advance_completed)
				{
					s_step.end_frame = frame_count;
					s_step.status = StepStatus::AwaitingInputFrame;
				}
				else
				{
					s_step.status = StepStatus::Aborted;
					s_step.running_frames.reset();
					s_step.previous_states.clear();
					released = s_overrides.Release({}, s_step.owner);
					s_has_overrides.store(s_overrides.HasAny(), std::memory_order_release);
					s_step_condition.notify_all();
				}
			}
			NeutralizeSlots(released);
		}

		void OnInputFrameProcessed()
		{
			if (!IsAgentControlAllowedForCurrentInputRecording())
			{
				ClearOverridesAndNeutralizeOnCPUThread();
				return;
			}

			std::vector<PadStateSnapshot> previous_states;
			std::vector<u8> released;
			u64 sequence;
			bool running_step = false;
			bool invalid_running_step = false;
			{
				std::unique_lock lock(s_mutex);
				if (s_step.status != StepStatus::AwaitingInputFrame)
					return;

				if (s_step.mode == StepExecutionMode::Running)
				{
					running_step = true;
					if (!s_step.running_frames.has_value() || !s_step.running_frames->FinishInputFrame())
					{
						invalid_running_step = true;
					}
					else
					{
						s_step.captured_frames++;
						s_step.end_frame = GetRunningStepExclusiveEndFrame(g_FrameCount);
						// Recording has sampled this state, but gameplay consumes it until the next input boundary.
						s_step.status = s_step.running_frames->IsAwaitingRestore() ?
						                    StepStatus::AwaitingRestoreBoundary :
						                    StepStatus::Pending;
					}
				}

				if (!running_step && !invalid_running_step)
					s_step.running_frames.reset();
			}
			if (invalid_running_step)
			{
				ClearOverridesAndNeutralizeOnCPUThread();
				return;
			}
			if (running_step)
				return;

			{
				std::unique_lock lock(s_mutex);
				if (s_step.status != StepStatus::AwaitingInputFrame)
					return;

				sequence = s_step.sequence;
				previous_states = std::move(s_step.previous_states);
				released = s_overrides.Restore(previous_states);
				s_has_overrides.store(s_overrides.HasAny(), std::memory_order_release);
				s_step.status = StepStatus::Completing;
			}

			for (const PadStateSnapshot& snapshot : previous_states)
			{
				if (snapshot.state.has_value())
					ApplyPadState(snapshot.slot, snapshot.state.value());
			}
			NeutralizeSlots(released);

			{
				std::unique_lock lock(s_mutex);
				if (s_step.sequence == sequence && s_step.status == StepStatus::Completing)
				{
					s_step.status = StepStatus::Complete;
					s_step_condition.notify_all();
				}
			}
		}
	} // namespace AgentControl

	namespace ReplayAnalysis
	{
		static std::mutex s_mutex;
		static std::condition_variable s_step_condition;

		enum class StepStatus
		{
			Idle,
			Pending,
			Complete,
			Aborted,
		};

		struct StepState
		{
			u64 sequence = 0;
			u64 owner = 0;
			StepStatus status = StepStatus::Idle;
			u32 requested_vblanks = 0;
			ReplayStepResult result = {};
		};

		static StepState s_step;

		bool IsReadOnlyReplay(const bool active, const bool recording, const bool replaying)
		{
			return active && !recording && replaying;
		}

		static bool IsCurrentInputRecordingReadOnlyReplay()
		{
			const InputRecordingControls& controls = g_InputRecording.getControls();
			return IsReadOnlyReplay(g_InputRecording.isActive(), controls.isRecording(), controls.isReplaying());
		}

		bool ReplayStepFits(const u32 replay_frame, const u32 total_frames, const u32 vblank_count)
		{
			return vblank_count > 0 && replay_frame <= total_frames && vblank_count <= (total_frames - replay_frame);
		}

		bool ReplayStepIntervalsMatch(const ReplayStepResult& result, const u32 vblank_count)
		{
			const u32 replay_frames = result.end_replay_frame - result.start_replay_frame;
			const u32 physical_vblanks = result.end_vblank - result.start_vblank;
			const bool initial_frame = result.start_replay_frame == 0 && result.start_vblank == 0 &&
			                           physical_vblanks + 1 == vblank_count;
			return replay_frames == vblank_count && (physical_vblanks == vblank_count || initial_frame);
		}

		bool IsScreenshotPathValid(const std::string_view path)
		{
			return !path.empty() && path.size() <= MAX_SCREENSHOT_PATH_SIZE && path.find('\0') == std::string_view::npos &&
			       Path::IsAbsolute(path);
		}

		std::optional<ParsedStepRequest> ParseStepRequest(const std::span<const u8> payload)
		{
			if (payload.size() < 5 || payload[0] != PROTOCOL_VERSION)
				return std::nullopt;

			ParsedStepRequest request;
			std::memcpy(&request.vblank_count, payload.data() + 1, sizeof(request.vblank_count));
			if (request.vblank_count == 0)
				return std::nullopt;
			request.bytes_consumed = 5;
			return request;
		}

		std::optional<ParsedFileCaptureRequest> ParseFileCaptureRequest(const std::span<const u8> payload, const std::string_view extension)
		{
			if (payload.size() < 5 || payload[0] != PROTOCOL_VERSION)
				return std::nullopt;

			u32 path_size;
			std::memcpy(&path_size, payload.data() + 1, sizeof(path_size));
			if (path_size == 0 || path_size > MAX_SCREENSHOT_PATH_SIZE || payload.size() < 5 + path_size)
				return std::nullopt;

			ParsedFileCaptureRequest request;
			request.path.assign(reinterpret_cast<const char*>(payload.data() + 5), path_size);
			request.bytes_consumed = 5 + path_size;
			if (!IsScreenshotPathValid(request.path) || (!extension.empty() && !StringUtil::EndsWithNoCase(request.path, extension)))
				return std::nullopt;
			return request;
		}

		std::optional<ParsedGSDumpRequest> ParseGSDumpRequest(const std::span<const u8> payload)
		{
			if (payload.size() < 9 || payload[0] != PROTOCOL_VERSION)
				return std::nullopt;

			ParsedGSDumpRequest request;
			u32 path_size;
			std::memcpy(&request.frame_count, payload.data() + 1, sizeof(request.frame_count));
			std::memcpy(&path_size, payload.data() + 5, sizeof(path_size));
			if (request.frame_count == 0 || path_size == 0 || path_size > MAX_SCREENSHOT_PATH_SIZE || payload.size() < 9 + path_size)
				return std::nullopt;

			request.path.assign(reinterpret_cast<const char*>(payload.data() + 9), path_size);
			request.bytes_consumed = 9 + path_size;
			if (!IsScreenshotPathValid(request.path) || !StringUtil::EndsWithNoCase(request.path, ".png"))
				return std::nullopt;
			return request;
		}

		bool QueryStatusFromServer(ReplayStatus* status)
		{
			bool success = false;
			Host::RunOnCPUThread(
				[status, &success]() {
					if (!VMManager::HasValidVM() || !IsCurrentInputRecordingReadOnlyReplay())
						return;

					status->replay_frame = g_InputRecording.getFrameCounter();
					status->total_frames = g_InputRecording.getData().getTotalFrames();
					status->vblank = g_FrameCount;
					success = true;
				},
				true);
			return success;
		}

		static void AbortStep(u64 owner = 0)
		{
			std::unique_lock lock(s_mutex);
			if (s_step.status == StepStatus::Pending && (!owner || s_step.owner == owner))
			{
				s_step.status = StepStatus::Aborted;
				s_step_condition.notify_all();
			}
		}

		bool StartStepFromServer(const ParsedStepRequest& request, StepTicket* ticket, u64 owner)
		{
			bool success = false;
			Host::RunOnCPUThread(
				[&request, ticket, &success, owner]() {
					if (!VMManager::HasValidVM() || VMManager::GetState() != VMState::Paused ||
						!IsCurrentInputRecordingReadOnlyReplay())
					{
						return;
					}

					const u32 replay_frame = g_InputRecording.getFrameCounter();
					const u32 total_frames = g_InputRecording.getData().getTotalFrames();
					if (!ReplayStepFits(replay_frame, total_frames, request.vblank_count))
						return;

					{
						std::unique_lock lock(s_mutex);
						if (s_step.status == StepStatus::Pending)
							return;

						s_step.sequence++;
						s_step.owner = owner;
						s_step.status = StepStatus::Pending;
						s_step.requested_vblanks = request.vblank_count;
						s_step.result = {replay_frame, replay_frame, g_FrameCount, g_FrameCount};
						ticket->sequence = s_step.sequence;
					}

					VMManager::FrameAdvance(request.vblank_count);
					if (VMManager::GetState() != VMState::Running)
					{
						AbortStep();
						return;
					}
					success = true;
				},
				true);
			return success;
		}

		bool WaitForStepFromServer(const StepTicket& ticket, ReplayStepResult* result)
		{
			std::unique_lock lock(s_mutex);
			s_step_condition.wait(lock, [&ticket]() {
				return s_step.sequence != ticket.sequence || s_step.status != StepStatus::Pending;
			});

			const bool success = (s_step.sequence == ticket.sequence && s_step.status == StepStatus::Complete);
			if (success)
				*result = s_step.result;
			if (s_step.sequence == ticket.sequence)
				s_step.status = StepStatus::Idle;
			return success;
		}

		bool SaveScreenshotFromServer(std::string path)
		{
			if (!IsScreenshotPathValid(path))
				return false;

			bool success = false;
			Host::RunOnCPUThread(
				[path = std::move(path), &success]() {
					if (!VMManager::HasValidVM() || VMManager::GetState() != VMState::Paused ||
						!IsCurrentInputRecordingReadOnlyReplay())
					{
						return;
					}

					Error error;
					success = SaveState_SaveScreenshotToFile(path.c_str(), &error);
				},
				true);
			return success;
		}

		bool QueueGSDumpFromServer(std::string path, const u32 frame_count)
		{
			if (!IsScreenshotPathValid(path) || !StringUtil::EndsWithNoCase(path, ".png") || frame_count == 0)
				return false;

			bool success = false;
			Host::RunOnCPUThread(
				[path = std::move(path), frame_count, &success]() mutable {
					if (!VMManager::HasValidVM() || VMManager::GetState() != VMState::Paused ||
						!IsCurrentInputRecordingReadOnlyReplay())
					{
						return;
					}

					MTGS::RunOnGSThread([path = std::move(path), frame_count]() { GSQueueSnapshot(path, frame_count); });
					MTGS::WaitGS(false, false, false);
					success = true;
				},
				true);
			return success;
		}

		bool RequestShutdownFromServer()
		{
			bool allowed = false;
			Host::RunOnCPUThread(
				[&allowed]() {
					allowed = VMManager::HasValidVM() && VMManager::GetState() == VMState::Paused &&
				              (IsCurrentInputRecordingReadOnlyReplay() || Host::IsAgentReplayMode());
				},
				true);
			if (!allowed)
				return false;

			Host::RequestVMShutdown(false, false, false);
			return true;
		}

		void OnVMPaused(const u32 vblank, const bool frame_advance_completed)
		{
			std::unique_lock lock(s_mutex);
			if (s_step.status != StepStatus::Pending)
				return;

			if (!frame_advance_completed)
			{
				s_step.status = StepStatus::Aborted;
				s_step_condition.notify_all();
				return;
			}

			s_step.result.end_vblank = vblank;
		}

		void OnInputFrameProcessed()
		{
			std::unique_lock lock(s_mutex);
			if (s_step.status != StepStatus::Pending || VMManager::GetState() != VMState::Paused)
				return;

			s_step.result.end_replay_frame = g_InputRecording.getFrameCounter();
			s_step.status =
				(IsCurrentInputRecordingReadOnlyReplay() && ReplayStepIntervalsMatch(s_step.result, s_step.requested_vblanks)) ?
					StepStatus::Complete :
					StepStatus::Aborted;
			s_step_condition.notify_all();
		}

		void OnClientDisconnected(u64 owner)
		{
			AbortStep(owner);
		}

		void OnVMReset()
		{
			AbortStep();
		}

		void OnVMShutdown()
		{
			AbortStep();
		}
	} // namespace ReplayAnalysis

	static std::thread s_thread;
	static int s_slot;

#ifdef _WIN32
	// windows claim to have support for AF_UNIX sockets but that is a blatant lie,
	// their SDK won't even run their own examples, so we go on TCP sockets.
	using Socket = SOCKET;
	static constexpr Socket NO_SOCKET = INVALID_SOCKET;
#else
	// absolute path of the socket. Stored in XDG_RUNTIME_DIR, if unset /tmp
	static std::string s_socket_name;
	using Socket = int;
	static constexpr Socket NO_SOCKET = -1;
#endif
	static Socket s_sock = NO_SOCKET;
	static thread_local Socket s_client_socket = NO_SOCKET;

	// PCSX2-NA228 serves several clients at once, each on its own thread, so the NA2.28 app can follow a match while a
	// test script plays it; the commands themselves run one at a time.
	struct Client
	{
		u64 id;
		Socket socket = NO_SOCKET;
		std::thread thread;
		std::atomic<bool> done{false};
	};
	static std::mutex s_clients_mutex;
	static std::vector<std::unique_ptr<Client>> s_clients;
	static std::mutex s_command_mutex;

	// The longest path MsgScreenshotToFile takes, the size of each entry MsgNetplayInput takes, and the longest guest
	// name MsgWaitingRoom takes.
	static constexpr u32 MAX_SCREENSHOT_PATH = 32768;
	static constexpr u32 NETPLAY_INPUT_ENTRY_SIZE = 4 + 1 + 18;
	static constexpr u32 MAX_GUEST_NAME = 256;

	// Whether the socket processing thread should stop executing/is stopped.
	static std::atomic_bool s_end{true};

	/**
	 * Maximum memory used by an IPC message request.
	 * Equivalent to 50,000 Write64 requests.
	 */
#define MAX_IPC_SIZE 650000

	/**
	 * Maximum memory used by an IPC message reply.
	 * Equivalent to 50,000 Read64 replies.
	 */
#define MAX_IPC_RETURN_SIZE 450000


	/**
	 * IPC Command messages opcodes.
	 * A list of possible operations possible by the IPC.
	 * Each one of them is what we call an "opcode" and is the first
	 * byte sent by the IPC to differentiate between commands.
	 */
	enum IPCCommand : unsigned char
	{
		MsgRead8 = 0, /**< Read 8 bit value to memory. */
		MsgRead16 = 1, /**< Read 16 bit value to memory. */
		MsgRead32 = 2, /**< Read 32 bit value to memory. */
		MsgRead64 = 3, /**< Read 64 bit value to memory. */
		MsgWrite8 = 4, /**< Write 8 bit value to memory. */
		MsgWrite16 = 5, /**< Write 16 bit value to memory. */
		MsgWrite32 = 6, /**< Write 32 bit value to memory. */
		MsgWrite64 = 7, /**< Write 64 bit value to memory. */
		MsgVersion = 8, /**< Returns PCSX2 version. */
		MsgSaveState = 9, /**< Saves a savestate. */
		MsgLoadState = 0xA, /**< Loads a savestate. */
		MsgTitle = 0xB, /**< Returns the game title. */
		MsgID = 0xC, /**< Returns the game ID. */
		MsgUUID = 0xD, /**< Returns the game UUID. */
		MsgGameVersion = 0xE, /**< Returns the game verion. */
		MsgStatus = 0xF, /**< Returns the emulator status. */
		MsgReloadPatches = 0x10, /**< Reloads patches from disk. */
		MsgScreenshot = 0x11, /**< Queues a native screenshot. */
		MsgPause = 0x12, /**< Pauses the virtual machine. */
		MsgResume = 0x13, /**< Resumes the virtual machine. */
		MsgClearExecutionCaches = 0x14, /**< Clears CPU execution caches. */
		MsgPadPulse = 0x15, /**< Pulses one DualShock 2 binding. */
		MsgAgentSetStates = static_cast<u8>(AgentControl::Opcode::SetStates), /**< Installs persistent full-pad overrides. */
		MsgAgentStep = static_cast<u8>(AgentControl::Opcode::Step), /**< Atomically installs pad states and advances frames. */
		MsgAgentGetStates = static_cast<u8>(AgentControl::Opcode::GetStates), /**< Reads effective full-pad states. */
		MsgAgentRelease = static_cast<u8>(AgentControl::Opcode::Release), /**< Releases and neutralizes pad overrides. */
		MsgReplayStatus = static_cast<u8>(ReplayAnalysis::Opcode::Status), /**< Reads the active replay and VBlank positions. */
		MsgReplayStep = static_cast<u8>(ReplayAnalysis::Opcode::Step), /**< Advances a paused read-only replay by exact VBlanks. */
		MsgReplayScreenshot = static_cast<u8>(ReplayAnalysis::Opcode::Screenshot), /**< Saves a paused replay screenshot to an exact path. */
		MsgReplayShutdown = static_cast<u8>(ReplayAnalysis::Opcode::Shutdown), /**< Gracefully shuts down a paused read-only replay. */
		MsgReplayGSDump = static_cast<u8>(ReplayAnalysis::Opcode::GSDump), /**< Queues a GS dump from a paused read-only replay. */
		MsgScreenshotToFile = 0x1F, /**< Saves the next presented frame as PNG to an exact path. */
		MsgStartVideoCapture = 0x20, /**< Starts recording video and audio to an exact MKV path. */
		MsgStopVideoCapture = 0x21, /**< Stops video capture and finalizes the file. */
		MsgNetplayStatus = 0x80, /**< PCSX2-NA228's own: returns the netplay session's status, for the NA2.28 app. */
		MsgNetplayInput = 0x81, /**< PCSX2-NA228's own: schedules an agent's input for this PC's netplay player. */
		MsgWaitingRoom = 0x82, /**< PCSX2-NA228's own: the NA2.28 app's news of the room an offline player hosts. */
		MsgOSDScreenshotToFile = 0x83, /**< PCSX2-NA228's own: as MsgScreenshotToFile, on-screen display included. */
		MsgClose = 0x84, /**< PCSX2-NA228's own: closes PCSX2, as its Close does, for an agent done with it. */
		MsgWindowScreenshotToFile = 0x85, /**< PCSX2-NA228's own: writes a PCSX2 window, by name, as PNG. */
		MsgPressHotkey = 0x86, /**< PCSX2-NA228's own: presses and releases a hotkey by name, as a key bound to it. */
		MsgClickStatusBar = 0x87, /**< PCSX2-NA228's own: clicks a status bar field by name, as a player would. */
		MsgNetplayLag = 0x88, /**< Changes the simulated one-way delay of incoming netplay packets. */
		MsgUnimplemented = 0xFF /**< Unimplemented IPC message. */
	};

	/**
	 * Emulator status enum.
	 * A list of possible emulator statuses.
	 */
	enum EmuStatus : uint32_t
	{
		Running = 0, /**< Game is running */
		Paused = 1, /**< Game is paused */
		Shutdown = 2 /**< Game is shutdown */
	};

	/**
	 * IPC message buffer.
	 * A list of all needed fields to store an IPC message.
	 */
	struct IPCBuffer
	{
		int size; /**< Size of the buffer. */
		std::vector<u8> buffer; /**< Buffer. */
	};

	/**
	 * IPC result codes.
	 * A list of possible result codes the IPC can send back.
	 * Each one of them is what we call an "opcode" or "tag" and is the
	 * first byte sent by the IPC to differentiate between results.
	 */
	enum IPCResult : unsigned char
	{
		IPC_OK = 0, /**< IPC command successfully completed. */
		IPC_FAIL = 0xFF /**< IPC command failed to complete. */
	};

	// Thread used to accept clients, and each client's thread.
	void MainLoop();
	void ClientLoop(Client* client);

	/**
	 * Internal function, Parses an IPC command.
	 * buf: buffer containing the IPC command.
	 * buf_size: size of the buffer announced.
	 * ret_buffer: buffer that will be used to send the reply.
	 * return value: IPCBuffer containing a buffer with the result
	 *               of the command and its size.
	 */
	static IPCBuffer ParseCommand(std::span<u8> buf, std::vector<u8>& ret_buffer, u32 buf_size, u64 owner);

	/**
	 * Formats an IPC buffer
	 * ret_buffer: return buffer to use.
	 * size: size of the IPC buffer.
	 * return value: buffer containing the status code allocated of size
	 */
	static std::vector<u8>& MakeOkIPC(std::vector<u8>& ret_buffer, uint32_t size);
	static std::vector<u8>& MakeFailIPC(std::vector<u8>& ret_buffer, uint32_t size);

	/**
	 * Waits for the next client and returns its socket, or NO_SOCKET.
	 */
	Socket AcceptClient();

	/**
	 * Converts a primitive value to bytes in little endian
	 * res_vector: the vector to modify
	 * res: the value to convert
	 * i: where to insert it into the vector
	 * NB: implicitely inlined
	 */
	template <typename T>
	static void ToResultVector(std::vector<u8>& res_vector, T res, int i)
	{
		memcpy(&res_vector[i], (char*)&res, sizeof(T));
	}

	/**
	 * Converts bytes in little endian to a primitive value
	 * span: the span to convert
	 * i: where to load it from the span
	 * return value: the converted value
	 * NB: implicitely inlined
	 */
	template <typename T>
	static T FromSpan(std::span<u8> span, int i)
	{
		return *(T*)(&span[i]);
	}

	/**
	 * Ensures an IPC message isn't too big.
	 * return value: false if checks failed, true otherwise.
	 */
	static inline bool SafetyChecks(u32 command_len, int command_size, u32 reply_len, int reply_size = 0, u32 buf_size = MAX_IPC_SIZE - 1)
	{
		return !((command_len + command_size) > buf_size ||
				 (reply_len + reply_size) >= MAX_IPC_RETURN_SIZE);
	}
} // namespace PINEServer

bool PINEServer::Initialize(int slot)
{
	if (slot <= 0 || slot > 65535)
	{
		Console.Error("PINE: Invalid TCP port %d.", slot);
		return false;
	}

	s_end.store(false, std::memory_order_release);
	s_slot = slot;

#ifdef _WIN32
	if (!InitializeWinsock())
	{
		Console.WriteLn(Color_Red, "PINE: Cannot initialize winsock! Shutting down...");
		Deinitialize();
		return false;
	}

#endif

	s_sock = socket(AF_INET, SOCK_STREAM, 0);
#ifdef _WIN32
	if (s_sock == INVALID_SOCKET)
#else
	if (s_sock < 0)
#endif
	{
		Console.WriteLn(Color_Red, "PINE: Cannot open socket! Shutting down...");
		Deinitialize();
		return false;
	}

	sockaddr_in server = {};
	server.sin_family = AF_INET;
	server.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // localhost only
	server.sin_port = htons(static_cast<u16>(slot));

#ifndef _WIN32
	// Allow restarting the server while its old client connections are in TIME_WAIT.
	const int reuse_address = 1;
	setsockopt(s_sock, SOL_SOCKET, SO_REUSEADDR, &reuse_address, sizeof(reuse_address));
#endif
	if (bind(s_sock, reinterpret_cast<const sockaddr*>(&server), sizeof(server)) != 0)
	{
		Console.WriteLn(Color_Red, "PINE: Error while binding to socket! Shutting down...");
		Deinitialize();
		return false;
	}

	// maximum queue of 4096 commands before refusing, approximated to the
	// nearest legal value. We do not use SOMAXCONN as windows have this idea
	// that a "reasonable" value is 5, which is not.
	if (listen(s_sock, 4096))
	{
		Console.WriteLn(Color_Red, "PINE: Cannot listen for connections! Shutting down...");
		Deinitialize();
		return false;
	}

	// we start the thread
	s_thread = std::thread(&PINEServer::MainLoop);

	return true;
}

bool PINEServer::IsInitialized()
{
	return !s_end.load(std::memory_order_acquire);
}

int PINEServer::GetSlot()
{
	return s_slot;
}

std::vector<u8>& PINEServer::MakeOkIPC(std::vector<u8>& ret_buffer, uint32_t size = 5)
{
	ToResultVector<uint32_t>(ret_buffer, size, 0);
	ret_buffer[4] = IPC_OK;
	return ret_buffer;
}

std::vector<u8>& PINEServer::MakeFailIPC(std::vector<u8>& ret_buffer, uint32_t size = 5)
{
	ToResultVector<uint32_t>(ret_buffer, size, 0);
	ret_buffer[4] = IPC_FAIL;
	return ret_buffer;
}

PINEServer::Socket PINEServer::AcceptClient()
{
	Socket socket = accept(s_sock, 0, 0);
#ifdef _WIN32
	if (socket == INVALID_SOCKET)
#else
	if (socket < 0)
#endif
	{
		// everything else is non recoverable in our scope
		// we also mark as recoverable socket errors where it would block a
		// non blocking socket, even though our socket is blocking, in case
		// we ever have to implement a non blocking socket.
#ifdef _WIN32
		const int errno_w = WSAGetLastError();
		if (!(errno_w == WSAECONNRESET || errno_w == WSAEINTR || errno_w == WSAEINPROGRESS || errno_w == WSAEMFILE || errno_w == WSAEWOULDBLOCK) && s_sock != INVALID_SOCKET)
			Console.Error("PINE: accept() returned error %d", errno_w);
#else
		if (!(errno == ECONNABORTED || errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) && s_sock >= 0)
			Console.Error("PINE: accept() returned error %d", errno);
#endif

		return NO_SOCKET;
	}

#ifdef SO_NOSIGPIPE
	int nosigpipe = 1;
	setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &nosigpipe, sizeof(nosigpipe));
#endif

	// Gross C-style cast, but SOCKET is a handle on Windows.
	Console.WriteLn("PINE: New client with FD %d connected.", (int)socket);
	return socket;
}

void PINEServer::MainLoop()
{
	Threading::SetNameOfCurrentThread("PINE Server");

	while (!s_end.load(std::memory_order_acquire))
	{
		const Socket socket = AcceptClient();
		if (socket == NO_SOCKET)
			continue;

		std::lock_guard lock(s_clients_mutex);
		// Clients that disconnected leave.
		for (auto it = s_clients.begin(); it != s_clients.end();)
		{
			if ((*it)->done.load(std::memory_order_acquire))
			{
				(*it)->thread.join();
				safe_close_portable((*it)->socket);
				it = s_clients.erase(it);
			}
			else
			{
				++it;
			}
		}
		Client* client = s_clients.emplace_back(std::make_unique<Client>()).get();
		static u64 next_client_id = 0;
		client->id = ++next_client_id;
		client->socket = socket;
		client->thread = std::thread(&PINEServer::ClientLoop, client);
	}
}

bool PINEServer::ClientConnected()
{
	if (s_end.load(std::memory_order_acquire))
		return false;
	// Only the client thread reads this socket. Peek without consuming a
	// pipelined request while waiting for an emulation-thread stop.
#ifdef _WIN32
	WSAPOLLFD fd{s_client_socket, POLLRDNORM, 0};
	const int ready = WSAPoll(&fd, 1, 0);
#else
	pollfd fd{s_client_socket, POLLIN, 0};
	const int ready = poll(&fd, 1, 0);
#endif
	char byte;
	return ready == 0 || (ready > 0 && !(fd.revents & (POLLERR | POLLHUP | POLLNVAL)) &&
		recv(s_client_socket, &byte, 1, MSG_PEEK) > 0);
}

void PINEServer::ClientLoop(Client* client)
{
	Threading::SetNameOfCurrentThread("PINE Client");
	// Each client's own buffers, allocated once, as malloc is expensive when we optimize for µs.
	std::vector<u8> ret_buffer(MAX_IPC_RETURN_SIZE);
	std::vector<u8> ipc_buffer(MAX_IPC_SIZE);
	const Socket socket = client->socket;
	s_client_socket = socket;
	const auto disconnect = [client]() {
		// An agent's pad overrides and a replay's analysis end with the client that set them.
		AgentControl::OnClientDisconnected(client->id);
		ReplayAnalysis::OnClientDisconnected(client->id);
		Debugger::OnClientDisconnected(client->id);
		Console.WriteLn("PINE: Client disconnected.");
		client->done.store(true, std::memory_order_release);
	};

	while (!s_end.load(std::memory_order_acquire))
	{
		// either int or ssize_t depending on the platform, so we have to
		// use a bunch of auto
		auto receive_length = 0;
		auto end_length = 4;
		const std::span<u8> ipc_buffer_span(ipc_buffer);

		// while we haven't received the entire packet, maybe due to
		// socket datagram splittage, we continue to read
		while (receive_length < end_length)
		{
			const auto tmp_length = read_portable(socket, &ipc_buffer_span[receive_length], end_length - receive_length);

			// the client is gone when an error happens
			if (tmp_length <= 0)
				return disconnect();

			receive_length += tmp_length;

			// if we got at least the final size then update
			if (end_length == 4 && receive_length >= 4)
			{
				end_length = FromSpan<u32>(ipc_buffer_span, 0);
				// we'd like to avoid a client trying to do OOB
				if (end_length > MAX_IPC_SIZE || end_length < 4)
					return disconnect();
			}
		}
		PINEServer::IPCBuffer res;

		{
			std::lock_guard lock(s_command_mutex);
			if (s_end.load(std::memory_order_acquire))
				return disconnect();
			res = ParseCommand(ipc_buffer_span.subspan(4), ret_buffer, static_cast<u32>(end_length) - 4, client->id);
		}

		// A full debugger context or point list may span several writes.
		for (int sent = 0; sent < res.size;)
		{
			const auto n = write_portable(socket, res.buffer.data() + sent, res.size - sent);
			if (n <= 0)
				return disconnect();
			sent += static_cast<int>(n);
		}
	}
	disconnect();
}

// Queues a screenshot without waiting for the CPU thread, which may be shutting PINE down and waiting for this client.
// Hidden, on Direct3D 11 or 12, Vulkan or OpenGL: a window this size's view, on-screen display included, a few frames
// from now.
static bool QueueOSDScreenshot(std::string path, u32 width, u32 height)
{
	if (!VMManager::HasValidVM() || !Host::InSurfacelessMode() || width == 0 || height == 0 || width > 7680 || height > 4320)
		return false;
	Host::RunOnCPUThread([path = std::move(path), width, height]() mutable {
		if (VMManager::HasValidVM())
			MTGS::RunOnGSThread([path = std::move(path), width, height]() {
				if (!GSQueueOSDSnapshot(path, width, height))
					Console.ErrorFmt("PINE: no screenshot with the on-screen display to {}.", path);
			});
	});
	return true;
}

void PINEServer::Deinitialize()
{
	s_end.store(true, std::memory_order_release);

#ifndef _WIN32
	if (!s_socket_name.empty())
	{
		unlink(s_socket_name.c_str());
		s_socket_name = {};
	}
#endif

	// shutdown() is needed, otherwise accept() will still block.
#ifdef _WIN32
	if (s_sock != INVALID_SOCKET)
		shutdown(s_sock, SD_BOTH);
#else
	if (s_sock >= 0)
		shutdown(s_sock, SHUT_RDWR);
#endif

	safe_close_portable(s_sock);

	if (s_thread.joinable())
		s_thread.join();

	// Each client's thread ends once its socket is shut down and closed. On Windows, shutting the socket down doesn't
	// wake a recv() the thread waits in, as for a client that stays connected without asking anything, as the NA2.28
	// app does while its game closes: only closing it does, so it is closed before the wait, or PCSX2 would quit only
	// once that client went.
	std::lock_guard lock(s_clients_mutex);
	for (const std::unique_ptr<Client>& client : s_clients)
	{
#ifdef _WIN32
		shutdown(client->socket, SD_BOTH);
		safe_close_portable(client->socket);
#else
		shutdown(client->socket, SHUT_RDWR);
#endif
		if (client->thread.joinable())
			client->thread.join();
#ifndef _WIN32
		safe_close_portable(client->socket);
#endif
	}
	s_clients.clear();
}

// Writes the next presented frame, or the current one while paused, to an exact PNG path and waits until it is
// written. A VM that stops before presenting a frame never reports back, so the wait gives up after 30 seconds.
static bool SaveScreenshotToFileFromServer(std::string path)
{
	struct Result
	{
		std::mutex mutex;
		std::condition_variable written;
		std::optional<bool> saved;
	};
	const std::shared_ptr<Result> result = std::make_shared<Result>();
	const auto complete = [result](bool saved) {
		std::unique_lock lock(result->mutex);
		result->saved = saved;
		result->written.notify_all();
	};

	bool queued = false;
	Host::RunOnCPUThread(
		[&path, &complete, &queued]() {
			if (!VMManager::HasValidVM())
				return;

			MTGS::RunOnGSThread([path = std::move(path), complete]() { GSQueueSnapshotToFile(path, complete); });
			queued = true;
		},
		true);
	if (!queued)
		return false;

	std::unique_lock lock(result->mutex);
	return result->written.wait_for(lock, std::chrono::seconds(30), [&result]() { return result->saved.has_value(); }) &&
	       *result->saved;
}

static bool RunVideoCaptureCommandFromServer(std::function<bool()> command)
{
	bool success = false;
	Host::RunOnCPUThread(
		[&command, &success]() {
			if (!VMManager::HasValidVM() || !MTGS::IsOpen())
				return;

			MTGS::RunOnGSThread([&command, &success]() { success = command(); });
			MTGS::WaitGS(false, false, false);
		},
		true);
	return success;
}

PINEServer::IPCBuffer PINEServer::ParseCommand(std::span<u8> buf, std::vector<u8>& ret_buffer, u32 buf_size, u64 owner)
{
	u32 ret_cnt = 5;
	u32 buf_cnt = 0;

	while (buf_cnt < buf_size)
	{
		if (!SafetyChecks(buf_cnt, 1, ret_cnt, 0, buf_size)) [[unlikely]]
			return IPCBuffer{5, MakeFailIPC(ret_buffer)};
		const u8 opcode = buf[buf_cnt++];
		if (opcode >= 0x22 && opcode <= 0x2a)
		{
			u32 consumed;
			std::vector<u8> reply;
			if (!Debugger::Command(owner, opcode, buf.subspan(buf_cnt, buf_size - buf_cnt), consumed, reply) ||
				!SafetyChecks(buf_cnt, consumed, ret_cnt, static_cast<int>(reply.size()), buf_size))
				return IPCBuffer{5, MakeFailIPC(ret_buffer)};
			std::memcpy(&ret_buffer[ret_cnt], reply.data(), reply.size());
			ret_cnt += static_cast<u32>(reply.size());
			buf_cnt += consumed;
			continue;
		}
		// example IPC messages: MsgRead/Write
		// refer to the client doc for more info on the format
		//         IPC Message event (1 byte)
		//         |  Memory address (4 byte)
		//         |  |           argument (VLE)
		//         |  |           |
		// format: XX YY YY YY YY ZZ ZZ ZZ ZZ
		//        reply code: 00 = OK, FF = NOT OK
		//        |  return value (VLE)
		//        |  |
		// reply: XX ZZ ZZ ZZ ZZ
		switch (static_cast<IPCCommand>(opcode))
		{
			case MsgRead8:
			{
				if (!VMManager::HasValidVM())
					goto error;
				if (!SafetyChecks(buf_cnt, 4, ret_cnt, 1, buf_size)) [[unlikely]]
					goto error;
				const u32 a = FromSpan<u32>(buf, buf_cnt);
				const u8 res = vtlb_ramRead<mem8_t>(a);
				ToResultVector(ret_buffer, res, ret_cnt);
				ret_cnt += 1;
				buf_cnt += 4;
				break;
			}
			case MsgRead16:
			{
				if (!VMManager::HasValidVM())
					goto error;
				if (!SafetyChecks(buf_cnt, 4, ret_cnt, 2, buf_size)) [[unlikely]]
					goto error;
				const u32 a = FromSpan<u32>(buf, buf_cnt);
				const u16 res = vtlb_ramRead<mem16_t>(a);
				ToResultVector(ret_buffer, res, ret_cnt);
				ret_cnt += 2;
				buf_cnt += 4;
				break;
			}
			case MsgRead32:
			{
				if (!VMManager::HasValidVM())
					goto error;
				if (!SafetyChecks(buf_cnt, 4, ret_cnt, 4, buf_size)) [[unlikely]]
					goto error;
				const u32 a = FromSpan<u32>(buf, buf_cnt);
				const u32 res = vtlb_ramRead<mem32_t>(a);
				ToResultVector(ret_buffer, res, ret_cnt);
				ret_cnt += 4;
				buf_cnt += 4;
				break;
			}
			case MsgRead64:
			{
				if (!VMManager::HasValidVM())
					goto error;
				if (!SafetyChecks(buf_cnt, 4, ret_cnt, 8, buf_size)) [[unlikely]]
					goto error;
				const u32 a = FromSpan<u32>(buf, buf_cnt);
				const u64 res = vtlb_ramRead<mem64_t>(a);
				ToResultVector(ret_buffer, res, ret_cnt);
				ret_cnt += 8;
				buf_cnt += 4;
				break;
			}
			case MsgWrite8:
			{
				if (!VMManager::HasValidVM() || Netplay::IsActive())
					goto error;
				if (!SafetyChecks(buf_cnt, 1 + 4, ret_cnt, 0, buf_size)) [[unlikely]]
					goto error;
				const u32 a = FromSpan<u32>(buf, buf_cnt);
				vtlb_ramWrite<mem8_t>(a, FromSpan<u8>(buf, buf_cnt + 4));
				buf_cnt += 5;
				break;
			}
			case MsgWrite16:
			{
				if (!VMManager::HasValidVM() || Netplay::IsActive())
					goto error;
				if (!SafetyChecks(buf_cnt, 2 + 4, ret_cnt, 0, buf_size)) [[unlikely]]
					goto error;
				const u32 a = FromSpan<u32>(buf, buf_cnt);
				vtlb_ramWrite<mem16_t>(a, FromSpan<u16>(buf, buf_cnt + 4));
				buf_cnt += 6;
				break;
			}
			case MsgWrite32:
			{
				if (!VMManager::HasValidVM() || Netplay::IsActive())
					goto error;
				if (!SafetyChecks(buf_cnt, 4 + 4, ret_cnt, 0, buf_size)) [[unlikely]]
					goto error;
				const u32 a = FromSpan<u32>(buf, buf_cnt);
				vtlb_ramWrite<mem32_t>(a, FromSpan<u32>(buf, buf_cnt + 4));
				buf_cnt += 8;
				break;
			}
			case MsgWrite64:
			{
				if (!VMManager::HasValidVM() || Netplay::IsActive())
					goto error;
				if (!SafetyChecks(buf_cnt, 8 + 4, ret_cnt, 0, buf_size)) [[unlikely]]
					goto error;
				const u32 a = FromSpan<u32>(buf, buf_cnt);
				vtlb_ramWrite<mem64_t>(a, FromSpan<u64>(buf, buf_cnt + 4));
				buf_cnt += 12;
				break;
			}
			case MsgVersion:
			{
				u32 size = strlen(BuildVersion::GitRev) + 7;
				if (!SafetyChecks(buf_cnt, 0, ret_cnt, size + 4, buf_size)) [[unlikely]]
					goto error;
				ToResultVector(ret_buffer, size, ret_cnt);
				ret_cnt += 4;
				snprintf(reinterpret_cast<char*>(&ret_buffer[ret_cnt]), size, "PCSX2 %s", BuildVersion::GitRev);
				ret_cnt += size;
				break;
			}
			case MsgSaveState:
			{
				if (!VMManager::HasValidVM())
					goto error;
				if (!SafetyChecks(buf_cnt, 1, ret_cnt, 0, buf_size)) [[unlikely]]
					goto error;
				Host::RunOnCPUThread([slot = FromSpan<u8>(buf, buf_cnt)] {
					VMManager::SaveStateToSlot(slot, true, [slot](const std::string& error) {
						SaveState_ReportSaveErrorOSD(error, slot);
					});
				});
				buf_cnt += 1;
				break;
			}
			case MsgLoadState:
			{
				if (!VMManager::HasValidVM())
					goto error;
				if (!SafetyChecks(buf_cnt, 1, ret_cnt, 0, buf_size)) [[unlikely]]
					goto error;
				Host::RunOnCPUThread([slot = FromSpan<u8>(buf, buf_cnt)] {
					Error state_error;
					if (!VMManager::LoadStateFromSlot(slot, false, &state_error))
						SaveState_ReportLoadErrorOSD(state_error.GetDescription(), slot, false);
				});
				buf_cnt += 1;
				break;
			}
			case MsgTitle:
			{
				if (!VMManager::HasValidVM())
					goto error;
				const std::string gameName = VMManager::GetTitle(false);
				const u32 size = gameName.size() + 1;
				if (!SafetyChecks(buf_cnt, 0, ret_cnt, size + 4, buf_size)) [[unlikely]]
					goto error;
				ToResultVector(ret_buffer, size, ret_cnt);
				ret_cnt += 4;
				memcpy(&ret_buffer[ret_cnt], gameName.c_str(), size);
				ret_cnt += size;
				break;
			}
			case MsgID:
			{
				if (!VMManager::HasValidVM())
					goto error;
				const std::string gameSerial = VMManager::GetDiscSerial();
				const u32 size = gameSerial.size() + 1;
				if (!SafetyChecks(buf_cnt, 0, ret_cnt, size + 4, buf_size)) [[unlikely]]
					goto error;
				ToResultVector(ret_buffer, size, ret_cnt);
				ret_cnt += 4;
				memcpy(&ret_buffer[ret_cnt], gameSerial.c_str(), size);
				ret_cnt += size;
				break;
			}
			case MsgUUID:
			{
				if (!VMManager::HasValidVM())
					goto error;
				const std::string crc = fmt::format("{:08x}", VMManager::GetDiscCRC());
				const u32 size = crc.size() + 1;
				if (!SafetyChecks(buf_cnt, 0, ret_cnt, size + 4, buf_size)) [[unlikely]]
					goto error;
				ToResultVector(ret_buffer, size, ret_cnt);
				ret_cnt += 4;
				memcpy(&ret_buffer[ret_cnt], crc.c_str(), size);
				ret_cnt += size;
				break;
			}
			case MsgGameVersion:
			{
				if (!VMManager::HasValidVM())
					goto error;

				const std::string ElfVersion = VMManager::GetDiscVersion();
				const u32 size = ElfVersion.size() + 1;
				if (!SafetyChecks(buf_cnt, 0, ret_cnt, size + 4, buf_size)) [[unlikely]]
					goto error;
				ToResultVector(ret_buffer, size, ret_cnt);
				ret_cnt += 4;
				memcpy(&ret_buffer[ret_cnt], ElfVersion.c_str(), size);
				ret_cnt += size;
				break;
			}
			case MsgStatus:
			{
				if (!SafetyChecks(buf_cnt, 0, ret_cnt, 4, buf_size)) [[unlikely]]
					goto error;
				EmuStatus status;

				switch (VMManager::GetState())
				{
					case VMState::Running:
						status = EmuStatus::Running;
						break;
					case VMState::Paused:
						status = EmuStatus::Paused;
						break;
					default:
						status = EmuStatus::Shutdown;
						break;
				}

				ToResultVector(ret_buffer, status, ret_cnt);
				ret_cnt += 4;
				break;
			}
			case MsgReloadPatches:
			{
				// In a session, as clearing the caches below: a reload and a recompiler reset at a moment the host chose.
				if (!VMManager::HasValidVM() || Netplay::IsActive())
					goto error;

				Host::RunOnCPUThread([]() {
					VMManager::ReloadPatches(true, false, true, true);
					VMManager::Internal::ClearCPUExecutionCaches();
				},
					true);
				break;
			}
			case MsgScreenshot:
			{
				if (!VMManager::HasValidVM())
					goto error;

				Host::RunOnCPUThread([]() {
					MTGS::RunOnGSThread([]() { GSQueueSnapshot(std::string(), 0); });
				},
					true);
				break;
			}
			case MsgPause:
			{
				if (!VMManager::HasValidVM())
					goto error;

				Host::RunOnCPUThread([]() { VMManager::SetPaused(true); }, true);
				break;
			}
			case MsgResume:
			{
				if (!VMManager::HasValidVM())
					goto error;

				Host::RunOnCPUThread([]() { VMManager::SetPaused(false); }, true);
				break;
			}
			case MsgClearExecutionCaches:
			{
				// A reset of microVU zeroes its pipeline state, which a session's console must keep.
				if (!VMManager::HasValidVM() || Netplay::IsActive())
					goto error;

				Host::RunOnCPUThread([]() { VMManager::Internal::ClearCPUExecutionCaches(); }, true);
				break;
			}
			case MsgPadPulse:
			{
				if (!VMManager::HasValidVM())
					goto error;
				if (!SafetyChecks(buf_cnt, 4, ret_cnt, 0, buf_size)) [[unlikely]]
					goto error;

				const u8 controller = FromSpan<u8>(buf, buf_cnt);
				const u8 binding = FromSpan<u8>(buf, buf_cnt + 1);
				const u16 duration_ms = FromSpan<u16>(buf, buf_cnt + 2);
				if (controller >= Pad::NUM_CONTROLLER_PORTS)
					goto error;

				PadBase* const pad = Pad::GetPad(controller);
				if (!pad ||
					pad->GetType() != Pad::ControllerType::DualShock2 ||
					binding >= PadDualshock2::Inputs::PAD_ANALOG ||
					duration_ms == 0 ||
					duration_ms > 1000)
				{
					goto error;
				}

				Host::RunOnCPUThread([controller, binding]() {
					Pad::SetControllerState(controller, binding, 1.0f);
				},
					true);
				std::this_thread::sleep_for(std::chrono::milliseconds(duration_ms));
				Host::RunOnCPUThread([controller, binding]() {
					Pad::SetControllerState(controller, binding, 0.0f);
				},
					true);
				buf_cnt += 4;
				break;
			}
			case MsgAgentSetStates:
			{
				const std::optional<AgentControl::ParsedStateRequest> request =
					AgentControl::ParseStateRequest(buf.subspan(buf_cnt, buf_size - buf_cnt));
				if (!request.has_value() || !SafetyChecks(buf_cnt, static_cast<int>(request->bytes_consumed), ret_cnt, 1, buf_size) ||
					!AgentControl::SetStatesFromServer(request->states, owner)) [[unlikely]]
				{
					AgentControl::HandleCommandError(owner);
					goto error;
				}

				buf_cnt += static_cast<u32>(request->bytes_consumed);
				ToResultVector(ret_buffer, AgentControl::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				break;
			}
			case MsgAgentStep:
			{
				const std::optional<AgentControl::ParsedStepRequest> request =
					AgentControl::ParseStepRequest(buf.subspan(buf_cnt, buf_size - buf_cnt));
				if (!request.has_value() || !SafetyChecks(buf_cnt, static_cast<int>(request->bytes_consumed),
												ret_cnt, 9, buf_size)) [[unlikely]]
				{
					AgentControl::HandleCommandError(owner);
					goto error;
				}

				AgentControl::StepTicket ticket;
				if (!AgentControl::StartStepFromServer(request.value(), &ticket, owner)) [[unlikely]]
				{
					AgentControl::HandleCommandError(owner);
					goto error;
				}

				u32 start_frame;
				u32 end_frame;
				if (!AgentControl::WaitForStepFromServer(ticket, &start_frame, &end_frame)) [[unlikely]]
				{
					AgentControl::HandleCommandError(owner);
					goto error;
				}

				buf_cnt += static_cast<u32>(request->bytes_consumed);
				ToResultVector(ret_buffer, AgentControl::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				ToResultVector(ret_buffer, start_frame, ret_cnt);
				ret_cnt += sizeof(start_frame);
				ToResultVector(ret_buffer, end_frame, ret_cnt);
				ret_cnt += sizeof(end_frame);
				break;
			}
			case MsgAgentGetStates:
			{
				const std::optional<AgentControl::ParsedSlotRequest> request =
					AgentControl::ParseSlotRequest(buf.subspan(buf_cnt, buf_size - buf_cnt), false);
				const u32 reply_size = request.has_value() ?
				                           static_cast<u32>(2 + request->slots.size() * (2 + AgentControl::PAD_STATE_SIZE)) :
				                           0;
				if (!request.has_value() || !SafetyChecks(buf_cnt, static_cast<int>(request->bytes_consumed),
												ret_cnt, reply_size, buf_size)) [[unlikely]]
				{
					AgentControl::HandleCommandError(owner);
					goto error;
				}

				std::vector<AgentControl::PadStateReadback> readback;
				if (!AgentControl::ReadStatesFromServer(request->slots, &readback)) [[unlikely]]
				{
					AgentControl::HandleCommandError(owner);
					goto error;
				}

				buf_cnt += static_cast<u32>(request->bytes_consumed);
				ToResultVector(ret_buffer, AgentControl::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				ToResultVector(ret_buffer, static_cast<u8>(readback.size()), ret_cnt);
				ret_cnt++;
				for (const AgentControl::PadStateReadback& state : readback)
				{
					ToResultVector(ret_buffer, state.slot, ret_cnt);
					ret_cnt++;
					ToResultVector(ret_buffer, static_cast<u8>(state.controlled), ret_cnt);
					ret_cnt++;
					std::copy(state.state.begin(), state.state.end(), ret_buffer.begin() + ret_cnt);
					ret_cnt += state.state.size();
				}
				break;
			}
			case MsgAgentRelease:
			{
				const std::optional<AgentControl::ParsedSlotRequest> request =
					AgentControl::ParseSlotRequest(buf.subspan(buf_cnt, buf_size - buf_cnt), true);
				if (!request.has_value() || !SafetyChecks(buf_cnt, static_cast<int>(request->bytes_consumed), ret_cnt, 1, buf_size) ||
					!AgentControl::ReleaseFromServer(request->slots, owner)) [[unlikely]]
				{
					AgentControl::HandleCommandError(owner);
					goto error;
				}

				buf_cnt += static_cast<u32>(request->bytes_consumed);
				ToResultVector(ret_buffer, AgentControl::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				break;
			}
			case MsgReplayStatus:
			{
				if (!SafetyChecks(buf_cnt, 1, ret_cnt, 13, buf_size) || buf[buf_cnt] != ReplayAnalysis::PROTOCOL_VERSION)
					goto error;

				ReplayAnalysis::ReplayStatus status;
				if (!ReplayAnalysis::QueryStatusFromServer(&status))
					goto error;

				buf_cnt++;
				ToResultVector(ret_buffer, ReplayAnalysis::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				ToResultVector(ret_buffer, status.replay_frame, ret_cnt);
				ret_cnt += sizeof(status.replay_frame);
				ToResultVector(ret_buffer, status.total_frames, ret_cnt);
				ret_cnt += sizeof(status.total_frames);
				ToResultVector(ret_buffer, status.vblank, ret_cnt);
				ret_cnt += sizeof(status.vblank);
				break;
			}
			case MsgReplayStep:
			{
				const std::optional<ReplayAnalysis::ParsedStepRequest> request =
					ReplayAnalysis::ParseStepRequest(buf.subspan(buf_cnt, buf_size - buf_cnt));
				if (!request.has_value() || !SafetyChecks(buf_cnt, static_cast<int>(request->bytes_consumed), ret_cnt, 17, buf_size))
					goto error;

				ReplayAnalysis::StepTicket ticket;
				if (!ReplayAnalysis::StartStepFromServer(request.value(), &ticket, owner))
					goto error;

				ReplayAnalysis::ReplayStepResult result;
				if (!ReplayAnalysis::WaitForStepFromServer(ticket, &result))
					goto error;

				buf_cnt += static_cast<u32>(request->bytes_consumed);
				ToResultVector(ret_buffer, ReplayAnalysis::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				ToResultVector(ret_buffer, result.start_replay_frame, ret_cnt);
				ret_cnt += sizeof(result.start_replay_frame);
				ToResultVector(ret_buffer, result.end_replay_frame, ret_cnt);
				ret_cnt += sizeof(result.end_replay_frame);
				ToResultVector(ret_buffer, result.start_vblank, ret_cnt);
				ret_cnt += sizeof(result.start_vblank);
				ToResultVector(ret_buffer, result.end_vblank, ret_cnt);
				ret_cnt += sizeof(result.end_vblank);
				break;
			}
			case MsgReplayScreenshot:
			{
				const std::optional<ReplayAnalysis::ParsedFileCaptureRequest> request =
					ReplayAnalysis::ParseFileCaptureRequest(buf.subspan(buf_cnt, buf_size - buf_cnt));
				if (!request.has_value() || !SafetyChecks(buf_cnt, static_cast<int>(request->bytes_consumed), ret_cnt, 1, buf_size) ||
					!ReplayAnalysis::SaveScreenshotFromServer(request->path))
				{
					goto error;
				}

				buf_cnt += static_cast<u32>(request->bytes_consumed);
				ToResultVector(ret_buffer, ReplayAnalysis::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				break;
			}
			case MsgScreenshotToFile:
			{
				const std::optional<ReplayAnalysis::ParsedFileCaptureRequest> request =
					ReplayAnalysis::ParseFileCaptureRequest(buf.subspan(buf_cnt, buf_size - buf_cnt), ".png");
				if (!request.has_value() ||
					!SafetyChecks(buf_cnt, static_cast<int>(request->bytes_consumed), ret_cnt, 1, buf_size) ||
					!SaveScreenshotToFileFromServer(request->path))
				{
					goto error;
				}

				buf_cnt += static_cast<u32>(request->bytes_consumed);
				ToResultVector(ret_buffer, ReplayAnalysis::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				break;
			}
			case MsgStartVideoCapture:
			{
				std::optional<ReplayAnalysis::ParsedFileCaptureRequest> request =
					ReplayAnalysis::ParseFileCaptureRequest(buf.subspan(buf_cnt, buf_size - buf_cnt), ".mkv");
				if (!request.has_value() || !SafetyChecks(buf_cnt, static_cast<int>(request->bytes_consumed), ret_cnt, 1, buf_size) ||
					!RunVideoCaptureCommandFromServer([path = std::move(request->path)]() mutable {
						return !GSCapture::IsCapturing() && GSBeginCapture(std::move(path), true);
					}))
				{
					goto error;
				}

				buf_cnt += static_cast<u32>(request->bytes_consumed);
				ToResultVector(ret_buffer, ReplayAnalysis::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				break;
			}
			case MsgStopVideoCapture:
			{
				if (!SafetyChecks(buf_cnt, 1, ret_cnt, 1, buf_size) || buf[buf_cnt] != ReplayAnalysis::PROTOCOL_VERSION ||
					!RunVideoCaptureCommandFromServer([]() { return GSCapture::IsCapturing() && GSEndCapture(); }))
				{
					goto error;
				}

				buf_cnt++;
				ToResultVector(ret_buffer, ReplayAnalysis::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				break;
			}
			case MsgReplayShutdown:
			{
				if (!SafetyChecks(buf_cnt, 1, ret_cnt, 1, buf_size) || buf[buf_cnt] != ReplayAnalysis::PROTOCOL_VERSION ||
					!ReplayAnalysis::RequestShutdownFromServer())
				{
					goto error;
				}

				buf_cnt++;
				ToResultVector(ret_buffer, ReplayAnalysis::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				break;
			}
			case MsgReplayGSDump:
			{
				const std::optional<ReplayAnalysis::ParsedGSDumpRequest> request =
					ReplayAnalysis::ParseGSDumpRequest(buf.subspan(buf_cnt, buf_size - buf_cnt));
				if (!request.has_value() ||
					!SafetyChecks(buf_cnt, static_cast<int>(request->bytes_consumed), ret_cnt, 1, buf_size) ||
					!ReplayAnalysis::QueueGSDumpFromServer(request->path, request->frame_count))
				{
					goto error;
				}

				buf_cnt += static_cast<u32>(request->bytes_consumed);
				ToResultVector(ret_buffer, ReplayAnalysis::PROTOCOL_VERSION, ret_cnt);
				ret_cnt++;
				break;
			}
			case MsgOSDScreenshotToFile:
			{
				// u8 version 1, u32 width, u32 height, u32 length, then the path's bytes; replies u8 1 once queued. A
				// few frames on, what a window that size would show, on-screen display included, is written there as
				// PNG, so the caller waits for the file. Only a hidden PCSX2 on Direct3D 11 or 12, Vulkan or OpenGL takes
				// it.
				if (!SafetyChecks(buf_cnt, 13, ret_cnt, 1, buf_size) || buf[buf_cnt] != 1) [[unlikely]]
					goto error;
				const u32 width = FromSpan<u32>(buf, buf_cnt + 1);
				const u32 height = FromSpan<u32>(buf, buf_cnt + 5);
				const u32 length = FromSpan<u32>(buf, buf_cnt + 9);
				if (length == 0 || length > MAX_SCREENSHOT_PATH || !SafetyChecks(buf_cnt + 13, static_cast<int>(length), ret_cnt, 1, buf_size))
					goto error;
				std::string path(reinterpret_cast<const char*>(&buf[buf_cnt + 13]), length);
				if (path.find('\0') != std::string::npos || !QueueOSDScreenshot(std::move(path), width, height))
					goto error;
				buf_cnt += 13 + length;
				ret_buffer[ret_cnt] = 1;
				ret_cnt += 1;
				break;
			}
			case MsgWindowScreenshotToFile:
			{
				// u8 version 1, u32 length then the window's name, u32 length then the path's bytes; replies u8 1 once
				// asked. The window, "main", "hotkeys" or a status bar menu as Host::SaveWindowScreenshot names them, is written there as
				// PNG as it draws, so the caller waits for the file.
				if (!SafetyChecks(buf_cnt, 5, ret_cnt, 1, buf_size) || buf[buf_cnt] != 1) [[unlikely]]
					goto error;
				const u32 name_length = FromSpan<u32>(buf, buf_cnt + 1);
				if (name_length == 0 || name_length > 64 || !SafetyChecks(buf_cnt + 5, static_cast<int>(name_length) + 4, ret_cnt, 1, buf_size))
					goto error;
				std::string window(reinterpret_cast<const char*>(&buf[buf_cnt + 5]), name_length);
				const u32 length = FromSpan<u32>(buf, buf_cnt + 5 + name_length);
				const u32 path_at = buf_cnt + 9 + name_length;
				if (length == 0 || length > MAX_SCREENSHOT_PATH || !SafetyChecks(path_at, static_cast<int>(length), ret_cnt, 1, buf_size))
					goto error;
				std::string path(reinterpret_cast<const char*>(&buf[path_at]), length);
				if (path.find('\0') != std::string::npos || !Host::SaveWindowScreenshot(std::move(window), std::move(path)))
					goto error;
				buf_cnt += 9 + name_length + length;
				ret_buffer[ret_cnt] = 1;
				ret_cnt += 1;
				break;
			}
			case MsgClickStatusBar:
			{
				// u8 version 1, u32 length then the field's name, "connection", "speed" in a live match, or the
				// toolbar's "restart"; replies u8 1 once clicked. A field that doesn't show, or another name, is refused.
				if (!SafetyChecks(buf_cnt, 5, ret_cnt, 1, buf_size) || buf[buf_cnt] != 1) [[unlikely]]
					goto error;
				const u32 length = FromSpan<u32>(buf, buf_cnt + 1);
				if (length == 0 || length > 64 || !SafetyChecks(buf_cnt + 5, static_cast<int>(length), ret_cnt, 1, buf_size))
					goto error;
				if (!Host::ClickStatusBarField(std::string(reinterpret_cast<const char*>(&buf[buf_cnt + 5]), length)))
					goto error;
				buf_cnt += 5 + length;
				ret_buffer[ret_cnt] = 1;
				ret_cnt += 1;
				break;
			}
			case MsgPressHotkey:
			{
				// u8 version 1, u32 length then the hotkey's name as PCSX2's settings name it, such as FrameAdvance;
				// replies u8 1 once asked. The hotkey is pressed and released on the CPU thread, as a key bound to it
				// presses it, so it does what that key would; a hotkey this PCSX2 doesn't offer is refused.
				if (!SafetyChecks(buf_cnt, 5, ret_cnt, 1, buf_size) || buf[buf_cnt] != 1) [[unlikely]]
					goto error;
				const u32 length = FromSpan<u32>(buf, buf_cnt + 1);
				if (length == 0 || length > 64 || !SafetyChecks(buf_cnt + 5, static_cast<int>(length), ret_cnt, 1, buf_size))
					goto error;
				const std::string name(reinterpret_cast<const char*>(&buf[buf_cnt + 5]), length);
				void (*handler)(s32) = nullptr;
				for (const HotkeyInfo* hotkey : InputManager::GetHotkeyList())
				{
					if (name == hotkey->name)
						handler = hotkey->handler;
				}
				if (!handler)
					goto error;
				Host::RunOnCPUThread([handler]() {
					handler(1);
					handler(0);
				});
				buf_cnt += 5 + length;
				ret_buffer[ret_cnt] = 1;
				ret_cnt += 1;
				break;
			}
			case MsgClose:
			{
				// u8 version 1; replies u8 1, and PCSX2 closes as its Close closes it, without asking, so its PINE
				// connection ends with it.
				if (!SafetyChecks(buf_cnt, 1, ret_cnt, 1, buf_size) || buf[buf_cnt] != 1) [[unlikely]]
					goto error;
				Console.WriteLn("PINE: closing PCSX2 for its client.");
				Host::RequestExitApplication(false);
				buf_cnt += 1;
				ret_buffer[ret_cnt] = 1;
				ret_cnt += 1;
				break;
			}
			case MsgNetplayLag:
			{
				if (!SafetyChecks(buf_cnt, 5, ret_cnt, 1, buf_size) || buf[buf_cnt] != 1) [[unlikely]]
					goto error;
				if (!Netplay::SetSimulatedLag(FromSpan<u16>(buf, buf_cnt + 1), FromSpan<u16>(buf, buf_cnt + 3)))
					goto error;
				buf_cnt += 5;
				ret_buffer[ret_cnt++] = 1;
				break;
			}
			case MsgNetplayInput:
			{
				// u8 version 1, u8 count, then `count` entries of {u32 frame, u8 controlled, u8 state[18]}, which
				// Netplay::ScheduleAgentInput takes; replies u8 1. An entry with `controlled` 0 hands the player back.
				if (!SafetyChecks(buf_cnt, 2, ret_cnt, 1, buf_size) || buf[buf_cnt] != 1) [[unlikely]]
					goto error;
				const u32 count = buf[buf_cnt + 1];
				if (count == 0 || !SafetyChecks(buf_cnt + 2, static_cast<int>(count * NETPLAY_INPUT_ENTRY_SIZE), ret_cnt, 1, buf_size))
					goto error;
				for (u32 i = 0; i < count; i++)
				{
					const u32 at = buf_cnt + 2 + i * NETPLAY_INPUT_ENTRY_SIZE;
					std::optional<std::array<u8, 18>> state;
					if (buf[at + 4] != 0)
					{
						state.emplace();
						memcpy(state->data(), &buf[at + 5], state->size());
					}
					if (!Netplay::ScheduleAgentInput(FromSpan<u32>(buf, at), state))
						goto error;
				}
				buf_cnt += 2 + count * NETPLAY_INPUT_ENTRY_SIZE;
				ret_buffer[ret_cnt] = 1;
				ret_cnt += 1;
				break;
			}
			case MsgWaitingRoom:
			{
				// u8 version 1, u8 event as WaitingRoom::Event numbers it, and for Joined, u32 length and the guest's
				// name in UTF-8; replies u8 1.
				if (!SafetyChecks(buf_cnt, 2, ret_cnt, 1, buf_size) || buf[buf_cnt] != 1) [[unlikely]]
					goto error;
				const u8 event = buf[buf_cnt + 1];
				if (event < static_cast<u8>(WaitingRoom::Event::Opened) || event > static_cast<u8>(WaitingRoom::Event::Closed))
					goto error;
				std::string guest;
				u32 size = 2;
				if (event == static_cast<u8>(WaitingRoom::Event::Joined))
				{
					if (!SafetyChecks(buf_cnt + 2, 4, ret_cnt, 1, buf_size))
						goto error;
					const u32 length = FromSpan<u32>(buf, buf_cnt + 2);
					if (length > MAX_GUEST_NAME || !SafetyChecks(buf_cnt + 6, static_cast<int>(length), ret_cnt, 1, buf_size))
						goto error;
					guest.assign(reinterpret_cast<const char*>(&buf[buf_cnt + 6]), length);
					if (guest.find('\0') != std::string::npos)
						goto error;
					size += 4 + length;
				}
				WaitingRoom::Report(static_cast<WaitingRoom::Event>(event), guest);
				buf_cnt += size;
				ret_buffer[ret_cnt] = 1;
				ret_cnt += 1;
				break;
			}
			case MsgNetplayStatus:
			{
				// Key=value lines, as Netplay::ReportStatus gives them, sized and terminated like MsgTitle's title, and
				// once the player chose Stop Hosting in a waiting room, stop_hosting=1, until the app reports the room
				// closed.
				std::string netplay = Netplay::ReportStatus();
				if (WaitingRoom::IsStopHostingChosen())
					netplay += "stop_hosting=1\n";
				const u32 size = netplay.size() + 1;
				if (!SafetyChecks(buf_cnt, 0, ret_cnt, size + 4, buf_size)) [[unlikely]]
					goto error;
				ToResultVector(ret_buffer, size, ret_cnt);
				ret_cnt += 4;
				memcpy(&ret_buffer[ret_cnt], netplay.c_str(), size);
				ret_cnt += size;
				break;
			}
			default:
			{
			error:
				return IPCBuffer{5, MakeFailIPC(ret_buffer)};
			}
		}
	}
	return IPCBuffer{(int)ret_cnt, MakeOkIPC(ret_buffer, ret_cnt)};
}
