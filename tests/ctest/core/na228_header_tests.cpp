// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "NA228Detection.h"

#include <gtest/gtest.h>

#include <cstring>
#include <vector>

namespace
{
	constexpr uint32_t SLOT = 0x006029c8;
	constexpr uint32_t BASE = 0x008dd080;
	constexpr uint32_t EN = 'E' | ('N' << 8);
	constexpr uint32_t PT = 'P' | ('T' << 8);

	void Put32(std::vector<uint8_t>& ram, uint32_t address, uint32_t value) { std::memcpy(ram.data() + address, &value, 4); }
	uint32_t Get32(const std::vector<uint8_t>& ram, uint32_t address)
	{
		uint32_t value;
		std::memcpy(&value, ram.data() + address, 4);
		return value;
	}

	// EE RAM as a running NA228 build has it once 228.BIN is loaded.
	std::vector<uint8_t> LoadedRam()
	{
		std::vector<uint8_t> ram(NA228Detection::EE_RAM_SIZE);
		Put32(ram, SLOT, BASE);
		Put32(ram, BASE, 0x336f574d);
		Put32(ram, BASE + 0x08, BASE);
		Put32(ram, BASE + 0x20, 0x2e383232);
		Put32(ram, BASE + 0x24, 0x006e6962);
		return ram;
	}

	class LaunchLanguageTest : public testing::Test
	{
	protected:
		void TearDown() override
		{
			NA228Detection::SetLaunchLanguage(0);
			NA228Detection::SetLaunchPlayerNames(std::nullopt);
			NA228Detection::SetLaunchControls(std::nullopt);
		}
	};
} // namespace

TEST_F(LaunchLanguageTest, WritesTheLanguageIntoTheLoadedHeaderAndAgainOnceItIsCleared)
{
	std::vector<uint8_t> ram = LoadedRam();
	NA228Detection::SetLaunchLanguage(PT);
	NA228Detection::ApplyLaunchOptions(ram);
	EXPECT_EQ(Get32(ram, BASE + 0x2c), PT);

	// The game reading 228.BIN again clears the word.
	Put32(ram, BASE + 0x2c, 0);
	NA228Detection::ApplyLaunchOptions(ram);
	EXPECT_EQ(Get32(ram, BASE + 0x2c), PT);
	EXPECT_EQ(Get32(ram, BASE + 0x28), 0u);
	EXPECT_EQ(Get32(ram, BASE + 0x30), 0u);
}

TEST_F(LaunchLanguageTest, WritesNothingBefore228BinLoadsOrWithoutALanguage)
{
	std::vector<uint8_t> ram = LoadedRam();
	Put32(ram, BASE + 0x20, 0);
	NA228Detection::SetLaunchLanguage(EN);
	NA228Detection::ApplyLaunchOptions(ram);
	EXPECT_EQ(Get32(ram, BASE + 0x2c), 0u);

	ram = LoadedRam();
	NA228Detection::SetLaunchLanguage(0);
	NA228Detection::ApplyLaunchOptions(ram);
	EXPECT_EQ(Get32(ram, BASE + 0x2c), 0u);
}

TEST(SessionModeTest, OnlineModeFollowsTheSessionAndPreservesAppModeAndControls)
{
	std::vector<uint8_t> ram = LoadedRam();
	Put32(ram, BASE + 0x84, 0x010b0a09);
	Put32(ram, BASE + 0x88, 0xffffffff);
	Put32(ram, BASE + 0x8c, 0x12345678);

	// A standalone match and an offline app launch have opposite flag pairs.
	EXPECT_EQ(NA228Detection::WriteOnlineMode(ram, true), ram.data() + BASE + 0x88);
	EXPECT_EQ(NA228Detection::WriteOnlineMode(ram, true), nullptr);
	EXPECT_EQ(Get32(ram, BASE + 0x54), 0u);
	EXPECT_EQ(Get32(ram, BASE + 0x88), 1u);
	EXPECT_EQ(NA228Detection::WriteAppMode(ram, true), ram.data() + BASE + 0x54);
	EXPECT_EQ(NA228Detection::WriteAppMode(ram, true), nullptr);
	EXPECT_EQ(NA228Detection::WriteOnlineMode(ram, false), ram.data() + BASE + 0x88);
	EXPECT_EQ(Get32(ram, BASE + 0x54), 1u);
	EXPECT_EQ(Get32(ram, BASE + 0x88), 0u);

	// Restore the online flag after the game reloads its header.
	NA228Detection::WriteOnlineMode(ram, true);
	EXPECT_EQ(Get32(ram, BASE + 0x54), 1u);
	EXPECT_EQ(Get32(ram, BASE + 0x88), 1u);
	EXPECT_EQ(Get32(ram, BASE + 0x84), 0x010b0a09u);
	EXPECT_EQ(Get32(ram, BASE + 0x8c), 0x12345678u);
}

