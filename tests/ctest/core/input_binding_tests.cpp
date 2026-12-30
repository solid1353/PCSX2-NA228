// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Config.h"
#include "Host.h"
#include "Input/InputManager.h"
#include "Netplay.h"
#include "NetplayChat.h"
#include "LayeredSettingsInterface.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Pad/PadBase.h"
#include "SIO/Pad/PadDualshock2.h"
#include "common/MemorySettingsInterface.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>

TEST(HotkeyBindings, ActiveBindingsComeOnlyFromSettings)
{
	MemorySettingsInterface settings;
	const HotkeyInfo hotkey{"Example", "Game List", "Example", nullptr, "Keyboard/Control & Keyboard/R"};
	const std::string section = InputManager::GetHotkeyConfigSection(hotkey);
	EXPECT_TRUE(InputManager::GetHotkeyBindings(settings, hotkey).empty());
	EXPECT_EQ(section, "Hotkeys/Game List");
	EXPECT_FALSE(settings.ContainsValue(section.c_str(), "Example"));

	settings.SetStringValue(section.c_str(), "Example", "Keyboard/F7");
	EXPECT_EQ(InputManager::GetHotkeyBindings(settings, hotkey), (std::vector<std::string>{"Keyboard/F7"}));

	settings.SetStringValue(section.c_str(), "Example", "");
	EXPECT_TRUE(InputManager::GetHotkeyBindings(settings, hotkey).empty());
	settings.DeleteValue(section.c_str(), "Example");
	EXPECT_TRUE(InputManager::GetHotkeyBindings(settings, hotkey).empty());
}

TEST(HotkeyBindings, ExistingAppSettingsGainOnlyChatDefaults)
{
	MemorySettingsInterface settings;
	settings.SetBoolValue("Netplay", "EnableChat", false);
	settings.SetStringValue("Hotkeys", "ShutdownVM", "Keyboard/F9");
	InputManager::AddMissingNA228ChatHotkeys(settings);
	EXPECT_FALSE(settings.GetBoolValue("Netplay", "EnableChat", true));
	EXPECT_EQ(settings.GetStringValue("Hotkeys", "ShutdownVM"), "Keyboard/F9");
	EXPECT_EQ(settings.GetKeyValueList("Hotkeys").size(), 5u);
	EXPECT_EQ(settings.GetStringValue("Hotkeys", "NetplayOpenChat"), "Keyboard/T");
	EXPECT_EQ(settings.GetStringValue("Hotkeys", "NetplayCloseChat"), "Keyboard/Escape");
	EXPECT_EQ(settings.GetStringValue("Hotkeys", "NetplayToggleChat"), "Keyboard/Alt & Keyboard/T");
	EXPECT_EQ(settings.GetStringValue("Hotkeys", "NetplayToggleChatNotifications"), "Keyboard/Alt & Keyboard/H");
}

TEST(HotkeyBindings, AppChatDefaultsPreserveClearedAndRepeatedBindings)
{
	MemorySettingsInterface settings;
	settings.SetStringValue("Hotkeys", "NetplayCloseChat", "");
	settings.SetStringList("Hotkeys", "NetplayOpenChat", {"Keyboard/F3", "Keyboard/F4"});
	settings.SetStringValue("Hotkeys", "NetplayToggleChat", "Keyboard/F5");
	const auto bindings = settings.GetStringList("Hotkeys", "NetplayOpenChat");

	InputManager::AddMissingNA228ChatHotkeys(settings);
	InputManager::AddMissingNA228ChatHotkeys(settings);
	EXPECT_TRUE(settings.ContainsValue("Hotkeys", "NetplayCloseChat"));
	EXPECT_EQ(settings.GetStringValue("Hotkeys", "NetplayCloseChat"), "");
	EXPECT_EQ(settings.GetStringList("Hotkeys", "NetplayOpenChat"), bindings);
	EXPECT_EQ(settings.GetStringValue("Hotkeys", "NetplayToggleChat"), "Keyboard/F5");
	EXPECT_EQ(settings.GetStringList("Hotkeys", "NetplayToggleChatNotifications"), (std::vector<std::string>{"Keyboard/Alt & Keyboard/H"}));
	EXPECT_FALSE(settings.ContainsValue("Netplay", "EnableChat"));
}

TEST(HotkeyBindings, DefaultsAndProfileCopyUseCategorySections)
{
	MemorySettingsInterface source;
	MemorySettingsInterface destination;
	Pad::SetDefaultHotkeyConfig(source);
	const HotkeyInfo* pause = InputManager::GetHotkeyInfo("TogglePause");
	ASSERT_NE(pause, nullptr);
	const std::string section = InputManager::GetHotkeyConfigSection(*pause);
	EXPECT_EQ(section, "Hotkeys/Speed");
	EXPECT_EQ(InputManager::GetHotkeyBindings(source, *pause), (std::vector<std::string>{"Keyboard/Space"}));
	const std::vector<std::string> bindings = {"Keyboard/Space", "SDL-0/Touchpad"};
	source.SetStringList(section.c_str(), pause->name, bindings);
	Pad::CopyConfiguration(&destination, source, false, false, true);
	EXPECT_EQ(InputManager::GetHotkeyBindings(destination, *pause), bindings);
}

