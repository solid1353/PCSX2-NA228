// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace NA228Detection
{
	inline constexpr uint32_t EE_RAM_SIZE = 32 * 1024 * 1024;

	// Whether a running NA228 build has loaded its 228.BIN payload.
	// The span must refer directly to EE RAM and remain valid throughout the call.
	// Callers must check VM lifetime before supplying live memory. No guest accessors are used.
	bool Detect(std::span<const uint8_t> ram);

	// The language the NA2.28 app starts the game in, -na228-language: 228.BIN's header word at +0x2C as the mod reads
	// it, the language's folder code in its 4 bytes, "EN\0\0" or "PT\0\0", or zero for none. The mod takes it once
	// Continue's silent load is over, when no save holds a language, so the first-boot language screen never opens.
	void SetLaunchLanguage(uint32_t word);

	// The two players' names as the game draws them in place of the HUD's character names: 228.BIN's header from
	// +0x30, player 1's then player 2's, each up to 16 bytes and a NUL, zero-padded, then two zero bytes, so the field
	// is whole words. An empty name shows the character's.
	inline constexpr size_t PLAYER_NAME_SIZE = 17;
	inline constexpr size_t PLAYER_NAMES_SIZE = 36;
	using PlayerNames = std::array<uint8_t, PLAYER_NAMES_SIZE>;

	// The players' names a launch shows outside netplay, -na228-players, as MakePlayerNames makes them, or none. Set
	// before the game starts.
	void SetLaunchPlayerNames(const std::optional<PlayerNames>& names);

	// Writes the launch language and the launch players' names into 228.BIN's header once a running NA228 build has
	// loaded it, whenever they differ, as the game may read the whole file again. Nothing for a launch option not given.
	// Callers skip it in netplay, which writes its own names. Same span rules as Detect.
	void ApplyLaunchOptions(std::span<uint8_t> ram);

	// Both mode writers return the changed word for rollback tracking, or null if nothing was written.
	// The app-mode word is independent of the language. A standalone launch also clears an app state's word.
	uint8_t* WriteAppMode(std::span<uint8_t> ram, bool app_mode);

	// The online flag at +0x88 applies to live matches and their replays, independently of the launcher.
	uint8_t* WriteOnlineMode(std::span<uint8_t> ram, bool online_mode);

	// Both names, given in UTF-8, as the game's bytes: Latin-1, keeping only what the game's font draws, A to Z, a to z,
	// 0 to 9, space, the 32 ASCII punctuation marks and ÀÁÂÃÇÉÊÍÓÔÕÚÜ àáâãçéêíóôõúü, each cut to 16 bytes.
	PlayerNames MakePlayerNames(std::string_view player1, std::string_view player2);

	// Writes the names into 228.BIN's header once a running NA228 build has loaded it, whenever they differ. Same span
	// rules as Detect. Returns the changed field, or null when no write was needed.
	uint8_t* WritePlayerNames(std::span<uint8_t> ram, const PlayerNames& names);

	// In-game control schemes: 10 editable buttons per player (circle, triangle, square, cross, l1, r1, l2, r2, l3, r3),
	// action IDs 0..11 with 0 = none and 5 (practice_features) invalid on these buttons, and no duplicate non-zero IDs,
	// plus vibration (0 = off, 1 = on). Each player occupies a 12-byte 4-byte-aligned slot:
	// [flag, 10 action IDs, vibration]. Both sides form a 24-byte pair: P1 at [0..11], P2 at [12..23].
	// Launch controls live at +0x58; live controls written by the mod live at +0x70.
	inline constexpr size_t CONTROL_BUTTON_COUNT = 10;
	inline constexpr size_t CONTROL_SLOT_SIZE = 12;
	inline constexpr size_t CONTROL_PAIR_SIZE = 24;
	struct ControlScheme
	{
		std::array<uint8_t, CONTROL_BUTTON_COUNT> buttons{};
		bool vibration = false;

		bool operator==(const ControlScheme&) const = default;
	};
	using ControlSlot = std::array<uint8_t, CONTROL_SLOT_SIZE>;
	using ControlPair = std::array<uint8_t, CONTROL_PAIR_SIZE>;

	bool IsValidControlScheme(const ControlScheme& scheme);
	ControlSlot MakeControlSlot(const std::optional<ControlScheme>& scheme);
	ControlSlot SanitizeControlSlot(std::span<const uint8_t> slot);
	std::optional<ControlScheme> ParseControlScheme(std::string_view csv);
	std::string FormatControlScheme(const ControlScheme& scheme);

	// P1 launch controls for offline launches (-na228-controls), or none.
	void SetLaunchControls(const std::optional<ControlScheme>& scheme);

	// Writes the 24-byte P1+P2 launch control slots at +0x58 once 228.BIN is loaded, whenever they differ.
	// Returns the changed field, or null when no write was needed.
	uint8_t* WriteLaunchControls(std::span<uint8_t> ram, const ControlPair& controls);

	// Reads live controls for `side` (0 = P1, 1 = P2) from +0x70. Returns true when 228.BIN is loaded, flag is 1
	// (initialized) or 2 (edited in-game), and the 10 action IDs are valid.
	bool ReadLiveControls(std::span<const uint8_t> ram, size_t side, ControlScheme& out_scheme, bool& out_edited);

	// For both sides at +0x70, downgrades flag 2 (edited) to 1 (initialized) so loading an old savestate cannot
	// overwrite the app's saved controls on exit.
	void ClearLiveControlsEdited(std::span<uint8_t> ram);
} // namespace NA228Detection