TEST(SessionModeTest, OnlineModeRequiresALoadedHeaderAndTheWholeWord)
{
	std::vector<uint8_t> ram = LoadedRam();
	Put32(ram, BASE + 0x88, 0xabcdef01);
	EXPECT_EQ(NA228Detection::WriteOnlineMode(std::span(ram).first(BASE + 0x8b), false), nullptr);
	EXPECT_EQ(Get32(ram, BASE + 0x88), 0xabcdef01u);
	NA228Detection::WriteOnlineMode(std::span(ram).first(BASE + 0x8c), false);
	EXPECT_EQ(Get32(ram, BASE + 0x88), 0u);

	Put32(ram, BASE + 0x20, 0);
	EXPECT_EQ(NA228Detection::WriteOnlineMode(ram, true), nullptr);
	EXPECT_EQ(Get32(ram, BASE + 0x88), 0u);
}

TEST(PlayerNamesTest, KeepsWhatTheGameDrawsAsLatin1AndCutsEachTo16Bytes)
{
	// "João" keeps its ã, "Zoë" loses the ë the game can't draw, and a long name stops at 16 bytes.
	const NA228Detection::PlayerNames names = NA228Detection::MakePlayerNames("Jo\xC3\xA3o-1!", "Zo\xC3\xAB" "abcdefghijklmnopq");
	const uint8_t player1[] = {'J', 'o', 0xe3, 'o', '-', '1', '!', 0};
	EXPECT_EQ(std::memcmp(names.data(), player1, sizeof(player1)), 0);
	const uint8_t player2[] = {'Z', 'o', 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 0};
	EXPECT_EQ(std::memcmp(names.data() + NA228Detection::PLAYER_NAME_SIZE, player2, sizeof(player2)), 0);
	EXPECT_EQ(names[34], 0);
	EXPECT_EQ(names[35], 0);
}

TEST(PlayerNamesTest, WritesBothFieldsOnceTheHeaderLoadsAndLeavesTheWordsBeforeThem)
{
	std::vector<uint8_t> ram = LoadedRam();
	Put32(ram, BASE + 0x2c, PT);
	const NA228Detection::PlayerNames names = NA228Detection::MakePlayerNames("Ana", "Bo");
	NA228Detection::WritePlayerNames(ram, names);
	EXPECT_EQ(std::memcmp(ram.data() + BASE + 0x30, names.data(), names.size()), 0);
	EXPECT_EQ(ram[BASE + 0x41], 'B');
	EXPECT_EQ(Get32(ram, BASE + 0x2c), PT);
	EXPECT_EQ(Get32(ram, BASE + 0x54), 0u);

	std::vector<uint8_t> unloaded = LoadedRam();
	Put32(unloaded, SLOT, 0);
	NA228Detection::WritePlayerNames(unloaded, names);
	EXPECT_EQ(unloaded[BASE + 0x30], 0);
}

