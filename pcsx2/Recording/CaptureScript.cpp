// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "CaptureScript.h"

#include "common/FileSystem.h"

#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstring>
#include <limits>

namespace CaptureScript
{
	std::optional<u64> Read::ResolveAddress(const std::span<const u8> ram) const
	{
		u64 address = offset;
		if (address > std::numeric_limits<u32>::max())
			return std::nullopt;
		if (pointer)
		{
			const auto base = pointer->Evaluate(ram);
			// Reject a null pointer before adding offsets: [null+8] is not RAM at address 8.
			if (!base || *base <= 0 || static_cast<u64>(*base) > std::numeric_limits<u32>::max() - address)
				return std::nullopt;
			address += *base;
		}
		return address;
	}

	std::optional<s64> Read::Evaluate(const std::span<const u8> ram) const
	{
		const auto resolved = ResolveAddress(ram);
		if (!resolved)
			return std::nullopt;
		const u64 address = *resolved;
		const size_t size = (type == Type::U32 || type == Type::F32) ? 4 : (type == Type::U8 ? 1 : 2);
		if (address > ram.size() || size > ram.size() - address)
			return std::nullopt;
		u32 bits = 0;
		for (size_t i = 0; i < size; i++)
			bits |= static_cast<u32>(ram[address + i]) << (8 * i);
		s64 value = type == Type::S16 ? static_cast<s16>(bits) : static_cast<s64>(bits);
		for (const Transform& transform : transforms)
			value = transform.shift ? (value >> transform.operand) : (value & transform.operand);
		return value;
	}

	std::string Read::Format(const std::span<const u8> ram) const
	{
		const auto value = Evaluate(ram);
		if (!value)
			return "-";
		if (type == Type::F32)
		{
			// Nine significant digits read back to the same float.
			const u32 bits = static_cast<u32>(*value);
			float number;
			std::memcpy(&number, &bits, sizeof(number));
			return fmt::format("{:.9g}", number);
		}
		return fmt::format("{}", *value);
	}

	bool Comparison::Evaluate(const std::span<const u8> ram) const
	{
		const auto value = read.Evaluate(ram);
		if (!value)
			return false;
		switch (op)
		{
			case Operator::Equal:
				return *value == number;
			case Operator::NotEqual:
				return *value != number;
			case Operator::Less:
				return *value < number;
			case Operator::LessEqual:
				return *value <= number;
			case Operator::Greater:
				return *value > number;
			case Operator::GreaterEqual:
				return *value >= number;
		}
		return false;
	}

