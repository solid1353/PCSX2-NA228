// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"
#include "PINEDebugger.h"

#include "Counters.h"
#include "DebugTools/Breakpoints.h"
#include "DebugTools/Debug.h"
#include "DebugTools/DebugInterface.h"
#include "DebugTools/MIPSAnalyst.h"
#include "Host.h"
#include "Netplay.h"
#include "PINE.h"
#include "R3000A.h"
#include "R5900.h"
#include "R5900OpcodeTables.h"
#include "Recording/InputRecording.h"
#include "VMManager.h"
#include "vtlb.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <optional>
#include <string_view>
#include <utility>

namespace PINEServer::Debugger
{
	using Bytes = std::vector<u8>;

	enum CommandCode : u8
	{
		Inspect = 0x22, Registers, Threads, Stack, Add, Remove, List, Run, Evaluate
	};

	enum class Reason : u8
	{
		None, Execute, Watch, Condition, Limit, Step, ReplayEnd, Pause, ExpressionError
	};

	class Reader
	{
	public:
		explicit Reader(std::span<const u8> data) : remaining(data) {}

		template <typename T>
		bool Read(T& value)
		{
			if (remaining.size() < sizeof(value))
				return false;
			std::memcpy(&value, remaining.data(), sizeof(value));
			remaining = remaining.subspan(sizeof(value));
			return true;
		}

		bool ReadString(std::string& value)
		{
			u16 size;
			if (!Read(size) || size > 1024 || size > remaining.size())
				return false;
			value.assign(reinterpret_cast<const char*>(remaining.data()), size);
			remaining = remaining.subspan(size);
			return value.find('\0') == std::string::npos;
		}

		bool Parse(Request& req)
		{
			u8 version;
			if (!Read(version) || version != 1)
				return false;
			if (req.command == List)
				return true;
			if (req.command == Remove)
				return Read(req.argument);
			if (!Read(req.cpu) || (req.cpu != BREAKPOINT_EE && req.cpu != BREAKPOINT_IOP))
				return false;

			switch (req.command)
			{
				case Inspect:
				case Registers:
				case Threads:
					return true;
				case Stack:
					return Read(req.argument);
				case Add:
					return Read(req.kind) && req.kind >= 1 && req.kind <= 4 && Read(req.argument) &&
						Read(req.size) && req.size && static_cast<u64>(req.argument) + req.size <= (1ull << 32) &&
						(req.kind != 1 || (req.size == 4 && !(req.argument & 3))) && ReadString(req.expression);
				case Run:
					return Read(req.kind) && req.kind <= 3 && Read(req.argument) && req.argument &&
						ReadString(req.expression) && (!req.kind || req.expression.empty());
				case Evaluate:
					return ReadString(req.expression) && !req.expression.empty();
				default:
					return false;
			}
		}

		std::span<const u8> remaining;
	};

	std::optional<Request> ParseRequest(u8 opcode, std::span<const u8> payload, u32& consumed)
	{
		Request req{opcode};
		Reader reader(payload);
		if (!reader.Parse(req))
			return std::nullopt;
		consumed = static_cast<u32>(payload.size() - reader.remaining.size());
		return req;
	}

	template <typename T>
	static void Put(Bytes& bytes, T value)
	{
		const auto* first = reinterpret_cast<const u8*>(&value);
		bytes.insert(bytes.end(), first, first + sizeof(value));
	}

	static void PutString(Bytes& bytes, std::string_view value)
	{
		value = value.substr(0, UINT16_MAX);
		Put<u16>(bytes, static_cast<u16>(value.size()));
		bytes.insert(bytes.end(), value.begin(), value.end());
	}

	struct Reply
	{
		std::atomic_bool cancelled{false};
		std::promise<Bytes> result;
	};

	struct Point
	{
		u32 id;
		Request spec;
		PostfixExpression condition;
	};

	struct Stop
	{
		u8 cpu = 0;
		Reason reason = Reason::None;
		u8 access = 0;
		u32 id = 0;
		u32 pc = 0;
		u32 instruction = 0;
		u32 address = 0;
		u32 size = 0;
	};