namespace
{
	class KeyboardPadChordTest : public testing::Test
	{
	protected:
		void SetUp() override
		{
			m_old_config = EmuConfig;
			for (auto& port : EmuConfig.Pad.Ports)
				port.Type = Pad::ControllerType::NotConnected;
			EmuConfig.Pad.Ports[0].Type = Pad::ControllerType::DualShock2;
			EmuConfig.Pad.Ports[1].Type = Pad::ControllerType::DualShock2;
			ConfigureBindings();
			m_layered_settings.SetLayer(LayeredSettingsInterface::LAYER_BASE, &m_base_settings);
			Pad::LoadConfig(m_settings);
			InputManager::ReloadBindings(m_layered_settings, m_settings, m_settings, false, false);
			const auto* info = Pad::GetControllerInfo(Pad::ControllerType::DualShock2);
			m_up_bind = info->bindings[*info->GetBindIndex("Up")].bind_index;
		}

		void TearDown() override
		{
			MemorySettingsInterface empty_settings;
			LayeredSettingsInterface layered_settings;
			layered_settings.SetLayer(LayeredSettingsInterface::LAYER_BASE, &empty_settings);
			InputManager::ReloadBindings(layered_settings, empty_settings, empty_settings, false, false);
			Pad::Shutdown();
			EmuConfig = std::move(m_old_config);
		}

		virtual void ConfigureBindings()
		{
			m_settings.SetStringList("Pad1", "Up", {"Keyboard/W"});
			m_settings.SetStringList("Pad2", "Up", {"Keyboard/Shift & Keyboard/W"});
		}

		void Key(u32 code, float value)
		{
			InputBindingKey key = {};
			key.source_type = InputSourceType::Keyboard;
			key.data = code;
			ASSERT_TRUE(InputManager::InvokeEvents(key, value));
		}

		void Press(const char* binding, float value)
		{
			const std::optional<InputBindingKey> key = InputManager::ParseInputBindingKey(binding);
			ASSERT_TRUE(key.has_value());
			ASSERT_TRUE(InputManager::InvokeEvents(key.value(), value));
		}

		float PadUp(u8 pad) const { return Pad::GetPad(pad)->GetEffectiveInput(m_up_bind); }

		Pcsx2Config m_old_config;
		MemorySettingsInterface m_base_settings;
		MemorySettingsInterface m_settings;
		LayeredSettingsInterface m_layered_settings;
		u32 m_up_bind = 0;
	};

	// Pointer buttons stand in for controller buttons: both reach pad bindings
	// through the non-keyboard path. HoldTurbo does nothing without a VM.
	class ControllerHotkeyChordTest : public KeyboardPadChordTest
	{
	protected:
		void ConfigureBindings() override
		{
			m_settings.SetStringList("Pad1", "Up", {"Pointer-0/Button0"});
			m_settings.SetStringList(InputManager::GetHotkeyConfigSection(*InputManager::GetHotkeyInfo("HoldTurbo")).c_str(),
				"HoldTurbo", {"Pointer-0/Button1 & Pointer-0/Button0"});
		}
	};

	// A keyboard hotkey chord over a pad key, as Alt+Enter is over Start.
	class KeyboardHotkeyChordTest : public KeyboardPadChordTest
	{
	protected:
		void ConfigureBindings() override
		{
			m_settings.SetStringList("Pad1", "Up", {"Keyboard/W"});
			m_settings.SetStringList(InputManager::GetHotkeyConfigSection(*InputManager::GetHotkeyInfo("HoldTurbo")).c_str(),
				"HoldTurbo", {"Keyboard/Alt & Keyboard/W"});
		}
	};

	class SelectStartR1Test : public KeyboardPadChordTest
	{
	protected:
		void ConfigureBindings() override
		{
			KeyboardPadChordTest::ConfigureBindings();
			m_settings.SetStringList("Pad1", "Select", {"Keyboard/Backspace"});
			m_settings.SetStringList("Pad1", "Start", {"Keyboard/Return"});
			m_settings.SetStringList("Pad1", "R1", {"Keyboard/E"});
			m_settings.SetStringList("Pad2", "Select", {"Keyboard/Shift & Keyboard/Backspace"});
			m_settings.SetStringList("Pad2", "Start", {"Keyboard/Shift & Keyboard/Return"});
			m_settings.SetStringList("Pad2", "R1", {"Keyboard/Shift & Keyboard/E"});
		}
	};
} // namespace

TEST_F(SelectStartR1Test, EveryPressOrderPreservesAllThreePadInputs)
{
	const char* keys[] = {"Keyboard/Backspace", "Keyboard/Return", "Keyboard/E"};
	const u32 inputs[] = {PadDualshock2::PAD_SELECT, PadDualshock2::PAD_START, PadDualshock2::PAD_R1};
	unsigned order[] = {0, 1, 2};
	do
	{
		bool held[3] = {};
		for (const unsigned step : order)
		{
			Press(keys[step], 1.0f);
			held[step] = true;
			for (unsigned i = 0; i < 3; i++)
			{
				EXPECT_FLOAT_EQ(Pad::GetPad(0)->GetEffectiveInput(inputs[i]), held[i] ? 255.0f : 0.0f)
					<< keys[step] << " -> " << keys[i];
				EXPECT_FLOAT_EQ(Pad::GetPad(1)->GetEffectiveInput(inputs[i]), 0.0f);
			}
		}
		for (const unsigned step : order)
		{
			Press(keys[step], 0.0f);
			held[step] = false;
			for (unsigned i = 0; i < 3; i++)
				EXPECT_FLOAT_EQ(Pad::GetPad(0)->GetEffectiveInput(inputs[i]), held[i] ? 255.0f : 0.0f);
		}
	} while (std::next_permutation(std::begin(order), std::end(order)));
}