	namespace
	{
		class Parser
		{
		public:
			explicit Parser(std::string_view text)
				: m_text(text)
			{
			}
			std::optional<Program> ParseProgram()
			{
				Program result;
				bool capturing = false;
				bool updates = false;
				u64 update_count = 0;
				u64 last_at = 0;
				while (!AtEnd())
				{
					Statement statement{};
					std::string_view command = Word();
					if (command == "pad0" || command == "pad1")
					{
						statement.pad = command == "pad1" ? 1 : 0;
						command = Word();
						if (command != "hold" && command != "sticks")
							return Error("a pad prefix must be followed by hold or sticks");
					}
					if (command == "wait")
					{
						if (!ParseCondition(statement))
							return std::nullopt;
						statement.type = statement.on_change ? Statement::Type::WaitChanges : Statement::Type::Wait;
						if (Word() != "within" || !Number(statement.frames) || statement.frames == 0)
							return Error("expected 'within' and a positive frame count");
					}
					else if (command == "run")
					{
						statement.type = Statement::Type::Run;
						if (!Number(statement.frames))
							return std::nullopt;
					}
					else if (command == "hold")
					{
						statement.type = Statement::Type::Hold;
						if (!ParseHold(statement))
							return std::nullopt;
					}
					else if (command == "sticks")
					{
						statement.type = Statement::Type::Sticks;
						if (!ParseSticks(statement))
							return std::nullopt;
					}
					else if (command == "hook")
					{
						if (!result.empty())
							return Error("hook must be the script's first statement");
						statement.type = Statement::Type::Hook;
						if (!ParseHook(statement.hook))
							return std::nullopt;
					}
					else if (command == "updates")
					{
						if (result.empty() || result.front().type != Statement::Type::Hook)
							return Error("updates needs a hook as the script's first statement");
						if (updates)
							return Error("a script takes one updates statement");
						statement.type = Statement::Type::Updates;
						if (!ParseCondition(statement))
							return std::nullopt;
						if (Word() != "within" || !Number(statement.frames) || statement.frames == 0)
							return Error("expected 'within' and a positive frame count");
						if (Word() != "for" || !Number(statement.update_count) || statement.update_count == 0)
							return Error("expected 'for' and a positive update count");
						const size_t before_word = m_pos;
						if (Word() == "log")
						{
							if (!ParseLogTarget(statement))
								return std::nullopt;
						}
						else
						{
							m_pos = before_word;
						}
						updates = true;
						update_count = statement.update_count;
					}
					else if (command == "at")
					{
						if (!updates)
							return Error("at needs an updates statement before it");
						statement.type = Statement::Type::At;
						if (!Number(statement.update))
							return std::nullopt;
						if (statement.update >= update_count)
							return Error("at names an update past the updates statement's count");
						if (statement.update < last_at)
							return Error("at statements must not go back to an earlier update");
						last_at = statement.update;
						std::string_view action = Word();
						if (action == "pad0" || action == "pad1")
						{
							statement.pad = action == "pad1" ? 1 : 0;
							action = Word();
						}
						if (action == "hold")
						{
							statement.at_type = Statement::Type::Hold;
							if (!ParseHold(statement))
								return std::nullopt;
						}
						else if (action == "sticks")
						{
							statement.at_type = Statement::Type::Sticks;
							if (!ParseSticks(statement))
								return std::nullopt;
						}
						else
						{
							return Error("at must be followed by an update and hold or sticks");
						}
					}
					else if (command == "capture" || command == "load")
					{
						statement.type = command == "load" ? Statement::Type::Load : Statement::Type::Capture;
						if (command == "capture" && capturing)
							return Error("capture is already active");
						SkipSpace();
						const size_t begin = m_pos;
						while (m_pos < m_text.size() && m_text[m_pos] != ';')
							m_pos++;
						std::string_view path = m_text.substr(begin, m_pos - begin);
						while (!path.empty() && std::isspace(static_cast<unsigned char>(path.back())))
							path.remove_suffix(1);
						if (path.size() >= 2 && path.front() == '"' && path.back() == '"')
							path = path.substr(1, path.size() - 2);
						if (path.empty() || path.find('\0') != std::string_view::npos)
							return Error("expected a non-empty file path");
						if (command == "capture" && (path.size() <= 4 || path.substr(path.size() - 4) != ".mkv"))
							return Error("capture requires an .mkv path");
						statement.path = path;
						if (command == "capture")
							capturing = true;
					}
					else if (command == "stop")
					{
						statement.type = Statement::Type::Stop;
						if (!capturing)
							return Error("stop requires an active capture");
						capturing = false;
					}
					else if (command == "log")
					{
						if (!ParseLog(statement))
							return std::nullopt;
					}
					else
					{
						return Error("expected wait, load, run, hold, sticks, capture, stop, log, hook, updates, or at");
					}
					result.push_back(std::move(statement));
					if (!AtEnd() && !Take(";"))
						return Error("expected ';' between statements");
				}
				if (result.empty() || capturing)
					return Error(capturing ? "capture requires a final stop" : "script is empty");
				return result;
			}
			std::string GetError() const { return fmt::format("at byte {}: {}", m_pos + 1, m_error); }