	struct PendingRun
	{
		std::shared_ptr<Reply> reply;
		u8 cpu;
		u32 remaining;
		PostfixExpression condition;
		std::optional<u32> target;
		// Stop at the next executed instruction, even on a self-branch or exception.
		bool single = false;
		bool started = false;
	};

	u8 g_active_cpus = 0;
	// The client thread only reads the ID to avoid queueing work on an
	// unrelated disconnect (including during application shutdown).
	static std::atomic<u64> s_owner{0};
	static u32 s_next_id = 1;
	static std::vector<Point> s_points;
	static std::optional<PendingRun> s_run;
	static Stop s_stop;
	static std::optional<u32> s_resume_pc;
	static u8 s_resume_cpu = 0;

	static DebugInterface& CPU(u8 cpu)
	{
		return DebugInterface::get(static_cast<BreakPointCpu>(cpu));
	}

	static bool Replay()
	{
		const auto& controls = g_InputRecording.getControls();
		return ReplayAnalysis::IsReadOnlyReplay(g_InputRecording.isActive(), controls.isRecording(), controls.isReplaying());
	}

	static bool AtReplayEnd()
	{
		return Replay() && g_InputRecording.getFrameCounter() >= g_InputRecording.getData().getTotalFrames();
	}

	static u32 Normalize(u8 cpu, u32 address)
	{
		if (cpu == BREAKPOINT_EE)
			return standardizeBreakpointAddress(address);
		const u32 physical = address & 0x1fffffff;
		// The IOP maps all 8 MiB of the RAM window even when less RAM is installed.
		return physical < 0x800000 ? physical & (Ps2MemSize::ExposedIopRam - 1) : physical;
	}

	static u32 InstructionFlags(u8 cpu, u32 op)
	{
		return DebugInterface::GetInstructionFlags(static_cast<BreakPointCpu>(cpu), op);
	}

	static bool ReadInstruction(u8 cpu, u32 pc, u32& instruction)
	{
		if (cpu == BREAKPOINT_EE)
			return vtlb_memSafeReadBytes(pc, &instruction, sizeof(instruction));
		bool valid;
		instruction = CPU(cpu).Read32(Normalize(cpu, pc), &valid);
		return valid;
	}

	static Bytes Context(u8 cpu)
	{
		auto& debug = CPU(cpu);
		const bool paused = VMManager::GetState() == VMState::Paused;
		const Stop stop = (paused && cpu == s_stop.cpu) ? s_stop : Stop{};
		const bool replay = Replay();
		const u32 pc = debug.getPC();
		u32 op;
		const bool valid = ReadInstruction(cpu, pc, op);
		std::string text;
		if (valid && cpu == BREAKPOINT_IOP)
			text = R3000A::disR3000AF(op, pc);
		else if (valid)
			R5900::disR5900Fasm(text, op, pc, false);

		Bytes result{1, cpu, static_cast<u8>(paused), static_cast<u8>(stop.reason), stop.access};
		Put(result, g_FrameCount);
		Put(result, replay ? g_InputRecording.getFrameCounter() : UINT32_MAX);
		Put(result, replay ? g_InputRecording.getData().getTotalFrames() : UINT32_MAX);
		Put(result, pc);
		Put(result, valid ? op : 0u);
		Put(result, stop.id);
		Put(result, stop.pc);
		Put(result, stop.instruction);
		Put(result, stop.address);
		Put(result, stop.size);
		PutString(result, text);
		return result;
	}

	static void WriteRegisters(Bytes& result, DebugInterface& debug)
	{
		u16 count = 0;
		for (int cat = 0; cat < debug.getRegisterCategoryCount(); ++cat)
			count += static_cast<u16>(debug.getRegisterCount(cat));
		Put(result, count);
		for (int cat = 0; cat < debug.getRegisterCategoryCount(); ++cat)
		{
			for (int i = 0; i < debug.getRegisterCount(cat); ++i)
			{
				Put<u8>(result, static_cast<u8>(cat));
				Put<u8>(result, static_cast<u8>(i));
				Put<u16>(result, static_cast<u16>(debug.getRegisterSize(cat)));
				PutString(result, debug.getRegisterCategoryName(cat));
				PutString(result, debug.getRegisterName(cat, i));
				Put(result, debug.getRegister(cat, i));
			}
		}
	}

