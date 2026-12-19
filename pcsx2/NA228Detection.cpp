// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "NA228Detection.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <optional>
#include <string_view>

namespace NA228Detection
{
	static constexpr uint32_t PHYSICAL_MASK = 0x1fffffff;

	// Slot 2 of the ELF's PRG loader destination table. An NA228 build stores 228.BIN's load address there;
	// retail NA2 has zero.
	static constexpr uint32_t PAYLOAD_ADDRESS_SLOT = 0x006029c8;

	// 228.BIN's header word the mod takes the launch language from, and the players' names after it.
	static constexpr uint32_t LAUNCH_LANGUAGE_OFFSET = 0x2c;
	static constexpr uint32_t PLAYER_NAMES_OFFSET = 0x30;
	static constexpr uint32_t APP_MODE_OFFSET = 0x54;
	static constexpr uint32_t LAUNCH_CONTROLS_OFFSET = 0x58;
	static constexpr uint32_t LIVE_CONTROLS_OFFSET = 0x70;
	static constexpr uint32_t ONLINE_MODE_OFFSET = 0x88;
	static_assert(PLAYER_NAMES_OFFSET + PLAYER_NAMES_SIZE == APP_MODE_OFFSET);
	static_assert(APP_MODE_OFFSET + 4 == LAUNCH_CONTROLS_OFFSET);
	static_assert(LAUNCH_CONTROLS_OFFSET + CONTROL_PAIR_SIZE == LIVE_CONTROLS_OFFSET);
	static_assert(LIVE_CONTROLS_OFFSET + CONTROL_PAIR_SIZE == ONLINE_MODE_OFFSET);

	static std::atomic<uint32_t> s_launch_language{0};
	// Set from the command line before the game starts (and updated on offline Restart on the CPU thread).
	static std::optional<PlayerNames> s_launch_player_names;
	static std::optional<ControlScheme> s_launch_controls;

	static bool Read32(std::span<const uint8_t> ram, uint32_t address, uint32_t& value)
	{
		const uint32_t physical = address & PHYSICAL_MASK;
		if (physical > ram.size() || ram.size() - physical < 4)
			return false;

		// Live EE memory can change between reads. Volatile keeps each load explicit;
		// it does not turn the reads into a synchronized guest snapshot.
		const volatile uint8_t* bytes = ram.data() + physical;
		value = uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
		return true;
	}

	// 228.BIN's header, as a physical address, once a running NA228 build has loaded it.
	static std::optional<uint32_t> HeaderBase(std::span<const uint8_t> ram)
	{
		ram = ram.first(std::min<size_t>(ram.size(), EE_RAM_SIZE));

		uint32_t base, magic, load_address, name_start, name_end;
		if (!Read32(ram, PAYLOAD_ADDRESS_SLOT, base) || base == 0)
			return std::nullopt;

		// 228.BIN's header: magic, its own load address at +8, and "228.bin" at +0x20.
		base &= PHYSICAL_MASK;
		if (Read32(ram, base, magic) && magic == 0x336f574d &&
			Read32(ram, base + 0x08, load_address) && (load_address & PHYSICAL_MASK) == base &&
			Read32(ram, base + 0x20, name_start) && name_start == 0x2e383232 &&
			Read32(ram, base + 0x24, name_end) && name_end == 0x006e6962)
		{
			return base;
		}
		return std::nullopt;
	}

	bool Detect(std::span<const uint8_t> ram)
	{
		return HeaderBase(ram).has_value();
	}

	void SetLaunchLanguage(uint32_t word)
	{
		s_launch_language.store(word, std::memory_order_relaxed);
	}

	void SetLaunchPlayerNames(const std::optional<PlayerNames>& names)
	{
		s_launch_player_names = names;
	}

	void ApplyLaunchOptions(std::span<uint8_t> ram)
	{
		const uint32_t word = s_launch_language.load(std::memory_order_relaxed);
		if (word != 0)
		{
			const std::optional<uint32_t> base = HeaderBase(ram);
			uint32_t current;
			if (base.has_value() && Read32(ram, *base + LAUNCH_LANGUAGE_OFFSET, current) && current != word)
				std::memcpy(ram.data() + *base + LAUNCH_LANGUAGE_OFFSET, &word, sizeof(word));
		}
		if (s_launch_player_names.has_value())
			WritePlayerNames(ram, *s_launch_player_names);
		if (s_launch_controls.has_value())
		{
			ControlPair pair{};
			const ControlSlot p1 = MakeControlSlot(s_launch_controls);
			std::memcpy(pair.data(), p1.data(), p1.size());
			WriteLaunchControls(ram, pair);
		}
	}