			bool ParseMemoryLine(Read& address, std::vector<u8>& bytes)
			{
				if (!ParseAddress(address, 0))
					return false;
				if (m_pos == m_text.size() || !std::isspace(static_cast<unsigned char>(m_text[m_pos])))
				{
					Error("expected whitespace and hex bytes after address");
					return false;
				}
				SkipSpace();
				const size_t begin = m_pos;
				while (m_pos < m_text.size() && std::isxdigit(static_cast<unsigned char>(m_text[m_pos])))
					m_pos++;
				const size_t digits = m_pos - begin;
				if (digits == 0 || digits % 2 != 0 || !AtEnd())
				{
					Error("expected a non-empty, even number of hex digits");
					return false;
				}
				for (size_t i = 0; i < digits; i += 2)
				{
					unsigned byte;
					const char* end = m_text.data() + begin + i + 2;
					const auto parsed = std::from_chars(end - 2, end, byte, 16);
					if (parsed.ec != std::errc() || parsed.ptr != end)
					{
						Error("invalid hex byte");
						return false;
					}
					bytes.push_back(static_cast<u8>(byte));
				}
				return true;
			}

		private:
			std::nullopt_t Error(std::string_view reason)
			{
				m_error = reason;
				return std::nullopt;
			}
			bool AtStatementEnd()
			{
				return AtEnd() || m_text[m_pos] == ';';
			}
			// <read> <op> <number> [&& ...] [|| ...] | <read> changes
			bool ParseCondition(Statement& statement)
			{
				Read first_read;
				if (!ParseRead(first_read, 0))
					return false;
				const size_t before_word = m_pos;
				if (Word() == "changes")
				{
					statement.on_change = true;
					statement.change_read = std::move(first_read);
					return true;
				}
				m_pos = before_word;
				statement.condition.emplace_back();
				for (;;)
				{
					Comparison comparison{};
					comparison.read = std::move(first_read);
					if (!ParseOperator(comparison.op) || !SignedNumber(comparison.number))
						return false;
					statement.condition.back().push_back(std::move(comparison));
					if (Take("&&"))
					{
						first_read = Read{};
						if (!ParseRead(first_read, 0))
							return false;
						continue;
					}
					if (Take("||"))
					{
						statement.condition.emplace_back();
						first_read = Read{};
						if (!ParseRead(first_read, 0))
							return false;
						continue;
					}
					return true;
				}
			}
			bool ParseHold(Statement& statement)
			{
				// Bits use the DualShock wire order, with one meaning pressed here.
				static constexpr std::string_view names[] = {"select", "l3", "r3", "start", "up", "right", "down", "left",
					"l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};
				const std::string_view first = Word();
				if (first == "none")
					return true;
				std::string_view button = first;
				for (;;)
				{
					const auto found = std::find(std::begin(names), std::end(names), button);
					if (found == std::end(names))
					{
						Error("unknown button");
						return false;
					}
					statement.buttons |= static_cast<u16>(1u << (found - std::begin(names)));
					if (!Take("+"))
						return true;
					button = Word();
				}
			}
			bool ParseSticks(Statement& statement)
			{
				for (u8& axis : statement.sticks)
				{
					u64 value;
					if (!Number(value) || value > 255)
					{
						Error("sticks requires four axis values in 0..255 (right X/Y, left X/Y)");
						return false;
					}
					axis = static_cast<u8>(value);
				}
				return true;
			}
			bool Register(u32& index)
			{
				static constexpr std::string_view names[] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2",
					"t3", "t4", "t5", "t6", "t7", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp",
					"fp", "ra"};
				std::string_view name = Word();
				if (name == "s8")
					name = "fp";
				const auto found = std::find(std::begin(names), std::end(names), name);
				if (found == std::end(names))
				{
					Error("expected an EE register name such as sp or v0");
					return false;
				}
				index = static_cast<u32>(found - std::begin(names));
				return true;
			}
			bool Word32(u32& value, std::string_view what)
			{
				u64 number;
				if (!Number(number))
					return false;
				if (number > std::numeric_limits<u32>::max())
				{
					Error(fmt::format("{} must fit in 32 bits", what));
					return false;
				}
				value = static_cast<u32>(number);
				return true;
			}
			// hook <pc> <word> counter <read> record [<register>+<offset>] port <offset> packet <offset> nonzero <register>
			bool ParseHook(Hook& hook)
			{
				if (!Word32(hook.pc, "the hook PC") || !Word32(hook.word, "the hook's instruction word"))
					return false;
				if (hook.pc % 4 != 0)
				{
					Error("the hook PC must be a multiple of 4");
					return false;
				}
				if (Word() != "counter")
				{
					Error("expected 'counter' and the update counter's read");
					return false;
				}
				if (!ParseRead(hook.counter, 0))
					return false;
				if (Word() != "record" || !Take("["))
				{
					Error("expected 'record' and [<register>+<offset>]");
					return false;
				}
				if (!Register(hook.record_register))
					return false;
				if (!Take("+") || !Word32(hook.record_offset, "the record offset") || !Take("]"))
				{
					Error("expected 'record' and [<register>+<offset>]");
					return false;
				}
				if (Word() != "port" || !Word32(hook.port_offset, "the port offset"))
				{
					Error("expected 'port' and the record's port byte offset");
					return false;
				}
				if (Word() != "packet" || !Word32(hook.packet_offset, "the packet offset"))
				{
					Error("expected 'packet' and the record's packet offset");
					return false;
				}
				if (Word() != "nonzero")
				{
					Error("expected 'nonzero' and the register that is zero when no packet was copied");
					return false;
				}
				return Register(hook.nonzero_register);
			}
			// log stop | log <path> <read> [<read> ...]; a path containing spaces is written in double quotes.
			bool ParseLog(Statement& statement)
			{
				const size_t before_word = m_pos;
				if (Word() == "stop" && AtStatementEnd())
				{
					statement.type = Statement::Type::LogStop;
					return true;
				}
				m_pos = before_word;
				statement.type = Statement::Type::Log;
				return ParseLogTarget(statement);
			}
			bool ParseLogTarget(Statement& statement)
			{
				SkipSpace();
				std::string_view path;
				if (m_pos < m_text.size() && m_text[m_pos] == '"')
				{
					const size_t close = m_text.find('"', m_pos + 1);
					if (close == std::string_view::npos)
					{
						Error("log path is missing its closing quote");
						return false;
					}
					path = m_text.substr(m_pos + 1, close - m_pos - 1);
					m_pos = close + 1;
				}
				else
				{
					const size_t begin = m_pos;
					while (m_pos < m_text.size() && m_text[m_pos] != ';' &&
						   !std::isspace(static_cast<unsigned char>(m_text[m_pos])))
					{
						m_pos++;
					}
					path = m_text.substr(begin, m_pos - begin);
				}
				if (path.empty() || path.find('\0') != std::string_view::npos)
				{
					Error("expected a non-empty log path");
					return false;
				}
				statement.path = path;
				while (!AtStatementEnd())
				{
					Read read;
					if (!ParseRead(read, 0, true))
						return false;
					statement.log_reads.push_back(std::move(read));
				}
				if (statement.log_reads.empty())
				{
					Error("log needs at least one read after its path");
					return false;
				}
				return true;
			}
			void SkipSpace()
			{
				while (m_pos < m_text.size() && std::isspace(static_cast<unsigned char>(m_text[m_pos])))
					m_pos++;
			}
			bool AtEnd()
			{
				SkipSpace();
				return m_pos == m_text.size();
			}
			bool Take(std::string_view token)
			{
				SkipSpace();
				if (m_text.substr(m_pos, token.size()) != token)
					return false;
				m_pos += token.size();
				return true;
			}
			std::string_view Word()
			{
				SkipSpace();
				const size_t begin = m_pos;
				while (m_pos < m_text.size() && std::isalnum(static_cast<unsigned char>(m_text[m_pos])))
					m_pos++;
				return m_text.substr(begin, m_pos - begin);
			}
			bool Number(u64& value)
			{
				SkipSpace();
				int base = Take("0x") ? 16 : 10;
				const char* begin = m_text.data() + m_pos;
				const auto parsed = std::from_chars(begin, m_text.data() + m_text.size(), value, base);
				if (parsed.ec != std::errc() || value > static_cast<u64>(std::numeric_limits<s64>::max()))
				{
					Error("invalid or overflowing number");
					return false;
				}
				m_pos += parsed.ptr - begin;
				return true;
			}
			bool SignedNumber(s64& value)
			{
				const bool negative = Take("-");
				u64 number;
				if (!Number(number))
					return false;
				value = negative ? -static_cast<s64>(number) : static_cast<s64>(number);
				return true;
			}
			bool ParseRead(Read& read, unsigned depth, bool allow_float = false)
			{
				if (depth >= 64)
				{
					Error("pointer nesting exceeds 64 reads");
					return false;
				}
				if (Take("sh"))
					read.type = Read::Type::S16;
				else if (Take("h"))
					read.type = Read::Type::U16;
				else if (Take("b"))
					read.type = Read::Type::U8;
				else if (Take("f"))
				{
					if (!allow_float)
					{
						Error("f[] reads are only for log values");
						return false;
					}
					read.type = Read::Type::F32;
				}
				if (!Take("["))
				{
					Error("expected a memory read");
					return false;
				}
				if (!ParseAddress(read, depth))
					return false;
				if (!Take("]"))
				{
					Error("invalid address or missing ']'");
					return false;
				}
				bool shifted = false, masked = false;
				for (;;)
				{
					const size_t before_space = m_pos;
					bool shift;
					if (Take(">>"))
						shift = true;
					else if (m_text.substr(m_pos, 2) != "&&" && Take("&"))
						shift = false;
					else
					{
						m_pos = before_space;
						break;
					}
					u64 operand;
					if (!Number(operand))
						return false;
					if (read.type == Read::Type::F32)
					{
						Error("f[] reads take no shift or mask");
						return false;
					}
					if ((shift && (shifted || operand > 31)) || (!shift && (masked || operand > std::numeric_limits<u32>::max())))
					{
						Error("invalid or repeated shift/mask");
						return false;
					}
					(shift ? shifted : masked) = true;
					read.transforms.push_back({shift, static_cast<u32>(operand)});
				}
				return true;
			}
			bool ParseAddress(Read& read, unsigned depth)
			{
				SkipSpace();
				if (m_pos < m_text.size() && (m_text[m_pos] == '[' || m_text[m_pos] == 'h' || m_text[m_pos] == 's' ||
												 m_text[m_pos] == 'b' || m_text[m_pos] == 'f'))
				{
					read.pointer = std::make_unique<Read>();
					if (!ParseRead(*read.pointer, depth + 1))
						return false;
				}
				else if (!Number(read.offset))
				{
					return false;
				}
				for (;;)
				{
					const size_t before_space = m_pos;
					if (!Take("+"))
					{
						m_pos = before_space;
						break;
					}
					u64 offset;
					if (!Number(offset))
						return false;
					if (offset > std::numeric_limits<u32>::max() || read.offset > std::numeric_limits<u32>::max() - offset)
					{
						Error("address offset overflows EE address space");
						return false;
					}
					read.offset += offset;
				}
				if (read.offset > std::numeric_limits<u32>::max())
				{
					Error("address overflows EE address space");
					return false;
				}
				return true;
			}
			bool ParseOperator(Comparison::Operator& op)
			{
				static constexpr std::string_view tokens[] = {"==", "!=", "<=", ">=", "<", ">"};
				static constexpr Comparison::Operator ops[] = {Comparison::Operator::Equal, Comparison::Operator::NotEqual,
					Comparison::Operator::LessEqual, Comparison::Operator::GreaterEqual, Comparison::Operator::Less, Comparison::Operator::Greater};
				for (size_t i = 0; i < std::size(tokens); i++)
				{
					if (Take(tokens[i]))
					{
						op = ops[i];
						return true;
					}
				}
				Error("expected a comparison operator");
				return false;
			}
			std::string_view m_text;
			size_t m_pos = 0;
			std::string m_error;
		};