	static void WriteThreads(Bytes& result, DebugInterface& debug)
	{
		const auto threads = debug.GetThreadList();
		Put<u16>(result, static_cast<u16>(threads.size()));
		for (const auto& t : threads)
		{
			Put(result, t->TID());
			Put(result, t->Status() == ThreadStatus::THS_RUN ? debug.getPC() : t->PC());
			Put(result, t->EntryPoint());
			Put(result, t->Priority());
			Put(result, static_cast<u32>(t->Status()));
			Put(result, static_cast<u32>(t->Wait()));
			Put(result, t->WaitId());
		}
	}

	static std::vector<MipsStackWalk::StackFrame> Walk(u8 cpu, u32 tid)
	{
		auto& debug = CPU(cpu);
		for (const auto& t : debug.GetThreadList())
		{
			const bool running = t->Status() == ThreadStatus::THS_RUN;
			if (tid == UINT32_MAX ? !running : tid != t->TID())
				continue;
			if (running)
				return debug.StackTrace(*t);

			// A dormant thread need not have valid saved registers.
			const u32 ctx = t->RegCtx();
			if (!ctx || t->Status() == ThreadStatus::THS_DORMANT)
				return {};
			if (cpu == BREAKPOINT_IOP)
				return debug.StackTrace(*t);
			EEInternalCtx regs;
			if (!vtlb_memSafeReadBytes(ctx, &regs, sizeof(regs)))
				return {};
			return MipsStackWalk::Walk(&debug, t->PC(), regs.gpr[30]._u32[0], regs.gpr[28]._u32[0], t->EntryPoint());
		}
		if (tid == UINT32_MAX)
			return MipsStackWalk::Walk(&debug, debug.getPC(), debug.getRegister(0, 31)._u32[0], debug.getRegister(0, 29)._u32[0], 0);
		return {};
	}

	// PINE points never enter the desktop debugger's lists. The JIT emits
	// callbacks only at possible hits. Existing callbacks recheck ownership
	// and the current set on the CPU thread, so removal needs no code writes.
	static void Refresh()
	{
		g_active_cpus = 0;
		for (const Point& point : s_points)
			g_active_cpus |= point.spec.cpu;
		if (s_run && (s_run->single || s_run->target))
			g_active_cpus |= s_run->cpu;
		if (!s_run && s_points.empty())
			s_owner = 0;
		if (!Active(s_resume_cpu))
			s_resume_pc.reset();
	}

	static void Recompile(u8 cpu)
	{
		// Only called with the VM paused, before starting a new run.
		if (cpu == BREAKPOINT_EE && CHECK_EEREC)
			Cpu->Reset();
		else if (cpu == BREAKPOINT_IOP && CHECK_IOPREC)
			psxCpu->Reset();
	}

	static bool HasDelaySlot(u32 flags)
	{
		const u32 type = flags & BRANCHTYPE_MASK;
		return (flags & IS_BRANCH) && type != BRANCHTYPE_ERET && type != BRANCHTYPE_SYSCALL;
	}

	static bool Candidate(u8 cpu, u32 pc, u32 flags)
	{
		for (const Point& point : s_points)
		{
			const auto& p = point.spec;
			if (p.cpu != cpu)
				continue;
			if (p.kind == 1 ? Normalize(cpu, pc) == Normalize(cpu, p.argument) :
				(flags & IS_MEMORY) && (p.kind == 4 || p.kind == ((flags & IS_STORE) ? 3 : 2)))
				return true;
		}
		return false;
	}