	// Whether the game's font draws this character, which Latin-1 holds as the same number.
	static bool DrawsNameCharacter(char32_t c)
	{
		static constexpr std::u32string_view LATIN = U"ÀÁÂÃÇÉÊÍÓÔÕÚÜàáâãçéêíóôõúü";
		return (c >= 0x20 && c <= 0x7e) || LATIN.find(c) != std::u32string_view::npos;
	}

	static void MakePlayerName(std::string_view utf8, uint8_t* out)
	{
		size_t length = 0;
		for (size_t i = 0; i < utf8.size() && length < PLAYER_NAME_SIZE - 1;)
		{
			const uint8_t lead = static_cast<uint8_t>(utf8[i]);
			const size_t extra = lead < 0x80 ? 0 : (lead & 0xe0) == 0xc0 ? 1 : (lead & 0xf0) == 0xe0 ? 2 : (lead & 0xf8) == 0xf0 ? 3 : 0;
			char32_t c = extra == 0 ? lead : (lead & (0x3f >> extra));
			bool valid = lead < 0x80 || extra != 0;
			for (size_t k = 1; k <= extra; k++)
			{
				if (i + k >= utf8.size() || (static_cast<uint8_t>(utf8[i + k]) & 0xc0) != 0x80)
				{
					valid = false;
					break;
				}
				c = (c << 6) | (static_cast<uint8_t>(utf8[i + k]) & 0x3f);
			}
			i += valid ? extra + 1 : 1;
			if (valid && DrawsNameCharacter(c))
				out[length++] = static_cast<uint8_t>(c);
		}
	}

	PlayerNames MakePlayerNames(std::string_view player1, std::string_view player2)
	{
		PlayerNames names{};
		MakePlayerName(player1, names.data());
		MakePlayerName(player2, names.data() + PLAYER_NAME_SIZE);
		return names;
	}

	static uint8_t* WriteField(std::span<uint8_t> ram, uint32_t offset, std::span<const uint8_t> bytes)
	{
		const std::optional<uint32_t> base = HeaderBase(ram);
		if (!base.has_value() || *base + offset + bytes.size() > std::min<size_t>(ram.size(), EE_RAM_SIZE))
			return nullptr;
		uint8_t* const field = ram.data() + *base + offset;
		if (std::memcmp(field, bytes.data(), bytes.size()) == 0)
			return nullptr;
		std::memcpy(field, bytes.data(), bytes.size());
		return field;
	}

	static uint8_t* WriteMode(std::span<uint8_t> ram, uint32_t offset, bool enabled)
	{
		const std::array<uint8_t, 4> word{static_cast<uint8_t>(enabled), 0, 0, 0};
		return WriteField(ram, offset, word);
	}

	uint8_t* WriteAppMode(std::span<uint8_t> ram, bool app_mode)
	{
		return WriteMode(ram, APP_MODE_OFFSET, app_mode);
	}

	uint8_t* WriteOnlineMode(std::span<uint8_t> ram, bool online_mode)
	{
		return WriteMode(ram, ONLINE_MODE_OFFSET, online_mode);
	}

	uint8_t* WritePlayerNames(std::span<uint8_t> ram, const PlayerNames& names)
	{
		return WriteField(ram, PLAYER_NAMES_OFFSET, names);
	}

	bool IsValidControlScheme(const ControlScheme& scheme)
	{
		uint16_t seen = 0;
		for (const uint8_t action : scheme.buttons)
		{
			if (action > 11 || action == 5)
				return false;
			if (action != 0)
			{
				const uint16_t bit = static_cast<uint16_t>(1u << action);
				if ((seen & bit) != 0)
					return false;
				seen |= bit;
			}
		}
		return true;
	}

	ControlSlot MakeControlSlot(const std::optional<ControlScheme>& scheme)
	{
		ControlSlot slot{};
		if (!scheme.has_value() || !IsValidControlScheme(*scheme))
			return slot;
		slot[0] = 1;
		std::memcpy(slot.data() + 1, scheme->buttons.data(), scheme->buttons.size());
		slot[11] = scheme->vibration ? 1 : 0;
		return slot;
	}