		bool LoadMemory(const std::string& path, std::span<u8> ram, std::string* error)
		{
			const auto text = FileSystem::ReadFileToString(path.c_str());
			if (!text)
			{
				*error = fmt::format("could not read load file '{}'", path);
				return false;
			}
			struct Write
			{
				u64 address;
				std::vector<u8> bytes;
			};
			std::vector<Write> writes;
			std::string_view remaining(*text);
			for (size_t line_number = 1; !remaining.empty(); line_number++)
			{
				const size_t newline = remaining.find('\n');
				const std::string_view line = remaining.substr(0, newline);
				remaining.remove_prefix(newline == std::string_view::npos ? remaining.size() : newline + 1);
				if (std::ranges::all_of(line, [](unsigned char ch) { return std::isspace(ch); }))
					continue;
				Parser parser(line);
				Read destination;
				Write write{};
				std::string reason;
				if (!parser.ParseMemoryLine(destination, write.bytes))
					reason = parser.GetError();
				else if (const auto address = destination.ResolveAddress(ram); !address)
					reason = "address pointer read failed (null, overflowing, or outside EE RAM)";
				else if (*address > ram.size() || write.bytes.size() > ram.size() - *address)
					reason = "write would leave exposed EE RAM";
				else
					write.address = *address;
				if (!reason.empty())
				{
					*error = fmt::format("load file '{}', line {}: {}", path, line_number, reason);
					return false;
				}
				writes.push_back(std::move(write));
			}
			// Resolve every pointer against the original RAM before applying any writes.
			// Cross-build replay determinism needs proper testing with actual game takes.
			for (const Write& write : writes)
				std::copy(write.bytes.begin(), write.bytes.end(), ram.begin() + write.address);
			return true;
		}
	} // namespace