	bool NeedsCheck(u8 cpu, u32 pc)
	{
		if (s_run && s_run->cpu == cpu && (s_run->single ||
			(s_run->target && Normalize(cpu, pc) == Normalize(cpu, *s_run->target))))
			return true;
		u32 op;
		if (!ReadInstruction(cpu, pc, op))
			return false;
		const u32 flags = InstructionFlags(cpu, op);
		return Candidate(cpu, pc, flags) || (HasDelaySlot(flags) && ReadInstruction(cpu, pc + 4, op) &&
			Candidate(cpu, pc + 4, InstructionFlags(cpu, op)));
	}

	Access GetAccess(u32 base, u32 op, u32 flags)
	{
		const u32 type = flags & MEMTYPE_MASK;
		if (type < MEMTYPE_BYTE || type > MEMTYPE_QWORD)
			return {};
		Access hit{base + static_cast<s16>(op), 1u << (type - MEMTYPE_BYTE)};
		// Little-endian partial loads/stores touch just one side of the
		// aligned word. LQ/SQ use the aligned quadword.
		const u32 offset = hit.address & (hit.size - 1);
		if (flags & IS_LEFT)
		{
			hit.address -= offset;
			hit.size = offset + 1;
		}
		else if (flags & IS_RIGHT)
			hit.size -= offset;
		else if (hit.size == 16)
			hit.address -= offset;
		return hit;
	}

	static Stop Decode(u8 cpu, u32 pc, u32 op, u32 link_reg = 0)
	{
		Stop hit{cpu, Reason::Execute, 0, 0, pc, op};
		const u32 flags = InstructionFlags(cpu, op);
		if (flags & IS_MEMORY)
		{
			const u32 base = (op >> 21) & 31;
			const u32 value = (link_reg && base == link_reg) ? pc + 4 : CPU(cpu).getRegister(0, base)._u32[0];
			const Access access = GetAccess(value, op, flags);
			hit.address = access.address;
			hit.access = (flags & IS_STORE) ? 2 : 1;
			hit.size = access.size;
		}
		return hit;
	}

	static bool Matches(const Request& p, const Stop& hit)
	{
		if (p.kind == 1)
			return Normalize(p.cpu, p.argument) == Normalize(p.cpu, hit.pc);
		if (!hit.access || !hit.size || (p.kind != 4 && p.kind != hit.access + 1))
			return false;

		const u64 start = Normalize(p.cpu, p.argument);
		const u64 accessed = Normalize(p.cpu, hit.address);
		return start < accessed + hit.size && accessed < start + p.size;
	}

	static bool Pause(Stop stop)
	{
		s_stop = stop;
		VMManager::SetPaused(true);
		return VMManager::GetState() == VMState::Paused;
	}

	static Reason EvaluateCondition(u8 cpu, PostfixExpression& expression)
	{
		if (expression.empty())
			return Reason::None;
		u64 value;
		std::string error;
		if (!CPU(cpu).parseExpression(expression, value, error))
			return Reason::ExpressionError;
		return value ? Reason::Condition : Reason::None;
	}

	bool Check(u8 cpu)
	{
		if (!Active(cpu) || VMManager::GetState() != VMState::Running || Netplay::IsActive())
			return false;
		auto& debug = CPU(cpu);
		const u32 pc = debug.getPC();
		const bool stepping = s_run && s_run->cpu == cpu && s_run->single;
		const bool next = stepping && std::exchange(s_run->started, true);
		if (s_resume_pc && s_resume_cpu == cpu && std::exchange(s_resume_pc, std::nullopt) == pc)
			return false;

		// Inspect a branch and its non-annulled slot together, before
		// changing PC, link register or branch state.
		u32 op;
		if (!s_points.empty() && ReadInstruction(cpu, pc, op))
		{
			const Stop instruction = Decode(cpu, pc, op);
			const u32 flags = InstructionFlags(cpu, op);
			std::optional<Stop> slot;
			if (HasDelaySlot(flags) &&
				(!(flags & IS_LIKELY) || MIPSAnalyst::GetOpcodeInfo(&debug, pc).conditionMet))
			{
				u32 delay;
				const u32 link = (flags & BRANCHTYPE_MASK) == BRANCHTYPE_REGISTER ? ((op >> 11) & 31) : 31;
				if (ReadInstruction(cpu, pc + 4, delay))
					slot = Decode(cpu, pc + 4, delay, (flags & IS_LINKED) ? link : 0);
			}
			for (Point& p : s_points)
			{
				if (p.spec.cpu != cpu)
					continue;
				const bool first = Matches(p.spec, instruction);
				if (!first && (!slot || !Matches(p.spec, *slot)))
					continue;
				if (!p.condition.empty())
				{
					const Reason condition = EvaluateCondition(cpu, p.condition);
					if (condition == Reason::None)
						continue;
					if (condition == Reason::ExpressionError)
						return Pause({cpu, condition});
				}

				Stop hit = first ? instruction : *slot;
				hit.id = p.id;
				if (p.spec.kind == 1)
					hit.access = hit.address = hit.size = 0;
				else
					hit.reason = Reason::Watch;
				s_resume_pc = pc;
				s_resume_cpu = cpu;
				return Pause(hit);
			}
		}

		if (next || (s_run && s_run->cpu == cpu && s_run->target &&
			Normalize(cpu, pc) == Normalize(cpu, *s_run->target)))
			return Pause({cpu, Reason::Step});
		return false;
	}