	ControlSlot SanitizeControlSlot(std::span<const uint8_t> slot)
	{
		ControlSlot clean{};
		if (slot.size() != CONTROL_SLOT_SIZE || slot[0] != 1 || slot[11] > 1)
			return clean;
		ControlScheme scheme{};
		std::memcpy(scheme.buttons.data(), slot.data() + 1, scheme.buttons.size());
		scheme.vibration = (slot[11] != 0);
		if (!IsValidControlScheme(scheme))
			return clean;
		clean[0] = 1;
		std::memcpy(clean.data() + 1, scheme.buttons.data(), scheme.buttons.size());
		clean[11] = slot[11];
		return clean;
	}

	std::optional<ControlScheme> ParseControlScheme(std::string_view csv)
	{
		constexpr size_t FIELD_COUNT = CONTROL_BUTTON_COUNT + 1;
		ControlScheme scheme{};
		size_t pos = 0;
		for (size_t i = 0; i < FIELD_COUNT; i++)
		{
			const size_t comma = csv.find(',', pos);
			if (i + 1 < FIELD_COUNT)
			{
				if (comma == std::string_view::npos)
					return std::nullopt;
			}
			else if (comma != std::string_view::npos)
			{
				return std::nullopt;
			}

			const std::string_view token =
				comma == std::string_view::npos ? csv.substr(pos) : csv.substr(pos, comma - pos);
			if (token.empty() || token.size() > 2)
				return std::nullopt;

			uint32_t value = 0;
			for (const char ch : token)
			{
				if (ch < '0' || ch > '9')
					return std::nullopt;
				value = value * 10 + static_cast<uint32_t>(ch - '0');
			}
			if (i < CONTROL_BUTTON_COUNT)
			{
				if (value > 11)
					return std::nullopt;
				scheme.buttons[i] = static_cast<uint8_t>(value);
			}
			else
			{
				if (value > 1)
					return std::nullopt;
				scheme.vibration = (value != 0);
			}
			pos = comma + 1;
		}
		return IsValidControlScheme(scheme) ? std::optional<ControlScheme>(scheme) : std::nullopt;
	}

	std::string FormatControlScheme(const ControlScheme& scheme)
	{
		std::string result;
		result.reserve(28);
		for (size_t i = 0; i < scheme.buttons.size(); i++)
		{
			if (i > 0)
				result.push_back(',');
			result += std::to_string(scheme.buttons[i]);
		}
		result.push_back(',');
		result.push_back(scheme.vibration ? '1' : '0');
		return result;
	}

	void SetLaunchControls(const std::optional<ControlScheme>& scheme)
	{
		if (scheme.has_value() && IsValidControlScheme(*scheme))
			s_launch_controls = *scheme;
		else
			s_launch_controls.reset();
	}

	uint8_t* WriteLaunchControls(std::span<uint8_t> ram, const ControlPair& controls)
	{
		return WriteField(ram, LAUNCH_CONTROLS_OFFSET, controls);
	}

	bool ReadLiveControls(std::span<const uint8_t> ram, size_t side, ControlScheme& out_scheme, bool& out_edited)
	{
		if (side > 1)
			return false;
		const std::optional<uint32_t> base = HeaderBase(ram);
		const uint32_t offset = LIVE_CONTROLS_OFFSET + static_cast<uint32_t>(side * CONTROL_SLOT_SIZE);
		if (!base.has_value() || *base + offset + CONTROL_SLOT_SIZE > std::min<size_t>(ram.size(), EE_RAM_SIZE))
			return false;

		ControlSlot slot{};
		const volatile uint8_t* bytes = ram.data() + *base + offset;
		for (size_t i = 0; i < CONTROL_SLOT_SIZE; i++)
			slot[i] = bytes[i];

		if ((slot[0] != 1 && slot[0] != 2) || slot[11] > 1)
			return false;

		ControlScheme scheme{};
		std::memcpy(scheme.buttons.data(), slot.data() + 1, scheme.buttons.size());
		scheme.vibration = (slot[11] != 0);
		if (!IsValidControlScheme(scheme))
			return false;

		out_scheme = scheme;
		out_edited = (slot[0] == 2);
		return true;
	}

	void ClearLiveControlsEdited(std::span<uint8_t> ram)
	{
		const std::optional<uint32_t> base = HeaderBase(ram);
		if (!base.has_value() || *base + LIVE_CONTROLS_OFFSET + CONTROL_PAIR_SIZE > std::min<size_t>(ram.size(), EE_RAM_SIZE))
			return;

		for (size_t side = 0; side < 2; side++)
		{
			uint8_t& flag = ram[*base + LIVE_CONTROLS_OFFSET + side * CONTROL_SLOT_SIZE];
			if (flag == 2)
				flag = 1;
		}
	}
} // namespace NA228Detection