	std::optional<Program> Parse(std::string_view text, std::string* error)
	{
		Parser parser(text);
		auto result = parser.ParseProgram();
		if (error)
			*error = result ? std::string() : parser.GetError();
		return result;
	}

	Runner::Runner(Program program)
		: m_program(std::move(program))
	{
		for (size_t i = 0; i < m_program.size(); i++)
		{
			if (m_program[i].type == Statement::Type::Hook)
				m_hook = i;
			else if (m_program[i].type == Statement::Type::Updates)
				m_updates = i;
			else if (m_program[i].type == Statement::Type::At)
				m_ats.push_back(i);
		}
	}

	bool Runner::Fail(std::string_view reason)
	{
		m_error = fmt::format("statement {}, frame {}: {}", m_statement + 1, m_frame, reason);
		m_log.reset();
		m_log_reads = nullptr;
		m_update_log.reset();
		return false;
	}

	bool Runner::StartsUpdates(std::span<const u8> ram) const
	{
		const Statement& updates = m_program[*m_updates];
		if (updates.on_change)
		{
			const auto value = updates.change_read.Evaluate(ram);
			return m_update_initial && value && *value != *m_update_initial;
		}
		return std::ranges::any_of(updates.condition, [ram](const auto& group) {
			return std::ranges::all_of(group, [ram](const Comparison& comparison) { return comparison.Evaluate(ram); });
		});
	}