	void OnInputFrameProcessed()
	{
		if (!s_run || VMManager::GetState() != VMState::Running)
			return;
		Reason reason = AtReplayEnd() ? Reason::ReplayEnd : EvaluateCondition(s_run->cpu, s_run->condition);
		if (reason == Reason::None && --s_run->remaining == 0)
			reason = Reason::Limit;
		if (reason != Reason::None)
			Pause({s_run->cpu, reason});
	}

	void OnVMResumed()
	{
		s_stop = {};
	}

	void OnVMPaused()
	{
		if (!s_run)
			return;
		if (s_stop.reason == Reason::None)
			s_stop = {s_run->cpu, AtReplayEnd() ? Reason::ReplayEnd : Reason::Pause};

		// A replay may pause inside input polling, and an IOP hit must
		// unwind to the EE. Collect the context after that callback returns.
		Host::RunOnCPUThread([reply = s_run->reply]() {
			if (!s_run || s_run->reply != reply)
				return;
			Bytes context;
			if (VMManager::GetState() == VMState::Paused)
				context = Context(s_stop.cpu ? s_stop.cpu : s_run->cpu);
			s_run.reset();
			Refresh();
			reply->result.set_value(std::move(context));
		});
	}

	void Reset()
	{
		if (s_run)
			s_run->reply->result.set_value({});
		s_run.reset();
		s_points.clear();
		s_stop = {};
		s_resume_pc.reset();
		Refresh();
	}

	void OnClientDisconnected(u64 owner)
	{
		if (s_owner.load() != owner)
			return;
		Host::RunOnCPUThread([owner]() {
			if (s_owner != owner)
				return;
			const bool stop = s_run.has_value();
			Reset();
			if (stop && VMManager::GetState() == VMState::Running)
				VMManager::SetPaused(true);
		});
	}

	static bool BeginRun(const Request& req, const std::shared_ptr<Reply>& reply, PostfixExpression condition, Bytes& result)
	{
		auto& debug = CPU(req.cpu);
		PendingRun run{reply, req.cpu, req.argument, std::move(condition)};
		const Reason reason = AtReplayEnd() ? Reason::ReplayEnd : EvaluateCondition(req.cpu, run.condition);
		if (reason != Reason::None)
		{
			s_stop = {req.cpu, reason};
			result = Context(req.cpu);
			return true;
		}

		if (req.kind == 3)
		{
			const auto stack = Walk(req.cpu, UINT32_MAX);
			if (stack.size() < 2 || (stack[1].pc & 3) || !stack[1].pc)
				return false;
			run.target = stack[1].pc;
		}
		else if (req.kind)
		{
			const u32 pc = debug.getPC();
			u32 op;
			if (!ReadInstruction(req.cpu, pc, op))
				return false;
			const u32 flags = InstructionFlags(req.cpu, op);
			const bool call = (flags & IS_LINKED) &&
				((flags & BRANCHTYPE_MASK) != BRANCHTYPE_REGISTER || ((op >> 11) & 31));
			if (req.kind == 2 && call)
				run.target = pc + 8;
			else
				run.single = true;
		}

		s_run = std::move(run);
		Refresh();
		if (req.kind)
			Recompile(req.cpu);
		VMManager::SetPaused(false);
		if (VMManager::GetState() == VMState::Running)
			return true;
		s_run.reset();
		Refresh();
		return false;
	}