TEST_F(KeyboardPadChordTest, ShiftAloneDoesNotPressPadTwoAndCompletedChordSuppressesPadOne)
{
	Key(16, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	EXPECT_FLOAT_EQ(PadUp(1), 0.0f);

	Key(87, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	EXPECT_FLOAT_EQ(PadUp(1), 255.0f);
	Key(87, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);

	Key(16, 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 255.0f);
	EXPECT_FLOAT_EQ(PadUp(1), 0.0f);
	Key(87, 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
}

TEST_F(KeyboardPadChordTest, ChordCancelsAnAlreadyHeldPlainKeyAndReleasesWhenEitherKeyLifts)
{
	Key(87, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 255.0f);
	EXPECT_FLOAT_EQ(PadUp(1), 0.0f);

	Key(16, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	EXPECT_FLOAT_EQ(PadUp(1), 255.0f);

	Key(87, 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	EXPECT_FLOAT_EQ(PadUp(1), 0.0f);
	Key(87, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	EXPECT_FLOAT_EQ(PadUp(1), 255.0f);
	Key(16, 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 255.0f);
	EXPECT_FLOAT_EQ(PadUp(1), 0.0f);
	Key(87, 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
}

TEST_F(ControllerHotkeyChordTest, HeldHotkeyChordKeepsItsPadInputReleased)
{
	Press("Pointer-0/Button1", 1.0f);
	Press("Pointer-0/Button0", 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	Press("Pointer-0/Button0", 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	Press("Pointer-0/Button0", 0.0f);
	Press("Pointer-0/Button1", 0.0f);

	Press("Pointer-0/Button0", 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 255.0f);
	Press("Pointer-0/Button0", 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
}

TEST_F(ControllerHotkeyChordTest, CompletedHotkeyChordReleasesAnAlreadyHeldPadInput)
{
	Press("Pointer-0/Button0", 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 255.0f);
	Press("Pointer-0/Button1", 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	Press("Pointer-0/Button0", 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
}

TEST_F(KeyboardHotkeyChordTest, HotkeyKeyPressesNoPadInputUntilReleasedWhenTheModifierLiftsFirst)
{
	Key(18, 1.0f);
	Key(87, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	Key(18, 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	Key(87, 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);

	Key(87, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 255.0f);
	Key(87, 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
}

TEST_F(KeyboardHotkeyChordTest, HotkeyKeyPressesNoPadInputWhenItLiftsFirst)
{
	Key(18, 1.0f);
	Key(87, 1.0f);
	Key(87, 0.0f);
	Key(18, 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);

	Key(87, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 255.0f);
	Key(87, 0.0f);
}

TEST_F(KeyboardHotkeyChordTest, HotkeyTakesAnAlreadyHeldPadKeyUntilItIsReleased)
{
	Key(87, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 255.0f);
	Key(18, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	Key(18, 0.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 0.0f);
	Key(87, 0.0f);

	Key(87, 1.0f);
	EXPECT_FLOAT_EQ(PadUp(0), 255.0f);
	Key(87, 0.0f);
}

// A stick deflection inside the analog deadzone centers the stick in every direction,
// including straight left, up and down, where the other axis is exactly zero.
TEST(DualShock2Deadzone, CentersAxisAlignedDeflectionsInsideTheDeadzone)
{
	constexpr float deflection = 10.0f / 255.0f;
	for (const u32 input : {PadDualshock2::Inputs::PAD_L_LEFT, PadDualshock2::Inputs::PAD_L_RIGHT,
			 PadDualshock2::Inputs::PAD_L_UP, PadDualshock2::Inputs::PAD_L_DOWN,
			 PadDualshock2::Inputs::PAD_R_LEFT, PadDualshock2::Inputs::PAD_R_RIGHT,
			 PadDualshock2::Inputs::PAD_R_UP, PadDualshock2::Inputs::PAD_R_DOWN})
	{
		PadDualshock2 pad(0, 0);
		pad.SetAxisScale(0.2f, 1.0f);
		pad.Set(input, deflection);
		EXPECT_FLOAT_EQ(pad.GetEffectiveInput(input), 0.0f) << "input " << input;
	}
}

TEST(DualShock2Deadzone, KeepsDeflectionsPastTheDeadzone)
{
	PadDualshock2 pad(0, 0);
	pad.SetAxisScale(0.2f, 1.0f);
	pad.Set(PadDualshock2::Inputs::PAD_L_LEFT, 0.5f);
	EXPECT_LT(pad.GetEffectiveInput(PadDualshock2::Inputs::PAD_L_LEFT), 0.0f);
}

TEST(InputSources, PhysicalInputDisabledOverridesSettings)
{
	MemorySettingsInterface si;
	si.SetBoolValue("InputSources", "SDL", true);
	EXPECT_TRUE(InputManager::IsInputSourceEnabled(si, InputSourceType::SDL));

	InputManager::SetPhysicalInputDisabled(true);
	EXPECT_FALSE(InputManager::IsInputSourceEnabled(si, InputSourceType::SDL));
	InputManager::SetPhysicalInputDisabled(false);
	EXPECT_TRUE(InputManager::IsInputSourceEnabled(si, InputSourceType::SDL));
}

extern std::vector<std::pair<int, s32>> g_stub_hotkey_events;

namespace
{
	class HostEventQueueTest : public KeyboardPadChordTest
	{
	protected:
		void SetUp() override
		{
			g_stub_hotkey_events.clear();
			KeyboardPadChordTest::SetUp();
		}

		void TearDown() override
		{
			InputManager::CloseSources();
			KeyboardPadChordTest::TearDown();
			g_stub_hotkey_events.clear();
		}

		void ConfigureBindings() override
		{
			m_settings.SetStringList("Pad1", "Up", {"Keyboard/W"});
			m_settings.SetStringList("Pad1", "R1", {"Pointer-0/Button0"});
			m_settings.SetStringList("Hotkeys/Test", "TestHotkeyA", {"Keyboard/E"});
			m_settings.SetStringList("Hotkeys/Test", "TestHotkeyB", {"Keyboard/Return"});
		}

		static float PadInput(u32 input)
		{
			return Pad::GetPad(0)->GetEffectiveInput(input);
		}
	};
} // namespace

TEST_F(HostEventQueueTest, DefersHotkeysWhileApplyingPadImmediatelyAndDrainsFifo)
{
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(87), 1.0f);
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(69), 1.0f);
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(13), 1.0f);
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(69), 0.0f);

	InputManager::DrainHostEvents(true);
	EXPECT_FLOAT_EQ(PadInput(PadDualshock2::PAD_UP), 255.0f);
	EXPECT_TRUE(g_stub_hotkey_events.empty());

	InputManager::DrainHostEvents(false);
	const std::vector<std::pair<int, s32>> expected = {{1, 1}, {2, 1}, {1, 0}};
	EXPECT_EQ(g_stub_hotkey_events, expected);
}

TEST_F(HostEventQueueTest, HotkeyChordShadowsPadKeyWhileDeferringHandler)
{
	m_settings.SetStringList("Hotkeys/Test", "TestHotkeyA", {"Keyboard/Alt & Keyboard/W"});
	InputManager::ReloadBindings(m_layered_settings, m_settings, m_settings, false, false);

	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(18), 1.0f);
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(87), 1.0f);
	InputManager::DrainHostEvents(true);
	EXPECT_FLOAT_EQ(PadInput(PadDualshock2::PAD_UP), 0.0f);
	EXPECT_TRUE(g_stub_hotkey_events.empty());

	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(18), 0.0f);
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(87), 0.0f);
	InputManager::DrainHostEvents(true);
	EXPECT_FLOAT_EQ(PadInput(PadDualshock2::PAD_UP), 0.0f);
	EXPECT_TRUE(g_stub_hotkey_events.empty());

	InputManager::DrainHostEvents(false);
	const std::vector<std::pair<int, s32>> expected = {{1, 1}, {1, 0}};
	EXPECT_EQ(g_stub_hotkey_events, expected);
}

TEST_F(HostEventQueueTest, ClearBindStateFromSourceDropsQueuedEventsForThatSourceOnly)
{
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(87), 1.0f);
	InputManager::EnqueueHostEvent(InputManager::MakePointerButtonKey(0, 0), 1.0f);

	InputManager::ClearBindStateFromSource(InputManager::MakeHostKeyboardKey(0));
	InputManager::DrainHostEvents(false);

	EXPECT_FLOAT_EQ(PadInput(PadDualshock2::PAD_UP), 0.0f);
	EXPECT_FLOAT_EQ(PadInput(PadDualshock2::PAD_R1), 255.0f);
}

TEST_F(HostEventQueueTest, ReloadBindingsClearsDeferredHotkeys)
{
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(69), 1.0f);
	InputManager::DrainHostEvents(true);
	EXPECT_TRUE(g_stub_hotkey_events.empty());

	InputManager::ReloadBindings(m_layered_settings, m_settings, m_settings, false, false);
	InputManager::DrainHostEvents(false);
	EXPECT_TRUE(g_stub_hotkey_events.empty());
}

namespace
{
	class MatchChatTest : public HostEventQueueTest
	{
	protected:
		void SetUp() override
		{
			HostEventQueueTest::SetUp();
			auto lock = Host::GetSettingsLock();
			auto* settings = static_cast<LayeredSettingsInterface*>(Host::GetSettingsInterface());
			m_previous = settings->GetLayer(LayeredSettingsInterface::LAYER_BASE);
			settings->SetLayer(LayeredSettingsInterface::LAYER_BASE, &m_settings);
		}

		void TearDown() override
		{
			NetplayChat::Stop();
			{
				auto lock = Host::GetSettingsLock();
				static_cast<LayeredSettingsInterface*>(Host::GetSettingsInterface())->SetLayer(LayeredSettingsInterface::LAYER_BASE, m_previous);
			}
			HostEventQueueTest::TearDown();
		}

		void ConfigureBindings() override
		{
			HostEventQueueTest::ConfigureBindings();
			m_settings.SetStringList("Pad1", "Up", {"Keyboard/W", "Pointer-0/Button0"});
			m_settings.SetStringList("Hotkeys/Netplay", "NetplayOpenChat", {"Keyboard/E"});
			m_settings.SetStringList("Hotkeys/Netplay", "NetplayToggleChat", {"Keyboard/Alt & Keyboard/E"});
			m_settings.SetStringList("Hotkeys/Netplay", "NetplayCloseChat", {"Keyboard/Backspace"});
		}

		static void Tap(u32 code, NetplayChat::Key data = {})
		{
			InputManager::EnqueueKeyboardEvent(InputManager::MakeHostKeyboardKey(code), true, std::move(data));
			InputManager::EnqueueKeyboardEvent(InputManager::MakeHostKeyboardKey(code), false, {});
		}

		SettingsInterface* m_previous = nullptr;
	};
} // namespace

TEST_F(MatchChatTest, KeyboardAndGamepadReleaseIndependentlyThroughDeferredPoll)
{
	NetplayChat::Start(true, {});
	Press("Pointer-0/Button0", 1);
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(87), 1);
	Tap(69, {"e"});
	Tap(69, {"e"});
	InputManager::DrainHostEvents(true);
	EXPECT_FLOAT_EQ(PadUp(0), 255);
	Press("Pointer-0/Button0", 0);
	EXPECT_FLOAT_EQ(PadUp(0), 0);
	Tap(13, {.edit = NetplayChat::Edit::Send});
	InputManager::DrainHostEvents(false);
	EXPECT_FALSE(NetplayChat::Open());
	EXPECT_TRUE(g_stub_hotkey_events.empty());
	NetplayChat::Service([](u32 id, std::string_view text) {
		EXPECT_EQ(id, 1u);
		EXPECT_EQ(text, "e");
	});
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(87), 0);
	InputManager::DrainHostEvents(false);
	EXPECT_FLOAT_EQ(PadUp(0), 0);
	Press("Keyboard/W", 1);
	EXPECT_FLOAT_EQ(PadUp(0), 255);
}

TEST_F(MatchChatTest, ToggleCloseAndFocusLossKeepDraftWithoutTypingTheShortcut)
{
	NetplayChat::Start(false, {});
	Tap(69, {"e"});
	Tap(87, {"ação"});
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(18), 1);
	Tap(69, {.text = "e", .alt = true});
	InputManager::EnqueueHostEvent(InputManager::MakeHostKeyboardKey(18), 0);
	InputManager::DrainHostEvents(true);
	EXPECT_FALSE(NetplayChat::Open());
	Tap(69);
	Tap(8);
	InputManager::DrainHostEvents(false);
	EXPECT_FALSE(NetplayChat::Open());
	Tap(69);
	InputManager::EnqueueKeyboardFocusLoss();
	InputManager::DrainHostEvents(false);
	EXPECT_FALSE(NetplayChat::Open());
	Tap(69);
	InputManager::DrainHostEvents(false);
	const auto view = NetplayChat::GetView();
	ASSERT_TRUE(view);
	EXPECT_EQ(view->draft, "ação");
	EXPECT_EQ(view->characters, 4u);
	EXPECT_TRUE(g_stub_hotkey_events.empty());
}

TEST_F(MatchChatTest, RepeatedMessagesHaveOneCopyAndUntrustedTextStaysOut)
{
	NetplayChat::Start(false, NA228Detection::MakePlayerNames("José", "Alice"));
	NetplayChat::Enqueue(1, "\xc0\xaf");
	NetplayChat::Enqueue(1, "line\nbreak");
	NetplayChat::Enqueue(1, std::string(161, 'a'));
	NetplayChat::Enqueue(1, "\xed\xa0\x80");
	for (int i = 0; i < 2; ++i)
		NetplayChat::Service([](u32, std::string_view) { ADD_FAILURE(); });
	EXPECT_FALSE(NetplayChat::GetView());
	NetplayChat::Enqueue(2, "Olá!");
	NetplayChat::Enqueue(2, "Olá!");
	NetplayChat::Service([](u32 id, std::string_view text) {
		EXPECT_EQ(id, 2u);
		EXPECT_TRUE(text.empty());
	});
	NetplayChat::Activate(NetplayChat::Action::Open);
	auto view = NetplayChat::GetView();
	ASSERT_TRUE(view);
	ASSERT_EQ(view->lines.size(), 1u);
	EXPECT_EQ(view->lines[0].text, "Olá!");
	EXPECT_EQ(view->names[1], "1P José");
	NetplayChat::Stop();
	EXPECT_FALSE(NetplayChat::GetView());
}

TEST_F(MatchChatTest, DisabledAndDisconnectedChatLeaveNormalBindingsAlone)
{
	Tap(69);
	InputManager::DrainHostEvents(false);
	EXPECT_EQ(g_stub_hotkey_events.size(), 2u);
	m_settings.SetBoolValue("Netplay", "EnableChat", false);
	NetplayChat::Start(true, {});
	Tap(69);
	InputManager::DrainHostEvents(false);
	EXPECT_EQ(g_stub_hotkey_events.size(), 4u);
	NetplayChat::Enqueue(1, "hidden");
	NetplayChat::Service([](u32, std::string_view text) { EXPECT_TRUE(text.empty()); });
	EXPECT_FALSE(NetplayChat::Enabled());
	EXPECT_FALSE(NetplayChat::Open());
	EXPECT_FALSE(NetplayChat::GetView());
}

TEST_F(MatchChatTest, ActiveChatShortcutPrefersOpenFallsBackToToggleAndFormatsToast)
{
	EXPECT_EQ(InputManager::GetActiveChatShortcut(false), "E");
	EXPECT_EQ(Netplay::FormatMatchStartOSDMessage(true, InputManager::GetActiveChatShortcut(false)),
		"Netplay: the match starts. Press E to chat.");
	EXPECT_EQ(Netplay::FormatMatchStartOSDMessage(false, InputManager::GetActiveChatShortcut(false)),
		"Netplay: the match starts.");

	// Unbind OpenChat -> falls back to ToggleChat chord.
	m_settings.SetStringValue("Hotkeys/Netplay", "NetplayOpenChat", "");
	InputManager::ReloadBindings(m_layered_settings, m_settings, m_settings, false, false);
	EXPECT_EQ(InputManager::GetActiveChatShortcut(false), "Alt + E");
	EXPECT_EQ(Netplay::FormatMatchStartOSDMessage(true, InputManager::GetActiveChatShortcut(false)),
		"Netplay: the match starts. Press Alt + E to chat.");

	// Unbind both -> empty shortcut, toast omits hint.
	m_settings.SetStringValue("Hotkeys/Netplay", "NetplayToggleChat", "");
	InputManager::ReloadBindings(m_layered_settings, m_settings, m_settings, false, false);
	EXPECT_TRUE(InputManager::GetActiveChatShortcut(false).empty());
	EXPECT_EQ(Netplay::FormatMatchStartOSDMessage(true, InputManager::GetActiveChatShortcut(false)),
		"Netplay: the match starts.");
}

TEST(NetplayPreMatchPing, DiscardsWarmupDeduplicatesAndUsesMedian)
{
	Netplay::PreMatchPingEstimator est;

	// First 3 probes are warmup.
	est.RecordSent(100);
	est.RecordSent(200);
	est.RecordSent(300);
	EXPECT_FALSE(est.RecordPong(100, 500.0));

	// Send 20 measured probes.
	for (u64 id = 1001; id <= 1020; ++id)
		est.RecordSent(id);

	// Late warmup replies and unknown probe IDs are ignored.
	EXPECT_FALSE(est.RecordPong(200, 450.0));
	EXPECT_FALSE(est.RecordPong(300, 400.0));
	EXPECT_FALSE(est.RecordPong(9999, 10.0));

	// Duplicate reply for the same probe is counted only once.
	EXPECT_TRUE(est.RecordPong(1001, 30.0));
	EXPECT_FALSE(est.RecordPong(1001, 30.0));

	// Deliver remaining 19 distinct replies including 2 high outliers.
	const double rtts[19] = {
		31.0, 32.0, 33.0, 34.0, 30.0, 31.0, 32.0, 33.0, 34.0, 35.0,
		31.0, 32.0, 33.0, 34.0, 32.0, 33.0, 32.0, 120.0, 150.0
	};
	for (size_t i = 0; i < 19; ++i)
		EXPECT_TRUE(est.RecordPong(1002 + i, rtts[i]));

	EXPECT_TRUE(est.Complete());
	EXPECT_EQ(est.samples.size(), Netplay::PreMatchPingEstimator::SAMPLE_COUNT);

	// Extra replies after completion are ignored.
	est.RecordSent(1021);
	EXPECT_FALSE(est.RecordPong(1021, 10.0));

	const auto summary = est.Summarize();
	// Sorted 20 samples: 30,30,31,31,31,32,32,32,32,32, 33,33,33,33,34,34,34,35,120,150
	// Median = (32 + 33) / 2 = 32.5 -> ping_ms = 33, p90 = sorted[17] = 35.0.
	EXPECT_DOUBLE_EQ(summary.median_ms, 32.5);
	EXPECT_DOUBLE_EQ(summary.p90_ms, 35.0);
	EXPECT_EQ(summary.ping_ms, 33u);

	est.Reset();
	EXPECT_FALSE(est.Complete());
	EXPECT_TRUE(est.samples.empty());
}

TEST(NetplayLocalSlowdown, TriggersAfterSustainedSlowdownAndRecovers)
{
	Netplay::LocalSlowdownTracker tracker;

	// Slow because of remote wait -> never triggers local slowdown.
	for (int i = 0; i < 5; ++i)
		EXPECT_FALSE(tracker.Update(80.0f, 3.5f));

	// Local slowdown (<95% with minimal remote wait) triggers on 3rd consecutive second.
	EXPECT_FALSE(tracker.Update(88.0f, 0.5f));
	EXPECT_FALSE(tracker.Update(86.0f, 0.4f));
	EXPECT_TRUE(tracker.Update(85.0f, 0.3f));
	EXPECT_TRUE(tracker.Update(90.0f, 1.0f));

	// Recovery clears immediately and resets streak.
	EXPECT_FALSE(tracker.Update(96.0f, 0.5f));
	EXPECT_FALSE(tracker.Update(85.0f, 0.2f));
	EXPECT_FALSE(tracker.Update(85.0f, 0.2f));
	EXPECT_TRUE(tracker.Update(85.0f, 0.2f));

	// Reset between matches clears state.
	tracker.Reset();
	EXPECT_FALSE(tracker.active);
	EXPECT_EQ(tracker.consecutive_slow_seconds, 0u);
}

TEST(NetplayAutoScale, StepsDownOnlyAfterGraceOnSustainedGraphicsSlowdownWithCooldown)
{
	Netplay::AutoScaleTracker tracker;

	// Ignored on non-hardware renderers (Software, Null, Auto) and at Native (1x).
	for (int i = 0; i < 4; ++i)
	{
		EXPECT_FALSE(tracker.Update(false, 4.0f, 300, 10000.0 + i * 1000.0, 80.0f, 0.2f, 80.0).has_value());
		EXPECT_FALSE(tracker.Update(true, 1.0f, 300, 10000.0 + i * 1000.0, 80.0f, 0.2f, 80.0).has_value());
	}

	// Startup grace ignores the first 180 frames even under heavy graphics-bound slowdown.
	EXPECT_FALSE(tracker.Update(true, 5.0f, 60, 1000.0, 70.0f, 0.2f, 120.0).has_value());
	EXPECT_FALSE(tracker.Update(true, 5.0f, 120, 2000.0, 70.0f, 0.2f, 120.0).has_value());
	EXPECT_FALSE(tracker.Update(true, 5.0f, 179, 3000.0, 70.0f, 0.2f, 120.0).has_value());
	EXPECT_EQ(tracker.consecutive_slow_seconds, 0u);

	// Remote-wait and non-graphics-bound slowdowns do not accumulate.
	EXPECT_FALSE(tracker.Update(true, 5.0f, 240, 4000.0, 80.0f, 2.5f, 80.0).has_value());
	EXPECT_FALSE(tracker.Update(true, 5.0f, 300, 5000.0, 80.0f, 0.2f, 29.9).has_value());
	EXPECT_EQ(tracker.consecutive_slow_seconds, 0u);

	// Three consecutive qualifying windows step 5x -> 4x and hold pending until applied.
	EXPECT_FALSE(tracker.Update(true, 5.0f, 360, 6000.0, 90.0f, 0.5f, 30.0).has_value());
	EXPECT_FALSE(tracker.Update(true, 5.0f, 420, 7000.0, 90.0f, 0.5f, 40.0).has_value());
	EXPECT_EQ(tracker.Update(true, 5.0f, 480, 8000.0, 94.9f, 1.9f, 50.0), std::optional<float>(4.0f));
	EXPECT_TRUE(tracker.pending);
	EXPECT_FALSE(tracker.Update(true, 4.0f, 540, 15000.0, 80.0f, 0.1f, 90.0).has_value());

	// 5-second cooldown after applying suppresses immediate re-triggering.
	tracker.pending = false;
	EXPECT_FALSE(tracker.Update(true, 4.0f, 600, 9000.0, 80.0f, 0.1f, 90.0).has_value());
	EXPECT_FALSE(tracker.Update(true, 4.0f, 660, 10000.0, 80.0f, 0.1f, 90.0).has_value());
	EXPECT_FALSE(tracker.Update(true, 4.0f, 720, 12999.0, 80.0f, 0.1f, 90.0).has_value());
	EXPECT_EQ(tracker.consecutive_slow_seconds, 0u);

	// After cooldown expires (13000 ms), three more slow windows step 4x -> 3x.
	EXPECT_FALSE(tracker.Update(true, 4.0f, 780, 13000.0, 80.0f, 0.1f, 90.0).has_value());
	EXPECT_FALSE(tracker.Update(true, 4.0f, 840, 14000.0, 80.0f, 0.1f, 90.0).has_value());
	EXPECT_EQ(tracker.Update(true, 4.0f, 900, 15000.0, 80.0f, 0.1f, 90.0), std::optional<float>(3.0f));

	// Fast windows reset the streak and never step back up.
	tracker.pending = false;
	EXPECT_FALSE(tracker.Update(true, 3.0f, 1200, 21000.0, 85.0f, 0.1f, 60.0).has_value());
	EXPECT_FALSE(tracker.Update(true, 3.0f, 1260, 22000.0, 95.0f, 0.1f, 60.0).has_value());
	EXPECT_EQ(tracker.consecutive_slow_seconds, 0u);

	// Fractional and final step clamp cleanly down to 1x (never below).
	EXPECT_EQ(Netplay::AutoScaleTracker::NextScale(2.5f), 2.0f);
	EXPECT_EQ(Netplay::AutoScaleTracker::NextScale(2.0f), 1.0f);
	EXPECT_EQ(Netplay::AutoScaleTracker::NextScale(1.5f), 1.0f);
	EXPECT_EQ(Netplay::AutoScaleTracker::NextScale(1.0f), 1.0f);

	tracker.Reset();
	EXPECT_EQ(tracker.consecutive_slow_seconds, 0u);
	EXPECT_EQ(tracker.cooldown_until_ms, 0.0);
	EXPECT_FALSE(tracker.pending);
}

TEST(NetplayAutoScale, FormatsEnglishResolutionNotices)
{
	EXPECT_EQ(Netplay::FormatAutoScaleOSDMessage(3.0f), "Resolution lowered to 3× to keep full speed");
	EXPECT_EQ(Netplay::FormatAutoScaleOSDMessage(1.0f), "Resolution lowered to 1× (Native) to keep full speed");
}

TEST(PadAppDefaults, ResolvesAppDeadzoneForBothPadsAndPreservesGenericMode)
{
	const auto* ci = Pad::GetControllerInfo(Pad::ControllerType::DualShock2);
	ASSERT_NE(ci, nullptr);
	const SettingInfo* deadzone_si = nullptr;
	const SettingInfo* button_dz_si = nullptr;
	for (const SettingInfo& si : ci->settings)
	{
		if (std::string_view(si.name) == "Deadzone")
			deadzone_si = &si;
		else if (std::string_view(si.name) == "ButtonDeadzone")
			button_dz_si = &si;
	}
	ASSERT_NE(deadzone_si, nullptr);
	ASSERT_NE(button_dz_si, nullptr);

	MemorySettingsInterface settings;
	settings.SetFloatValue("NA228/Pad1Defaults", "Deadzone", 0.15f);
	settings.SetFloatValue("NA228/Pad2Defaults", "Deadzone", 0.15f);
	settings.SetFloatValue("Pad1", "Deadzone", 0.25f);

	EXPECT_FLOAT_EQ(Pad::GetNA228AppSettingDefaultFloat(settings, "Pad1", *deadzone_si, true), 0.15f);
	EXPECT_FLOAT_EQ(Pad::GetNA228AppSettingDefaultFloat(settings, "Pad2", *deadzone_si, true), 0.15f);
	EXPECT_FLOAT_EQ(Pad::GetNA228AppSettingDefaultFloat(settings, "Pad1", *button_dz_si, true), button_dz_si->FloatDefaultValue());
	EXPECT_FLOAT_EQ(Pad::GetNA228AppSettingDefaultFloat(settings, "Pad1", *deadzone_si, false), deadzone_si->FloatDefaultValue());
	EXPECT_FLOAT_EQ(settings.GetFloatValue("Pad1", "Deadzone", 0.0f), 0.25f);
}

TEST(NetplayProtocolV9, VersionAndIntentionalLeavePolicy)
{
	EXPECT_EQ(Netplay::PROTOCOL_VERSION, 9u);
	EXPECT_TRUE(Netplay::ShouldSendLeaveOnEnd("stopped"));
	EXPECT_FALSE(Netplay::ShouldSendLeaveOnEnd("left"));
	EXPECT_FALSE(Netplay::ShouldSendLeaveOnEnd("desync"));
	EXPECT_FALSE(Netplay::ShouldSendLeaveOnEnd("connection_broke"));
	EXPECT_FALSE(Netplay::ShouldSendLeaveOnEnd("stopped_responding"));
	EXPECT_FALSE(Netplay::ShouldSendLeaveOnEnd("setup_failed"));
	EXPECT_FALSE(Netplay::ShouldSendLeaveOnEnd(""));

	// EndSession sets s_ended before sending Leave; burst eligibility depends on
	// IsLiveMatchSession() + connected + intentional "stopped", not IsActive().
	EXPECT_TRUE(Netplay::ShouldSendLeaveBurst("stopped", true, true));
	EXPECT_FALSE(Netplay::ShouldSendLeaveBurst("stopped", false, true));
	EXPECT_FALSE(Netplay::ShouldSendLeaveBurst("stopped", true, false));
	EXPECT_FALSE(Netplay::ShouldSendLeaveBurst("desync", true, true));
	EXPECT_FALSE(Netplay::ShouldSendLeaveBurst("left", true, true));
}

TEST(NetplayReadyBarrier, AsymmetricLoadLostAckStrayReadyAndFrameZeroInput)
{
	// Case 1: Peer A finishes loading first; Peer B receives Ready(0) before local ready,
	// then finishes loading and sends Ready(1).
	Netplay::ReadyBarrier a;
	Netplay::ReadyBarrier b;

	a.MarkLocalReady();
	EXPECT_FALSE(a.Cleared());

	// B is still loading: receiving A's Ready(0) records peer_ready without acking yet.
	EXPECT_FALSE(b.OnPeerReady(false));
	EXPECT_TRUE(b.peer_ready);
	EXPECT_FALSE(b.Cleared());

	// B finishes loading: clears immediately and sees !peer_acked_local so it sends Ready(1).
	b.MarkLocalReady();
	EXPECT_TRUE(b.Cleared());
	EXPECT_FALSE(b.peer_acked_local);

	// Case 2: Suppose B's Ready(1) is lost and A retransmits Ready(0) after B entered frame 0.
	// B answers the stray Ready(0) with Ready(1).
	EXPECT_TRUE(b.OnPeerReady(false));

	// A receives B's Ready(1) -> clears and does NOT reply (no ack loop).
	EXPECT_FALSE(a.OnPeerReady(true));
	EXPECT_TRUE(a.Cleared());
	EXPECT_TRUE(a.peer_acked_local);

	// Case 3: Duplicate Ready(1) arriving after clearing does not trigger a reply.
	EXPECT_FALSE(a.OnPeerReady(true));
	EXPECT_FALSE(b.OnPeerReady(true));

	// Case 4: Frame-0 Input satisfies peer readiness even if all Ready replies were lost.
	a.Reset();
	EXPECT_FALSE(a.Cleared());
	a.MarkLocalReady();
	EXPECT_FALSE(a.Cleared());
	a.OnPeerInput();
	EXPECT_TRUE(a.Cleared());
	EXPECT_TRUE(a.peer_acked_local);
}

TEST(NetplayReadyBarrier, SimultaneousReadyCompletesWithoutReplyLoop)
{
	Netplay::ReadyBarrier a;
	Netplay::ReadyBarrier b;

	a.MarkLocalReady();
	b.MarkLocalReady();

	// Both receive each other's Ready(0) -> both send Ready(1) and clear.
	EXPECT_TRUE(a.OnPeerReady(false));
	EXPECT_TRUE(b.OnPeerReady(false));
	EXPECT_TRUE(a.Cleared());
	EXPECT_TRUE(b.Cleared());

	// Receiving each other's Ready(1) does not trigger further sends.
	EXPECT_FALSE(a.OnPeerReady(true));
	EXPECT_FALSE(b.OnPeerReady(true));
}