	void Runner::ApplyAts()
	{
		for (; m_next_at < m_ats.size() && m_program[m_ats[m_next_at]].update <= m_update; m_next_at++)
		{
			const Statement& at = m_program[m_ats[m_next_at]];
			if (at.at_type == Statement::Type::Hold)
				m_buttons[at.pad] = at.buttons;
			else
				m_sticks[at.pad] = at.sticks;
		}
	}

	void Runner::WritePacket(std::span<u8> ram, u32 packet, u32 port) const
	{
		// Buttons are active-low, as the pad sends them; a held button's pressure is full.
		const u16 buttons = m_buttons[port];
		ram[packet + 2] = static_cast<u8>(~buttons);
		ram[packet + 3] = static_cast<u8>(~(buttons >> 8));
		std::copy(m_sticks[port].begin(), m_sticks[port].end(), ram.begin() + packet + 4);
		for (size_t i = 0; i < std::size(PRESSURE_BITS); i++)
			ram[packet + 8 + i] = (buttons & (1u << PRESSURE_BITS[i])) ? 0xFF : 0;
	}

	void Runner::OnHook(std::span<u8> ram, std::span<const u32, 32> registers)
	{
		if (!m_hook || !m_error.empty() || (m_update_phase != UpdatePhase::Armed && m_update_phase != UpdatePhase::Running))
			return;
		const Hook& hook = m_program[*m_hook].hook;
		const auto read_word = [ram](u64 address) -> std::optional<u32> {
			if (address > ram.size() || ram.size() - address < 4)
				return std::nullopt;
			return static_cast<u32>(ram[address]) | (static_cast<u32>(ram[address + 1]) << 8) |
			       (static_cast<u32>(ram[address + 2]) << 16) | (static_cast<u32>(ram[address + 3]) << 24);
		};
		// Boot code or another overlay may run at the hook's address.
		if (read_word(hook.pc) != hook.word)
			return;
		m_hook_matched = true;

		const auto record = read_word(static_cast<u64>(registers[hook.record_register]) + hook.record_offset);
		const u64 port_address = record ? static_cast<u64>(*record) + hook.port_offset : 0;
		const u64 packet = record ? static_cast<u64>(*record) + hook.packet_offset : 0;
		const bool record_valid = record && *record != 0 && port_address < ram.size() && packet <= ram.size() &&
		                          ram.size() - packet >= 8 + std::size(PRESSURE_BITS);
		const auto counter = hook.counter.Evaluate(ram);
		const bool first_fire = record_valid && ram[port_address] == 0;

		if (m_update_phase == UpdatePhase::Armed)
		{
			// An update starts with its first pad, port 0.
			if (!record_valid || ram[port_address] != 0 || !counter || !StartsUpdates(ram))
				return;
			m_update_phase = UpdatePhase::Running;
			m_update = 0;
			m_last_counter = *counter;
		}
		else
		{
			if (!counter)
			{
				Fail(fmt::format("update {}: the update counter could not be read", m_update));
				return;
			}
			if (m_rebase_counter)
			{
				// After a load, port 0's next run starts the next update at whatever counter it finds.
				if (first_fire)
				{
					m_rebase_counter = false;
					m_update++;
					m_last_counter = *counter;
				}
			}
			else if (*counter == m_last_counter + 1)
			{
				m_update++;
				m_last_counter = *counter;
			}
			else if (*counter != m_last_counter)
			{
				Fail(fmt::format("update {}: the update counter went from {} to {}, skipping or repeating updates",
					m_update, m_last_counter, *counter));
				return;
			}
		}
		m_frames_since_fire = 0;

		if (m_update >= m_program[*m_updates].update_count)
		{
			m_update_phase = UpdatePhase::Done;
			m_update_log.reset();
			return;
		}
		if (registers[hook.nonzero_register] == 0)
		{
			Fail(fmt::format("update {}: the game copied no pad packet, so it reads no input this update", m_update));
			return;
		}
		if (!record_valid)
		{
			Fail(fmt::format("update {}: the pad record could not be read", m_update));
			return;
		}
		const u8 port = ram[port_address];
		if (port >= NUM_PADS)
		{
			Fail(fmt::format("update {}: the pad record's port is {}, not 0 or 1", m_update, port));
			return;
		}
		if (first_fire)
		{
			ApplyAts();
			if (m_update_log)
			{
				std::string line = fmt::format("{}", m_update);
				for (const Read& read : m_program[*m_updates].log_reads)
				{
					line += '\t';
					line += read.Format(ram);
				}
				line += '\n';
				std::fwrite(line.data(), 1, line.size(), m_update_log.get());
			}
		}
		WritePacket(ram, static_cast<u32>(packet), port);
	}