	static Bytes Dispatch(u64 owner, Request& req, const std::shared_ptr<Reply>& reply)
	{
		if (!VMManager::HasValidVM() || Netplay::IsActive() || reply->cancelled.load() ||
			(req.command != Inspect && req.command != List && VMManager::GetState() != VMState::Paused))
			return {};
		if ((req.command == Add || req.command == Remove || req.command == Run) &&
			(s_run || (s_owner && s_owner != owner)))
			return {};

		PostfixExpression condition;
		std::string error;
		if (!req.expression.empty() &&
			(!CPU(req.cpu).initExpression(req.expression.c_str(), condition, error) || condition.empty()))
			return {};

		Bytes result{1};
		switch (req.command)
		{
			case Inspect:
				return Context(req.cpu);
			case Registers:
				WriteRegisters(result, CPU(req.cpu));
				break;
			case Threads:
				WriteThreads(result, CPU(req.cpu));
				break;
			case Stack:
			{
				const auto frames = Walk(req.cpu, req.argument);
				Put<u16>(result, static_cast<u16>(frames.size()));
				for (const auto& frame : frames)
				{
					Put(result, frame.entry);
					Put(result, frame.pc);
					Put(result, frame.sp);
					Put<s32>(result, frame.stackSize);
				}
				break;
			}
			case Add:
			{
				if (s_points.size() >= 256 || !s_next_id)
					return {};
				s_owner = owner;
				Put(result, s_next_id);
				s_points.push_back({s_next_id++, req, std::move(condition)});
				Refresh();
				Recompile(req.cpu);
				break;
			}
			case Remove:
			{
				const size_t removed = std::erase_if(s_points, [&req](const Point& p) {
					return !req.argument || p.id == req.argument;
				});
				if (req.argument && !removed)
					return {};
				Refresh();
				break;
			}
			case List:
			{
				Put<u16>(result, owner == s_owner ? static_cast<u16>(s_points.size()) : 0);
				if (owner == s_owner)
				{
					for (const Point& p : s_points)
					{
						Put(result, p.id);
						Put(result, p.spec.cpu);
						Put(result, p.spec.kind);
						Put(result, p.spec.argument);
						Put(result, p.spec.size);
						PutString(result, p.spec.expression);
					}
				}
				break;
			}
			case Run:
				if (!BeginRun(req, reply, std::move(condition), result))
					return {};
				if (s_run)
					s_owner = owner;
				break;
			case Evaluate:
			{
				u64 value;
				if (!CPU(req.cpu).parseExpression(condition, value, error))
					return {};
				Put(result, value);
				break;
			}
		}
		return result;
	}

	bool Command(u64 owner, u8 opcode, std::span<const u8> payload, u32& consumed, Bytes& reply)
	{
		auto req = ParseRequest(opcode, payload, consumed);
		if (!req)
			return false;

		// Never hold a reference into a socket buffer across an asynchronous
		// resume, VM shutdown or client disconnect.
		auto response = std::make_shared<Reply>();
		auto future = response->result.get_future();
		Host::RunOnCPUThread([owner, req = std::move(*req), response]() mutable {
			Bytes bytes = Dispatch(owner, req, response);
			// A disconnect can race expression parsing or JIT cache reset,
			// before the CPU thread has published the new owner.
			if (response->cancelled.load())
				OnClientDisconnected(owner);
			if (!s_run || s_run->reply != response)
				response->result.set_value(std::move(bytes));
		});

		while (future.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready)
		{
			if (!ClientConnected())
			{
				response->cancelled.store(true);
				return false;
			}
		}
		reply = future.get();
		return !reply.empty();
	}
} // namespace PINEServer::Debugger