TEST_F(LaunchLanguageTest, WritesTheLaunchPlayersNamesAlongsideTheLanguage)
{
	std::vector<uint8_t> ram = LoadedRam();
	const NA228Detection::PlayerNames names = NA228Detection::MakePlayerNames("Ana", "Bo");
	NA228Detection::SetLaunchPlayerNames(names);
	NA228Detection::ApplyLaunchOptions(ram);
	EXPECT_EQ(std::memcmp(ram.data() + BASE + 0x30, names.data(), names.size()), 0);
	EXPECT_EQ(Get32(ram, BASE + 0x2c), 0u); // No launch language.

	// The game reading 228.BIN again clears them.
	std::memset(ram.data() + BASE + 0x30, 0, names.size());
	NA228Detection::SetLaunchLanguage(PT);
	NA228Detection::ApplyLaunchOptions(ram);
	EXPECT_EQ(std::memcmp(ram.data() + BASE + 0x30, names.data(), names.size()), 0);
	EXPECT_EQ(Get32(ram, BASE + 0x2c), PT);

	// Without launch names, the names written stay as they are.
	NA228Detection::SetLaunchPlayerNames(std::nullopt);
	ram[BASE + 0x30] = 'X';
	NA228Detection::ApplyLaunchOptions(ram);
	EXPECT_EQ(ram[BASE + 0x30], 'X');
}

TEST(ControlsTest, ValidatesParsesFormatsAndSanitizesControlSchemes)
{
	const auto parsed = NA228Detection::ParseControlScheme("1,2,3,4,6,7,8,9,10,11,1");
	ASSERT_TRUE(parsed.has_value());
	EXPECT_TRUE(parsed->vibration);
	EXPECT_EQ(NA228Detection::FormatControlScheme(*parsed), "1,2,3,4,6,7,8,9,10,11,1");

	// Multiple zeros (unbound buttons) and vibration off are allowed.
	const auto with_zeros = NA228Detection::ParseControlScheme("0,0,1,2,0,3,4,6,0,0,0");
	ASSERT_TRUE(with_zeros.has_value());
	EXPECT_FALSE(with_zeros->vibration);
	EXPECT_TRUE(NA228Detection::IsValidControlScheme(*with_zeros));
	EXPECT_EQ(NA228Detection::FormatControlScheme(*with_zeros), "0,0,1,2,0,3,4,6,0,0,0");

	// Action 5 (practice_features), > 11, duplicates, vibration > 1, wrong count, and malformed CSV are rejected.
	EXPECT_FALSE(NA228Detection::ParseControlScheme("1,2,3,4,5,6,7,8,9,10,1").has_value());
	EXPECT_FALSE(NA228Detection::ParseControlScheme("1,2,3,4,6,7,8,9,10,12,1").has_value());
	EXPECT_FALSE(NA228Detection::ParseControlScheme("1,2,3,4,6,7,8,9,10,1,1").has_value());
	EXPECT_FALSE(NA228Detection::ParseControlScheme("1,2,3,4,6,7,8,9,10,11,2").has_value());
	EXPECT_FALSE(NA228Detection::ParseControlScheme("1,2,3,4,6,7,8,9,10,11").has_value());
	EXPECT_FALSE(NA228Detection::ParseControlScheme("1,2,3,4,6,7,8,9,10,11,1,0").has_value());
	EXPECT_FALSE(NA228Detection::ParseControlScheme("1,2,3,4,6,7,8,9,10,11,a").has_value());

	const NA228Detection::ControlSlot slot = NA228Detection::MakeControlSlot(parsed);
	EXPECT_EQ(slot[0], 1);
	EXPECT_EQ(slot[11], 1);
	EXPECT_EQ(NA228Detection::SanitizeControlSlot(slot), slot);

	const NA228Detection::ControlSlot slot_off = NA228Detection::MakeControlSlot(with_zeros);
	EXPECT_EQ(slot_off[0], 1);
	EXPECT_EQ(slot_off[11], 0);
	EXPECT_EQ(NA228Detection::SanitizeControlSlot(slot_off), slot_off);

	NA228Detection::ControlSlot bad_flag = slot;
	bad_flag[0] = 2;
	EXPECT_EQ(NA228Detection::SanitizeControlSlot(bad_flag), NA228Detection::ControlSlot{});

	NA228Detection::ControlSlot bad_vib = slot;
	bad_vib[11] = 2;
	EXPECT_EQ(NA228Detection::SanitizeControlSlot(bad_vib), NA228Detection::ControlSlot{});

	NA228Detection::ControlSlot bad_action = slot;
	bad_action[5] = 5;
	EXPECT_EQ(NA228Detection::SanitizeControlSlot(bad_action), NA228Detection::ControlSlot{});
}