	bool Runner::Execute(std::span<u8> ram, const CaptureAction& capture, const StopAction& stop)
	{
		while (m_statement < m_program.size())
		{
			const Statement& statement = m_program[m_statement];
			switch (statement.type)
			{
				case Statement::Type::Wait:
					return true;
				case Statement::Type::WaitChanges:
					m_initial_value = statement.change_read.Evaluate(ram);
					return true;
				case Statement::Type::Load:
				{
					std::string error;
					if (!LoadMemory(statement.path, ram, &error))
						return Fail(error);
					// A loaded state may set the update counter: the next update continues from what it finds.
					if (m_update_phase == UpdatePhase::Running)
						m_rebase_counter = true;
					break;
				}
				case Statement::Type::Run:
					if (statement.frames != 0)
						return true;
					break;
				case Statement::Type::Hold:
					m_buttons[statement.pad] = statement.buttons;
					break;
				case Statement::Type::Sticks:
					m_sticks[statement.pad] = statement.sticks;
					break;
				case Statement::Type::Capture:
					if (!capture(statement.path))
						return Fail("could not start capture");
					m_capturing = true;
					break;
				case Statement::Type::Stop:
					if (!stop())
						return Fail("could not finalize capture");
					m_capturing = false;
					break;
				case Statement::Type::Log:
				{
					// A new log closes the previous one; its first line comes at the end of the next interval.
					m_log.reset();
					m_log = FileSystem::OpenManagedCFile(statement.path.c_str(), "wb");
					if (!m_log)
						return Fail(fmt::format("could not open log file '{}'", statement.path));
					m_log_reads = &statement.log_reads;
					m_log_frame = 0;
					break;
				}
				case Statement::Type::LogStop:
					m_log.reset();
					m_log_reads = nullptr;
					break;
				case Statement::Type::Hook:
				case Statement::Type::At:
					// The hook is installed before boot and at statements run at the hook.
					break;
				case Statement::Type::Updates:
					if (m_update_phase != UpdatePhase::Idle)
						break;
					if (!statement.path.empty())
					{
						m_update_log = FileSystem::OpenManagedCFile(statement.path.c_str(), "wb");
						if (!m_update_log)
							return Fail(fmt::format("could not open log file '{}'", statement.path));
					}
					m_update_initial = statement.on_change ? statement.change_read.Evaluate(ram) : std::nullopt;
					m_update_phase = UpdatePhase::Armed;
					m_hook_matched = false;
					m_frames_since_fire = 0;
					return true;
			}
			m_statement++;
		}
		// The script's end closes its log.
		m_log.reset();
		m_log_reads = nullptr;
		return true;
	}

	void Runner::WriteLogLine(std::span<const u8> ram)
	{
		std::string line = fmt::format("{}", m_log_frame++);
		for (const Read& read : *m_log_reads)
		{
			line += '\t';
			line += read.Format(ram);
		}
		line += '\n';
		std::fwrite(line.data(), 1, line.size(), m_log.get());
	}

	bool Runner::Start(std::span<u8> ram, const CaptureAction& capture, const StopAction& stop)
	{
		return Execute(ram, capture, stop);
	}

	bool Runner::EndFrame(std::span<u8> ram, const CaptureAction& capture, const StopAction& stop)
	{
		if (!m_error.empty())
			return false;
		if (IsComplete())
			return true;
		m_frame++;
		if (m_update_phase == UpdatePhase::Running && ++m_frames_since_fire > m_program[*m_updates].frames)
			return Fail(fmt::format("update {}: the pad-read hook has not fired for {} frames", m_update, m_frames_since_fire));
		if (m_statement == m_program.size())
			return true; // Only the update-keyed part is still running.
		m_elapsed++;
		if (m_log)
			WriteLogLine(ram);
		const Statement& statement = m_program[m_statement];
		if (statement.type == Statement::Type::Updates)
		{
			if (m_update_phase == UpdatePhase::Armed)
			{
				if (m_elapsed < statement.frames)
					return true;
				return Fail(m_hook_matched ?
				                fmt::format("the updates statement's start did not hold at the pad-read hook within {} frames", statement.frames) :
				                fmt::format("the pad-read hook never ran over its instruction word within {} frames", statement.frames));
			}
		}
		else if (statement.type == Statement::Type::Wait)
		{
			const bool satisfied = std::ranges::any_of(statement.condition, [ram](const auto& group) {
				return std::ranges::all_of(group, [ram](const Comparison& comparison) { return comparison.Evaluate(ram); });
			});
			if (!satisfied)
				return m_elapsed < statement.frames || Fail("wait timed out");
		}
		else if (statement.type == Statement::Type::WaitChanges)
		{
			const auto value = statement.change_read.Evaluate(ram);
			if (!m_initial_value || !value || *value == *m_initial_value)
				return m_elapsed < statement.frames || Fail("wait for change timed out");
		}
		else if (m_elapsed < statement.frames)
		{
			return true;
		}
		m_statement++;
		m_elapsed = 0;
		return Execute(ram, capture, stop);
	}
} // namespace CaptureScript