TEST_F(LaunchLanguageTest, WritesLaunchControlsReadsLiveControlsAndClearsEditedFlag)
{
	std::vector<uint8_t> ram = LoadedRam();
	const NA228Detection::ControlScheme p1 = {{1, 2, 3, 4, 6, 7, 8, 9, 10, 11}, true};
	const NA228Detection::ControlScheme p2 = {{11, 10, 9, 8, 7, 6, 4, 3, 2, 1}, false};

	NA228Detection::SetLaunchControls(p1);
	NA228Detection::ApplyLaunchOptions(ram);
	EXPECT_EQ(ram[BASE + 0x58], 1);
	EXPECT_EQ(std::memcmp(ram.data() + BASE + 0x59, p1.buttons.data(), p1.buttons.size()), 0);
	EXPECT_EQ(ram[BASE + 0x63], 1);
	// P2 slot is zeroed in offline ApplyLaunchOptions.
	EXPECT_EQ(ram[BASE + 0x64], 0);

	// Netplay writes both slots.
	NA228Detection::ControlPair pair{};
	const NA228Detection::ControlSlot s1 = NA228Detection::MakeControlSlot(p1);
	const NA228Detection::ControlSlot s2 = NA228Detection::MakeControlSlot(p2);
	std::memcpy(pair.data(), s1.data(), s1.size());
	std::memcpy(pair.data() + NA228Detection::CONTROL_SLOT_SIZE, s2.data(), s2.size());
	NA228Detection::WriteLaunchControls(ram, pair);
	EXPECT_EQ(std::memcmp(ram.data() + BASE + 0x58, pair.data(), pair.size()), 0);

	// Live controls: flag 0 is not ready, flag 1 is initialized, flag 2 is edited.
	NA228Detection::ControlScheme read_scheme{};
	bool edited = false;
	EXPECT_FALSE(NA228Detection::ReadLiveControls(ram, 0, read_scheme, edited));

	ram[BASE + 0x70] = 2;
	std::memcpy(ram.data() + BASE + 0x71, p1.buttons.data(), p1.buttons.size());
	ram[BASE + 0x7b] = 1;
	ram[BASE + 0x7c] = 1;
	std::memcpy(ram.data() + BASE + 0x7d, p2.buttons.data(), p2.buttons.size());
	ram[BASE + 0x87] = 0;

	ASSERT_TRUE(NA228Detection::ReadLiveControls(ram, 0, read_scheme, edited));
	EXPECT_EQ(read_scheme, p1);
	EXPECT_TRUE(edited);

	ASSERT_TRUE(NA228Detection::ReadLiveControls(ram, 1, read_scheme, edited));
	EXPECT_EQ(read_scheme, p2);
	EXPECT_FALSE(edited);

	EXPECT_FALSE(NA228Detection::ReadLiveControls(ram, 2, read_scheme, edited));

	// ClearLiveControlsEdited downgrades 2 -> 1 without changing 1, 0, or vibration byte.
	NA228Detection::ClearLiveControlsEdited(ram);
	ASSERT_TRUE(NA228Detection::ReadLiveControls(ram, 0, read_scheme, edited));
	EXPECT_EQ(read_scheme, p1);
	EXPECT_FALSE(edited);
	ASSERT_TRUE(NA228Detection::ReadLiveControls(ram, 1, read_scheme, edited));
	EXPECT_EQ(read_scheme, p2);
	EXPECT_FALSE(edited);

	// Invalid vibration byte (> 1) is rejected.
	ram[BASE + 0x7b] = 2;
	EXPECT_FALSE(NA228Detection::ReadLiveControls(ram, 0, read_scheme, edited));
	ram[BASE + 0x7b] = 1;

	// Invalid live scheme is rejected.
	ram[BASE + 0x71] = 5;
	EXPECT_FALSE(NA228Detection::ReadLiveControls(ram, 0, read_scheme, edited));
}
