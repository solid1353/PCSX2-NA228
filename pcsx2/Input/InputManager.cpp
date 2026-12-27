// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Host.h"
#include "ImGui/ImGuiManager.h"
#include "Input/InputManager.h"
#include "Input/InputSource.h"
#include "Netplay.h"
#include "NetplayChat.h"
#include "NetplayTiming.h"
#include "NetplayTrace.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Sio.h"
#include "USB/USB.h"
#include "VMManager.h"
#include "LayeredSettingsInterface.h"

#include "common/Assertions.h"
#include "common/Console.h"
#include "common/StringUtil.h"
#include "common/Timer.h"

#include "IconsPromptFont.h"

#include "fmt/format.h"

#include <array>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <variant>
#include <vector>

// ------------------------------------------------------------------------
// Constants
// ------------------------------------------------------------------------

enum : u32
{
	MAX_KEYS_PER_BINDING = 4,
	MAX_MOTORS_PER_PAD = 2,
	FIRST_EXTERNAL_INPUT_SOURCE = static_cast<u32>(InputSourceType::Pointer) + 1u,
	LAST_EXTERNAL_INPUT_SOURCE = static_cast<u32>(InputSourceType::Count),
};

// ------------------------------------------------------------------------
// Event Handler Type
// ------------------------------------------------------------------------
// This class acts as an adapter to convert from normalized values to
// binary values when the callback is a binary/button handler. That way
// you don't need to convert float->bool in your callbacks.
using InputEventHandler = std::variant<InputAxisEventHandler, InputButtonEventHandler>;

// ------------------------------------------------------------------------
// Binding Type
// ------------------------------------------------------------------------
// This class tracks both the keys which make it up (for chords), as well
// as the state of all buttons. For button callbacks, it's fired when
// all keys go active, and for axis callbacks, when all are active and
// the value changes.

struct InputBinding
{
	InputBindingKey keys[MAX_KEYS_PER_BINDING] = {};
	InputEventHandler handler;
	u8 num_keys = 0;
	u8 full_mask = 0;
	u8 current_mask = 0;
	float axis_values[MAX_KEYS_PER_BINDING] = {};
	float last_axis_value = 0.0f;
	// Keyboard pad inputs only: keys a hotkey chord took while they were held, which press nothing here until
	// released, so Enter stays off Start after Alt+Enter whichever key lifts first.
	u8 consumed_mask = 0;
};

struct PadVibrationBinding
{
	struct Motor
	{
		InputBindingKey binding;
		u64 last_update_time;
		InputSource* source;
		float last_intensity;
	};

	u32 pad_index = 0;
	Motor motors[MAX_MOTORS_PER_PAD] = {};

	/// Returns true if the two motors are bound to the same host motor.
	__fi bool AreMotorsCombined() const { return motors[0].binding == motors[1].binding; }

	/// Returns the intensity when both motors are combined.
	__fi float GetCombinedIntensity() const { return std::max(motors[0].last_intensity, motors[1].last_intensity); }
};

// ------------------------------------------------------------------------
// Forward Declarations (for static qualifier)
// ------------------------------------------------------------------------
namespace InputManager
{
	static std::shared_ptr<InputBinding> ParseBinding(const std::string_view binding, const InputEventHandler& handler);
	static void ClearSource(InputBindingKey key, bool cancel);
	static std::optional<InputBindingKey> ParseHostKeyboardKey(const std::string_view source, const std::string_view sub_binding);
	static std::optional<InputBindingKey> ParsePointerKey(const std::string_view source, const std::string_view sub_binding);

	static TinyString ConvertKeyboardKeyToString(InputBindingKey key, bool display = false);
	static TinyString ConvertPointerKeyToString(InputBindingKey key, bool display = false);

	static bool SplitBinding(const std::string_view binding, std::string_view* source, std::string_view* sub_binding);
	static void PrettifyInputBindingPart(const std::string_view binding, SmallString& ret, bool& changed, bool use_icons);
	static std::shared_ptr<InputBinding> AddBinding(const std::string_view binding, const InputEventHandler& handler);
	// Will also apply SDL2-SDL3 migrations and update the provided section & key
	static void AddBindings(const std::vector<std::string>& bindings, const InputEventHandler& handler,
		InputBindingInfo::Type binding_type, SettingsInterface& si, const char* section, const char* key, bool is_profile);
	static bool ParseBindingAndGetSource(const std::string_view binding, InputBindingKey* key, InputSource** source);

	static bool IsAxisHandler(const InputEventHandler& handler);
	static bool IsKeyboardAxisBinding(const InputBinding* binding);
	static bool IsShadowedByActiveChord(const InputBinding* binding);
	static float ApplySingleBindingScale(float sensitivity, float deadzone, float value);

	static void AddHotkeyBindings(SettingsInterface& si, bool is_profile);
	static void AddPadBindings(SettingsInterface& si, u32 pad, bool is_profile, SettingsInterface* nav_si);
	static void AddUSBBindings(SettingsInterface& si, u32 port, bool is_profile);
	static void UpdateContinuedVibration();
	static void GenerateRelativeMouseEvents();

	static bool DoEventHook(InputBindingKey key, float value);
	static bool PreprocessEvent(InputBindingKey key, float value, GenericInputBinding generic_key,
		GenericInputBinding axis_neg_key, GenericInputBinding axis_pos_key);
	static bool ProcessEvent(InputBindingKey key, float value, bool skip_button_handlers);

	template <typename T>
	static void UpdateInputSourceState(SettingsInterface& si, std::unique_lock<std::mutex>& settings_lock, InputSourceType type);
} // namespace InputManager

// ------------------------------------------------------------------------
// Local Variables
// ------------------------------------------------------------------------

// This is a multimap containing any binds related to the specified key.
using BindingMap = std::unordered_multimap<InputBindingKey, std::shared_ptr<InputBinding>, InputBindingKeyHash>;
using VibrationBindingArray = std::vector<PadVibrationBinding>;
static BindingMap s_binding_map;
static bool s_physical_input_disabled = false;
static VibrationBindingArray s_pad_vibration_array;
static std::mutex s_binding_map_write_lock;
static std::mutex s_host_event_mutex;
struct HostEvent
{
	InputBindingKey key;
	float value;
	NetplayChat::Key data;
	bool focus_loss = false;
};
static std::vector<HostEvent> s_host_event_queue;
static std::vector<std::pair<std::shared_ptr<InputBinding>, s32>> s_deferred_hotkeys;
static bool s_defer_hotkey_handlers = false;

// Reverse lookups for controller navigation; user bindings take priority over static defaults.
using ControllerButtonGenericMap = std::unordered_map<InputBindingKey, GenericInputBinding, InputBindingKeyHash>;
static ControllerButtonGenericMap s_controller_button_generic_map;

using ControllerAxisGenericMap = std::unordered_map<InputBindingKey, std::array<GenericInputBinding, 2>, InputBindingKeyHash>;
static ControllerAxisGenericMap s_controller_axis_generic_map;

// Keyboard keys bound alone to a pad button, so Big Picture takes them as that button on a controller; the first
// pad's binding wins when two pads share a key. The keys pressed that way, so their release reaches Big Picture
// even after it lets go of the keyboard.
static ControllerButtonGenericMap s_keyboard_generic_map;
static std::vector<std::pair<InputBindingKey, GenericInputBinding>> s_keyboard_generic_held;

// Hooks/intercepting (for setting bindings)
static std::mutex m_event_intercept_mutex;
static InputInterceptHook::Callback m_event_intercept_callback;

// Input sources. Keyboard/mouse don't exist here.
static std::array<std::unique_ptr<InputSource>, static_cast<u32>(InputSourceType::Count)> s_input_sources;

// Layout preference for gamepad controller glyphs.
static std::atomic<InputLayout> s_gamepad_icon_preference = InputLayout::Unknown;

// ------------------------------------------------------------------------
// Hotkeys
// ------------------------------------------------------------------------
// Chat chords have their own masks: an inactive action must never shadow a game binding,
// and the longest matching chord must win before the first key reaches the game or editor.
namespace
{
	struct ChatBinding
	{
		std::shared_ptr<InputBinding> binding;
		std::string chord;
		NetplayChat::Action action;
	};
	struct HeldKey
	{
		InputBindingKey key;
		bool consumed = false;
		bool repeat = false;
	};
	static std::vector<ChatBinding> s_chat_bindings;
	static std::vector<HeldKey> s_held;
	static void ActivateChat(NetplayChat::Action action);
}

BEGIN_HOTKEY_LIST(s_chat_hotkeys)
DEFINE_HOTKEY("NetplayOpenChat", TRANSLATE_NOOP("Hotkeys", "Netplay"), TRANSLATE_NOOP("Hotkeys", "Open chat"),
	[](s32 pressed) { if (pressed > 0) ActivateChat(NetplayChat::Action::Open); })
DEFINE_HOTKEY("NetplayCloseChat", TRANSLATE_NOOP("Hotkeys", "Netplay"), TRANSLATE_NOOP("Hotkeys", "Close chat"),
	[](s32 pressed) { if (pressed > 0) ActivateChat(NetplayChat::Action::Close); })
DEFINE_HOTKEY("NetplayToggleChat", TRANSLATE_NOOP("Hotkeys", "Netplay"), TRANSLATE_NOOP("Hotkeys", "Toggle chat"),
	[](s32 pressed) { if (pressed > 0) ActivateChat(NetplayChat::Action::Toggle); })
DEFINE_HOTKEY("NetplayToggleChatNotifications", TRANSLATE_NOOP("Hotkeys", "Netplay"), TRANSLATE_NOOP("Hotkeys", "Toggle chat notifications"),
	[](s32 pressed) { if (pressed > 0) ActivateChat(NetplayChat::Action::Notifications); })
END_HOTKEY_LIST()

static const HotkeyInfo* const s_hotkey_list[] = {g_common_hotkeys, g_gs_hotkeys, g_host_hotkeys, s_chat_hotkeys};

namespace
{
	struct NA228AppHotkey
	{
		const char* name;
		const char* display_name;
		std::array<const char*, 2> defaults;
	};
} // namespace

// Run by the NA2.28 app, the hotkeys a player gets, in the order its Hotkeys window lists them, under the names it
// gives them, with the inputs a new settings file or Restore Defaults binds them to.
static constexpr NA228AppHotkey s_na228_app_hotkeys[] = {
	{"NetplayOpenChat", TRANSLATE_NOOP("Hotkeys", "Open chat"), {"Keyboard/T"}},
	{"NetplayCloseChat", TRANSLATE_NOOP("Hotkeys", "Close chat"), {"Keyboard/Escape"}},
	{"NetplayToggleChat", TRANSLATE_NOOP("Hotkeys", "Toggle chat"), {"Keyboard/Alt & Keyboard/T"}},
	{"NetplayToggleChatNotifications", TRANSLATE_NOOP("Hotkeys", "Toggle chat notifications"), {"Keyboard/Alt & Keyboard/H"}},
	{"OpenPauseMenu", TRANSLATE_NOOP("Hotkeys", "Open pause menu"), {"Keyboard/Escape", "SDL-0/Guide"}},
	{"ShutdownVM", TRANSLATE_NOOP("Hotkeys", "Close game"), {"Keyboard/Alt & Keyboard/F4"}},
	{"ToggleFullscreen", TRANSLATE_NOOP("Hotkeys", "Full screen"), {"Keyboard/Alt & Keyboard/Return"}},
	{"RecenterDisplay", TRANSLATE_NOOP("Hotkeys", "Recenter display"), {"Keyboard/Control & Keyboard/W"}},
	{"Screenshot", TRANSLATE_NOOP("Hotkeys", "Screenshot"), {"Keyboard/F8"}},
	{"Mute", TRANSLATE_NOOP("Hotkeys", "Mute"), {"Keyboard/0"}},
	{"IncreaseVolume", TRANSLATE_NOOP("Hotkeys", "Volume up"), {"Keyboard/Equal"}},
	{"DecreaseVolume", TRANSLATE_NOOP("Hotkeys", "Volume down"), {"Keyboard/Minus"}},
	{"SaveStateToSlot", TRANSLATE_NOOP("Hotkeys", "Save state"), {"Keyboard/F1"}},
	{"LoadStateFromSlot", TRANSLATE_NOOP("Hotkeys", "Load state"), {"Keyboard/F3"}},
	{"NextSaveStateSlot", TRANSLATE_NOOP("Hotkeys", "Next save slot"), {"Keyboard/F2"}},
	{"PreviousSaveStateSlot", TRANSLATE_NOOP("Hotkeys", "Previous save slot"), {"Keyboard/Shift & Keyboard/F2"}},
	{"TogglePause", TRANSLATE_NOOP("Hotkeys", "Pause"), {"Keyboard/Space"}},
	{"ToggleFrameLimit", TRANSLATE_NOOP("Hotkeys", "Frame limit"), {}},
	{"ToggleTurbo", TRANSLATE_NOOP("Hotkeys", "Turbo"), {}},
	{"HoldTurbo", TRANSLATE_NOOP("Hotkeys", "Hold turbo"), {}},
	{"ToggleSlowMotion", TRANSLATE_NOOP("Hotkeys", "Slow motion"), {}},
	{"FrameAdvance", TRANSLATE_NOOP("Hotkeys", "Frame advance"), {}},
	{"IncreaseSpeed", TRANSLATE_NOOP("Hotkeys", "Target speed up"), {}},
	{"DecreaseSpeed", TRANSLATE_NOOP("Hotkeys", "Target speed down"), {}},
};

// ------------------------------------------------------------------------
// Tracking host mouse movement and turning into relative events
// 4 axes: pointer left/right, wheel vertical/horizontal. Last/Next/Normalized.
// ------------------------------------------------------------------------
static constexpr const std::array<const char*, static_cast<u8>(InputPointerAxis::Count)> s_pointer_axis_setting_names = {
	{"X", "Y", "WheelX", "WheelY"}};
static constexpr const std::array<const char*, static_cast<u8>(InputPointerAxis::Count)> s_pointer_axis_names = {
	{"X", "Y", "Wheel X", "Wheel Y"}};
static constexpr const std::array<const char*, 3> s_pointer_button_setting_names = {{"LeftButton", "RightButton", "MiddleButton"}};
static constexpr const std::array<const char*, 3> s_pointer_button_names = {{"Left Button", "Right Button", "Middle Button"}};

struct PointerAxisState
{
	std::atomic<s32> delta;
	float last_value;
};
static std::array<std::array<float, static_cast<u8>(InputPointerAxis::Count)>, InputManager::MAX_POINTER_DEVICES> s_host_pointer_positions;
static std::array<std::array<PointerAxisState, static_cast<u8>(InputPointerAxis::Count)>, InputManager::MAX_POINTER_DEVICES>
	s_pointer_state;
static std::array<float, 2> s_pointer_axis_speed;
static std::array<float, 2> s_pointer_axis_dead_zone;
static std::array<float, 2> s_pointer_axis_range;
static std::array<float, 2> s_pointer_pos = {0.0f, 0.0f};
static float s_pointer_inertia = 0.0f;

using PointerMoveCallback = std::function<void(InputBindingKey key, float value)>;
using KeyboardEventCallback = std::function<void(InputBindingKey key, float value)>;
static std::vector<KeyboardEventCallback> s_keyboard_event_callbacks;
static std::vector<std::pair<u32, PointerMoveCallback>> s_pointer_move_callbacks;

// ------------------------------------------------------------------------
// Binding Parsing
// ------------------------------------------------------------------------

std::vector<std::string_view> InputManager::SplitChord(const std::string_view binding)
{
	std::vector<std::string_view> parts;

	// under an if for RVO
	if (!binding.empty())
	{
		std::string_view::size_type last = 0;
		std::string_view::size_type next;
		while ((next = binding.find('&', last)) != std::string_view::npos)
		{
			if (last != next)
			{
				std::string_view part(StringUtil::StripWhitespace(binding.substr(last, next - last)));
				if (!part.empty())
					parts.push_back(std::move(part));
			}
			last = next + 1;
		}
		if (last < (binding.size() - 1))
		{
			std::string_view part(StringUtil::StripWhitespace(binding.substr(last)));
			if (!part.empty())
				parts.push_back(std::move(part));
		}
	}

	return parts;
}

bool InputManager::SplitBinding(const std::string_view binding, std::string_view* source, std::string_view* sub_binding)
{
	const std::string_view::size_type slash_pos = binding.find('/');
	if (slash_pos == std::string_view::npos)
	{
		Console.Warning("Malformed binding: '%.*s'", static_cast<int>(binding.size()), binding.data());
		return false;
	}

	*source = std::string_view(binding).substr(0, slash_pos);
	*sub_binding = std::string_view(binding).substr(slash_pos + 1);
	return true;
}

std::optional<InputBindingKey> InputManager::ParseInputBindingKey(const std::string_view binding)
{
	std::string_view source, sub_binding;
	if (!SplitBinding(binding, &source, &sub_binding))
		return std::nullopt;

	// lameee, string matching
	if (source.starts_with("Keyboard"))
	{
		return ParseHostKeyboardKey(source, sub_binding);
	}
	else if (source.starts_with("Pointer"))
	{
		return ParsePointerKey(source, sub_binding);
	}
	else
	{
		for (u32 i = FIRST_EXTERNAL_INPUT_SOURCE; i < LAST_EXTERNAL_INPUT_SOURCE; i++)
		{
			if (s_input_sources[i]->IsInitialized())
			{
				std::optional<InputBindingKey> key = s_input_sources[i]->ParseKeyString(source, sub_binding);
				if (key.has_value())
					return key;
			}
		}
	}

	return std::nullopt;
}

bool InputManager::ParseBindingAndGetSource(const std::string_view binding, InputBindingKey* key, InputSource** source)
{
	std::string_view source_string, sub_binding;
	if (!SplitBinding(binding, &source_string, &sub_binding))
		return false;

	for (u32 i = FIRST_EXTERNAL_INPUT_SOURCE; i < LAST_EXTERNAL_INPUT_SOURCE; i++)
	{
		if (s_input_sources[i]->IsInitialized())
		{
			std::optional<InputBindingKey> parsed_key = s_input_sources[i]->ParseKeyString(source_string, sub_binding);
			if (parsed_key.has_value())
			{
				*key = parsed_key.value();
				*source = s_input_sources[i].get();
				return true;
			}
		}
	}

	return false;
}

TinyString InputManager::ConvertKeyboardKeyToString(InputBindingKey key, bool display)
{
	TinyString ret;

	if (key.source_type == InputSourceType::Keyboard)
	{
		const std::optional<std::string> str(ConvertHostKeyboardCodeToString(key.data));
		if (str.has_value() && !str->empty())
		{
			if (display)
				// Keyboard keys arn't spaced out for display yet
				ret.format("Keyboard {}", str->c_str());
			else
				ret.format("Keyboard/{}", str->c_str());
		}
	}

	return ret;
}

TinyString InputManager::ConvertPointerKeyToString(InputBindingKey key, bool display)
{
	TinyString ret;

	if (key.source_type == InputSourceType::Pointer)
	{
		if (key.source_subtype == InputSubclass::PointerButton)
		{
			if (display)
			{
				if (key.data < s_pointer_button_setting_names.size())
					ret.format("Pointer-{} {}", u32{key.source_index}, s_pointer_button_names[key.data]);
				else
					ret.format("Pointer-{} Button{}", u32{key.source_index}, key.data + 1);
			}
			else
			{
				if (key.data < s_pointer_button_setting_names.size())
					ret.format("Pointer-{}/{}", u32{key.source_index}, s_pointer_button_setting_names[key.data]);
				else
					ret.format("Pointer-{}/Button{}", u32{key.source_index}, key.data);
			}
		}
		else if (key.source_subtype == InputSubclass::PointerAxis)
		{
			if (display)
				ret.format("Pointer-{} {}{:c}", u32{key.source_index}, s_pointer_axis_names[key.data],
					key.modifier == InputModifier::Negate ? '-' : '+');
			else
				ret.format("Pointer-{}/{}{:c}", u32{key.source_index}, s_pointer_axis_setting_names[key.data],
					key.modifier == InputModifier::Negate ? '-' : '+');
		}
	}

	return ret;
}

std::string InputManager::ConvertInputBindingKeyToString(InputBindingInfo::Type binding_type, InputBindingKey key, bool migration)
{
	if (binding_type == InputBindingInfo::Type::Pointer || binding_type == InputBindingInfo::Type::Device)
	{
		// pointer and device bindings don't have a data part
		if (key.source_type == InputSourceType::Keyboard)
		{
			return "Keyboard";
		}
		else if (key.source_type == InputSourceType::Pointer)
		{
			return GetPointerDeviceName(key.data);
		}
		else if (key.source_type < InputSourceType::Count && s_input_sources[static_cast<u32>(key.source_type)])
		{
			// This assumes that it always follows the Type/Binding form.
			std::string keystr(s_input_sources[static_cast<u32>(key.source_type)]->ConvertKeyToString(key));
			std::string::size_type pos = keystr.find('/');
			if (pos != std::string::npos)
				keystr.erase(pos);
			return keystr;
		}
	}
	else
	{
		if (key.source_type == InputSourceType::Keyboard)
		{
			return std::string(ConvertKeyboardKeyToString(key));
		}
		else if (key.source_type == InputSourceType::Pointer)
		{
			return std::string(ConvertPointerKeyToString(key));
		}
		else if (key.source_type < InputSourceType::Count && s_input_sources[static_cast<u32>(key.source_type)])
		{
			return std::string(s_input_sources[static_cast<u32>(key.source_type)]->ConvertKeyToString(key, false, migration));
		}
	}

	return {};
}

std::string InputManager::ConvertInputBindingKeysToString(InputBindingInfo::Type binding_type, const InputBindingKey* keys, size_t num_keys, bool migration)
{
	// can't have a chord of devices/pointers
	if (binding_type == InputBindingInfo::Type::Pointer || binding_type == InputBindingInfo::Type::Device)
	{
		// so only take the first
		if (num_keys > 0)
			return ConvertInputBindingKeyToString(binding_type, keys[0], migration);
	}

	std::stringstream ss;
	for (size_t i = 0; i < num_keys; i++)
	{
		const std::string keystr(ConvertInputBindingKeyToString(binding_type, keys[i], migration));
		if (keystr.empty())
			return std::string();

		if (i > 0)
			ss << " & ";

		ss << keystr;
	}

	return ss.str();
}

bool InputManager::PrettifyInputBinding(SmallStringBase& binding, bool use_icons)
{
	if (binding.empty())
		return false;

	const std::string_view binding_view = binding.view();

	SmallString ret;
	bool changed = false;

	std::string_view::size_type last = 0;
	std::string_view::size_type next;
	while ((next = binding_view.find('&', last)) != std::string_view::npos)
	{
		if (last != next)
		{
			const std::string_view part = StringUtil::StripWhitespace(binding_view.substr(last, next - last));
			if (!part.empty())
			{
				if (!ret.empty())
					ret.append(" + ");
				PrettifyInputBindingPart(part, ret, changed, use_icons);
			}
		}
		last = next + 1;
	}
	if (last < (binding_view.size() - 1))
	{
		const std::string_view part = StringUtil::StripWhitespace(binding_view.substr(last));
		if (!part.empty())
		{
			if (!ret.empty())
				ret.append(" + ");
			PrettifyInputBindingPart(part, ret, changed, use_icons);
		}
	}

	if (changed)
		binding = ret;

	return changed;
}

void InputManager::SetGamepadIconPreference(InputLayout layout)
{
	s_gamepad_icon_preference.store(layout, std::memory_order_relaxed);
}

InputLayout InputManager::GetGamepadIconPreference()
{
	return s_gamepad_icon_preference.load(std::memory_order_relaxed);
}

void InputManager::PrettifyInputBindingPart(const std::string_view binding, SmallString& ret, bool& changed, bool use_icons)
{
	std::string_view source, sub_binding;
	if (!SplitBinding(binding, &source, &sub_binding))
		return;

	// lameee, string matching
	if (source.starts_with("Keyboard"))
	{
		std::optional<InputBindingKey> key = ParseHostKeyboardKey(source, sub_binding);
		if (key.has_value())
		{
			if (use_icons)
			{
				const char* icon = ConvertHostKeyboardCodeToIcon(key->data);
				if (icon)
				{
					ret.append(icon);
					changed = true;
					return;
				}
				else
				{
					ret.append(ConvertKeyboardKeyToString(key.value(), true));
					changed = true;
					return;
				}
			}
			else
			{
				ret.append(ConvertKeyboardKeyToString(key.value(), true));
				changed = true;
				return;
			}
		}
	}
	else if (source.starts_with("Pointer"))
	{
		const std::optional<InputBindingKey> key = ParsePointerKey(source, sub_binding);
		if (key.has_value())
		{
			if (use_icons && key->source_subtype == InputSubclass::PointerButton)
			{
				static constexpr const char* button_icons[] = {
					ICON_PF_MOUSE_BUTTON_1,
					ICON_PF_MOUSE_BUTTON_2,
					ICON_PF_MOUSE_BUTTON_3,
					ICON_PF_MOUSE_BUTTON_4,
					ICON_PF_MOUSE_BUTTON_5,
				};
				if (key->data < std::size(button_icons))
					ret.append(button_icons[key->data]);
				else
					ret.append(ConvertPointerKeyToString(key.value(), true));
			}
			else
				ret.append(ConvertPointerKeyToString(key.value(), true));

			changed = true;
			return;
		}
	}
	else
	{
		for (u32 i = FIRST_EXTERNAL_INPUT_SOURCE; i < LAST_EXTERNAL_INPUT_SOURCE; i++)
		{
			// We call ConvertKeyToIcon/String() even on disabled sources
			// This ensures consistant appearance between enabled and disabled sources
			if (s_input_sources[i])
			{
				std::optional<InputBindingKey> key = s_input_sources[i]->ParseKeyString(source, sub_binding);
				if (key.has_value())
				{
					if (use_icons)
					{
						const TinyString icon = s_input_sources[i]->ConvertKeyToIcon(key.value());
						if (!icon.empty())
							ret.append(icon);
						else
							ret.append(s_input_sources[i]->ConvertKeyToString(key.value(), true));
					}
					else
						ret.append(s_input_sources[i]->ConvertKeyToString(key.value(), true));

					changed = true;
					return;
				}
			}
		}
	}

	ret.append(binding);
}


std::shared_ptr<InputBinding> InputManager::ParseBinding(const std::string_view binding, const InputEventHandler& handler)
{
	std::shared_ptr<InputBinding> ibinding;
	const std::vector<std::string_view> chord_bindings(SplitChord(binding));

	for (const std::string_view& chord_binding : chord_bindings)
	{
		std::optional<InputBindingKey> key = ParseInputBindingKey(chord_binding);
		if (!key.has_value())
		{
			Console.WriteLn(fmt::format("Invalid binding: '{}'", binding));
			ibinding.reset();
			break;
		}

		if (!ibinding)
		{
			ibinding = std::make_shared<InputBinding>();
			ibinding->handler = handler;
		}

		if (ibinding->num_keys == MAX_KEYS_PER_BINDING)
		{
			Console.WriteLn(fmt::format("Too many chord parts, max is {} ({})", static_cast<u32>(MAX_KEYS_PER_BINDING), binding));
			ibinding.reset();
			break;
		}

		ibinding->keys[ibinding->num_keys] = key.value();
		ibinding->full_mask |= (static_cast<u8>(1) << ibinding->num_keys);
		ibinding->num_keys++;
	}

	return ibinding;
}

std::shared_ptr<InputBinding> InputManager::AddBinding(const std::string_view binding, const InputEventHandler& handler)
{
	auto ibinding = ParseBinding(binding, handler);
	if (!ibinding)
		return nullptr;

	// plop it in the input map for all the keys
	for (u32 i = 0; i < ibinding->num_keys; i++)
		s_binding_map.emplace(ibinding->keys[i].MaskDirection(), ibinding);

	return ibinding;
}

void InputManager::AddBindings(const std::vector<std::string>& bindings, const InputEventHandler& handler,
	InputBindingInfo::Type binding_type, SettingsInterface& si, const char* section, const char* key, bool is_profile)
{
	std::vector<std::shared_ptr<InputBinding>> ibindings;

	bool migrate = false;
	for (const std::string& binding : bindings)
	{
		std::shared_ptr<InputBinding> ibinding = AddBinding(binding, handler);
		ibindings.push_back(ibinding);

		if (ibinding)
		{
			// Check for SDL2-3 migrations
			for (u32 i = 0; i < ibinding->num_keys; i++)
			{
				if (ibinding->keys[i].needs_migration)
					migrate = true;
			}
		}
	}

	// Save migrations
	if (migrate)
	{
		std::vector<std::string> new_bindings;
		new_bindings.reserve(bindings.size());

		for (size_t i = 0; i < bindings.size(); i++)
		{
			if (ibindings[i])
				new_bindings.push_back(ConvertInputBindingKeysToString(binding_type, ibindings[i]->keys, ibindings[i]->num_keys, true));
			else
				// Retain invalid bindings as is
				new_bindings.push_back(bindings[i]);
		}

		if (is_profile)
		{
			// INISettingsInterface, can just update directly
			si.SetStringList(section, key, new_bindings);
			si.Save();
		}
		else
		{
			// LayeredSettingsInterface, Need to find which layer our binding came from
			LayeredSettingsInterface& lsi = static_cast<LayeredSettingsInterface&>(si);
			for (u32 i = 0; i < LayeredSettingsInterface::NUM_LAYERS; i++)
			{
				SettingsInterface* layer = lsi.GetLayer(static_cast<LayeredSettingsInterface::Layer>(i));
				if (layer && layer->GetStringList(section, key) == bindings)
				{
					// Layer found, update settings
					layer->SetStringList(section, key, new_bindings);
					layer->Save();
				}
			}
		}
	}
}

// ------------------------------------------------------------------------
// Key Decoders
// ------------------------------------------------------------------------

InputBindingKey InputManager::MakeHostKeyboardKey(u32 key_code)
{
	InputBindingKey key = {};
	key.source_type = InputSourceType::Keyboard;
	key.data = key_code;
	return key;
}

InputBindingKey InputManager::MakePointerButtonKey(u32 index, u32 button_index)
{
	InputBindingKey key = {};
	key.source_index = index;
	key.source_type = InputSourceType::Pointer;
	key.source_subtype = InputSubclass::PointerButton;
	key.data = button_index;
	return key;
}

InputBindingKey InputManager::MakePointerAxisKey(u32 index, InputPointerAxis axis)
{
	InputBindingKey key = {};
	key.data = static_cast<u32>(axis);
	key.source_index = index;
	key.source_type = InputSourceType::Pointer;
	key.source_subtype = InputSubclass::PointerAxis;
	return key;
}

// ------------------------------------------------------------------------
// Bind Encoders
// ------------------------------------------------------------------------

static std::array<const char*, static_cast<u32>(InputSourceType::Count)> s_input_class_names = {{
	"Keyboard",
	"Mouse",
	"SDL",
#ifdef _WIN32
	"DInput",
	"XInput",
#endif
}};

InputSource* InputManager::GetInputSourceInterface(InputSourceType type)
{
	return s_input_sources[static_cast<u32>(type)].get();
}

const char* InputManager::InputSourceToString(InputSourceType clazz)
{
	return s_input_class_names[static_cast<u32>(clazz)];
}

bool InputManager::GetInputSourceDefaultEnabled(InputSourceType type)
{
	switch (type)
	{
		case InputSourceType::Keyboard:
		case InputSourceType::Pointer:
		case InputSourceType::SDL:
			return true;

#ifdef _WIN32
		case InputSourceType::DInput:
			return false;

		case InputSourceType::XInput:
			return false;
#endif

		default:
			return false;
	}
}

std::optional<InputSourceType> InputManager::ParseInputSourceString(const std::string_view str)
{
	for (u32 i = 0; i < static_cast<u32>(InputSourceType::Count); i++)
	{
		if (str == s_input_class_names[i])
			return static_cast<InputSourceType>(i);
	}

	return std::nullopt;
}

std::optional<InputBindingKey> InputManager::ParseHostKeyboardKey(const std::string_view source, const std::string_view sub_binding)
{
	if (source != "Keyboard")
		return std::nullopt;

	const std::optional<s32> code = ConvertHostKeyboardStringToCode(sub_binding);
	if (!code.has_value())
		return std::nullopt;

	InputBindingKey key = {};
	key.source_type = InputSourceType::Keyboard;
	key.data = static_cast<u32>(code.value());
	return key;
}

std::optional<InputBindingKey> InputManager::ParsePointerKey(const std::string_view source, const std::string_view sub_binding)
{
	const std::optional<s32> pointer_index = StringUtil::FromChars<s32>(source.substr(8));
	if (!pointer_index.has_value() || pointer_index.value() < 0)
		return std::nullopt;

	InputBindingKey key = {};
	key.source_type = InputSourceType::Pointer;
	key.source_index = static_cast<u32>(pointer_index.value());

	if (sub_binding.starts_with("Button"))
	{
		const std::optional<s32> button_number = StringUtil::FromChars<s32>(sub_binding.substr(6));
		if (!button_number.has_value() || button_number.value() < 0)
			return std::nullopt;

		key.source_subtype = InputSubclass::PointerButton;
		key.data = static_cast<u32>(button_number.value());
		return key;
	}

	for (u32 i = 0; i < s_pointer_axis_setting_names.size(); i++)
	{
		if (sub_binding.starts_with(s_pointer_axis_setting_names[i]))
		{
			key.source_subtype = InputSubclass::PointerAxis;
			key.data = i;

			const std::string_view dir_part(sub_binding.substr(std::strlen(s_pointer_axis_setting_names[i])));
			if (dir_part == "+")
				key.modifier = InputModifier::None;
			else if (dir_part == "-")
				key.modifier = InputModifier::Negate;
			else
				return std::nullopt;

			return key;
		}
	}

	for (u32 i = 0; i < s_pointer_button_setting_names.size(); i++)
	{
		if (sub_binding == s_pointer_button_setting_names[i])
		{
			key.source_subtype = InputSubclass::PointerButton;
			key.data = i;
			return key;
		}
	}

	return std::nullopt;
}

std::optional<u32> InputManager::GetIndexFromPointerBinding(const std::string_view source)
{
	if (!source.starts_with("Pointer-"))
		return std::nullopt;

	const std::optional<s32> pointer_index = StringUtil::FromChars<s32>(source.substr(8));
	if (!pointer_index.has_value() || pointer_index.value() < 0)
		return std::nullopt;

	return static_cast<u32>(pointer_index.value());
}

std::string InputManager::GetPointerDeviceName(u32 pointer_index)
{
	return fmt::format("Pointer-{}", pointer_index);
}

// ------------------------------------------------------------------------
// Binding Enumeration
// ------------------------------------------------------------------------

float InputManager::ApplySingleBindingScale(float scale, float deadzone, float value)
{
	const float svalue = std::clamp(value * scale, 0.0f, 1.0f);
	return (deadzone > 0.0f && svalue < deadzone) ? 0.0f : svalue;
}

// Run by the NA2.28 app, whether a hotkey works in the game as it plays now. A live match keeps to what doesn't touch
// the match: closing it, the window, screenshots and the volume, and in development dumping its state. A replay offers
// everything but loading a state, which wouldn't keep to the recording.
static bool NA228AppHotkeyWorks(const char* name)
{
	if (Netplay::IsLiveMatch())
	{
		static constexpr const char* LIVE_MATCH_HOTKEYS[] = {"ShutdownVM", "ToggleFullscreen", "RecenterDisplay",
			"Screenshot", "Mute", "IncreaseVolume", "DecreaseVolume", "NetplayOpenChat", "NetplayCloseChat",
			"NetplayToggleChat", "NetplayToggleChatNotifications"};
		for (const char* live : LIVE_MATCH_HOTKEYS)
		{
			if (std::strcmp(name, live) == 0)
				return true;
		}
		return std::strcmp(name, "SaveStateToSlot") == 0 && Host::GetBoolSettingValue("NA228", "Development", false);
	}
	return !Netplay::IsReplaySession() || std::strcmp(name, "LoadStateFromSlot") != 0;
}

// Where a state can be saved but not loaded, in a replay or a live match in development, saving is called dumping.
static bool NA228AppDumpsStates()
{
	return Netplay::IsReplaySession() || (Netplay::IsLiveMatch() && Host::GetBoolSettingValue("NA228", "Development", false));
}

// Run by the NA2.28 app, each hotkey PCSX2 defines that the app offers, under the app's name for it, with saving a
// state called dumping where dumps.
static const std::vector<HotkeyInfo>& NA228AppHotkeyInfos(bool dumps)
{
	static const auto make = [](bool dumping) {
		std::vector<HotkeyInfo> infos;
		for (const NA228AppHotkey& app_hotkey : s_na228_app_hotkeys)
		{
			for (const HotkeyInfo* hotkey_list : s_hotkey_list)
			{
				for (const HotkeyInfo* hotkey = hotkey_list; hotkey->name != nullptr; hotkey++)
				{
					if (std::strcmp(hotkey->name, app_hotkey.name) != 0)
						continue;
					const char* display_name = (dumping && std::strcmp(hotkey->name, "SaveStateToSlot") == 0) ?
												   TRANSLATE_NOOP("Hotkeys", "Dump state") :
												   app_hotkey.display_name;
					infos.push_back({hotkey->name, hotkey->category, display_name, hotkey->handler});
				}
			}
		}
		return infos;
	};
	static const std::vector<HotkeyInfo> s_saving = make(false);
	static const std::vector<HotkeyInfo> s_dumping = make(true);
	return dumps ? s_dumping : s_saving;
}

std::vector<const HotkeyInfo*> InputManager::GetHotkeyList()
{
	std::vector<const HotkeyInfo*> ret;
	if (Host::RunByNA228App())
	{
		// The Hotkeys window lists the hotkeys that work in the game as it plays now.
		for (const HotkeyInfo& hotkey : NA228AppHotkeyInfos(NA228AppDumpsStates()))
		{
			if (NA228AppHotkeyWorks(hotkey.name) &&
				(std::string_view(hotkey.category) != "Netplay" || !Netplay::IsLiveMatch() || NetplayChat::Enabled()))
				ret.push_back(&hotkey);
		}
		return ret;
	}

	for (const HotkeyInfo* hotkey_list : s_hotkey_list)
	{
		for (const HotkeyInfo* hotkey = hotkey_list; hotkey->name != nullptr; hotkey++)
			ret.push_back(hotkey);
	}
	return ret;
}

const HotkeyInfo* InputManager::GetHotkeyInfo(std::string_view name)
{
	for (const HotkeyInfo* hotkey_list : s_hotkey_list)
	{
		for (const HotkeyInfo* hotkey = hotkey_list; hotkey->name; hotkey++)
		{
			if (name == hotkey->name)
				return hotkey;
		}
	}
	return nullptr;
}

std::vector<std::string> InputManager::GetHotkeyBindings(SettingsInterface& si, const HotkeyInfo& hotkey)
{
	std::vector<std::string> bindings = si.GetStringList(GetHotkeyConfigSection(hotkey).c_str(), hotkey.name);
	std::erase(bindings, std::string());
	return bindings;
}

std::string InputManager::GetActiveChatShortcut(bool use_icons)
{
	std::string raw;
	{
		std::unique_lock lock(s_binding_map_write_lock);
		const auto find_action = [](NetplayChat::Action action) -> std::string {
			for (const ChatBinding& chat : s_chat_bindings)
			{
				if (chat.action == action && !chat.chord.empty())
					return chat.chord;
			}
			return {};
		};
		raw = find_action(NetplayChat::Action::Open);
		if (raw.empty())
			raw = find_action(NetplayChat::Action::Toggle);
	}

	if (raw.empty())
		return {};

	SmallString pretty{std::string_view(raw)};
	PrettifyInputBinding(pretty, use_icons);
	std::string result(pretty.view());
	if (!use_icons)
	{
		constexpr std::string_view prefix = "Keyboard ";
		for (size_t pos = 0; (pos = result.find(prefix, pos)) != std::string::npos;)
		{
			if (pos == 0 || (pos >= 3 && std::string_view(result).substr(pos - 3, 3) == " + "))
				result.erase(pos, prefix.size());
			else
				pos += prefix.size();
		}
	}
	return result;
}

std::string InputManager::GetHotkeyConfigSection(const HotkeyInfo& hotkey)
{
	// Run by the NA2.28 app, every hotkey stays in the one [Hotkeys] section its settings file has.
	if (Host::RunByNA228App())
		return "Hotkeys";
	return fmt::format("Hotkeys/{}", hotkey.category);
}

bool InputManager::IsHotkeyConfigSection(std::string_view section)
{
	if (Host::RunByNA228App())
		return section == "Hotkeys";
	return section.starts_with("Hotkeys/");
}

void InputManager::AddHotkeyBindings(SettingsInterface& si, bool is_profile)
{
	s_chat_bindings.clear();
	for (const HotkeyInfo* info = s_chat_hotkeys; info->name; ++info)
	{
		for (const std::string& chord : GetHotkeyBindings(si, *info))
		{
			if (auto binding = ParseBinding(chord, InputButtonEventHandler{info->handler}))
				s_chat_bindings.push_back({std::move(binding), chord, static_cast<NetplayChat::Action>(info - s_chat_hotkeys)});
		}
	}

	// Run by the NA2.28 app, only the hotkeys it offers, whatever a settings file binds another to, each doing nothing
	// and showing nothing where it doesn't work as the game plays then.
	if (Host::RunByNA228App())
	{
		// The launcher handles these chords. Let them cancel shorter bindings as any other hotkey would.
		for (const std::string& chord : si.GetStringList("NA228", "ReservedHotkey"))
			AddBinding(chord, InputButtonEventHandler{[](s32) {}});

		for (const HotkeyInfo& hotkey : NA228AppHotkeyInfos(false))
		{
			if (std::string_view(hotkey.category) == "Netplay")
				continue;
			const std::vector<std::string> bindings(si.GetStringList("Hotkeys", hotkey.name));
			if (bindings.empty())
				continue;

			AddBindings(bindings, InputButtonEventHandler{[name = hotkey.name, handler = hotkey.handler](s32 pressed) {
				if (NA228AppHotkeyWorks(name))
					handler(pressed);
			}}, InputBindingInfo::Type::Button, si, "Hotkeys", hotkey.name, is_profile);
		}
		return;
	}

	for (const HotkeyInfo* hotkey : GetHotkeyList())
	{
		// Qt handles interface-only keyboard shortcuts in their widget context.
		if (!hotkey->handler || std::string_view(hotkey->category) == "Netplay")
			continue;

		const std::vector<std::string> bindings(GetHotkeyBindings(si, *hotkey));
		if (bindings.empty())
			continue;

		const std::string section = GetHotkeyConfigSection(*hotkey);
		AddBindings(bindings, InputButtonEventHandler{hotkey->handler}, InputBindingInfo::Type::Button, si, section.c_str(), hotkey->name, is_profile);
	}
}

static void SetNA228AppHotkeyDefault(SettingsInterface& si, const NA228AppHotkey& hotkey)
{
	std::vector<std::string> inputs;
	for (const char* input : hotkey.defaults)
	{
		if (input)
			inputs.emplace_back(input);
	}
	if (!inputs.empty())
		si.SetStringList("Hotkeys", hotkey.name, inputs);
}

void InputManager::SetNA228AppHotkeyDefaults(SettingsInterface& si)
{
	si.ClearSection("Hotkeys");
	for (const NA228AppHotkey& hotkey : s_na228_app_hotkeys)
		SetNA228AppHotkeyDefault(si, hotkey);
}

void InputManager::AddMissingNA228ChatHotkeys(SettingsInterface& si)
{
	for (const HotkeyInfo* chat = s_chat_hotkeys; chat->name; ++chat)
	{
		// Clearing a shortcut in the Hotkeys window leaves an explicit empty value.
		if (si.ContainsValue("Hotkeys", chat->name))
			continue;

		for (const NA228AppHotkey& hotkey : s_na228_app_hotkeys)
		{
			if (std::strcmp(hotkey.name, chat->name) == 0)
			{
				SetNA228AppHotkeyDefault(si, hotkey);
				break;
			}
		}
	}
}

void InputManager::AddPadBindings(SettingsInterface& si, u32 pad_index, bool is_profile, SettingsInterface* nav_si)
{
	const Pad::ControllerType type = EmuConfig.Pad.Ports[pad_index].Type;

	// Don't bother checking macros/vibration if it's not a connected type.
	if (type == Pad::ControllerType::NotConnected)
		return;

	// Or if it's a multitap port, and this multitap isn't enabled.
	if (sioPadIsMultitapSlot(pad_index))
	{
		const auto& [mt_port, mt_slot] = sioConvertPadToPortAndSlot(pad_index);
		if (!EmuConfig.Pad.IsMultitapPortEnabled(mt_port))
			return;
	}

	const std::string section = Pad::GetConfigSection(pad_index);
	const Pad::ControllerInfo* cinfo = Pad::GetControllerInfo(type);
	pxAssert(cinfo);

	for (const InputBindingInfo& bi : cinfo->bindings)
	{
		switch (bi.bind_type)
		{
			case InputBindingInfo::Type::Button:
			case InputBindingInfo::Type::Axis:
			case InputBindingInfo::Type::HalfAxis:
			{
				const std::vector<std::string> bindings(si.GetStringList(section.c_str(), bi.name));
				if (!bindings.empty())
				{
					// we use axes for all pad bindings to simplify things, and because they are pressure sensitive
					const float sensitivity = si.GetFloatValue(section.c_str(), fmt::format("{}Scale", bi.name).c_str(), 1.0f);
					const float deadzone = si.GetFloatValue(section.c_str(), fmt::format("{}Deadzone", bi.name).c_str(), 0.0f);
					// When chat releases the keyboard, keep any independent controller contribution
					// to the same button. A release must never invent a press on a different device.
					using Values = std::vector<std::pair<InputBindingKey, float>>;
					auto held = bindings.size() > 1 ? std::make_shared<Values>() : nullptr;
					AddBindings(
						bindings, InputAxisEventHandler{[pad_index, bind_index = bi.bind_index, sensitivity, deadzone, held](InputBindingKey key, float value) {
							if (held && NetplayChat::Enabled())
							{
								const auto item = std::find_if(held->begin(), held->end(), [key](const auto& entry) { return entry.first == key; });
								if (item != held->end())
									item->second = value;
								else if (value > 0)
									held->emplace_back(key, value);
								for (const auto& entry : *held)
									value = std::max(value, entry.second);
							}
							Pad::SetControllerState(pad_index, bind_index, ApplySingleBindingScale(sensitivity, deadzone, value));
						}},
						bi.bind_type, si, section.c_str(), bi.name, is_profile);
				}

				// So per-game bindings never affect FullscreenUI navigation.
				if (nav_si && bi.generic_mapping != GenericInputBinding::Unknown)
				{
					for (const std::string& binding_str : nav_si->GetStringList(section.c_str(), bi.name))
					{
						if (SplitChord(binding_str).size() == 1)
						{
							const std::optional<InputBindingKey> kkey = ParseInputBindingKey(binding_str);
							if (kkey.has_value() && kkey->source_type == InputSourceType::Keyboard)
							{
								s_keyboard_generic_map.emplace(kkey->MaskDirection(), bi.generic_mapping);
								continue;
							}
						}

						InputBindingKey bkey;
						InputSource* bsrc;
						if (!ParseBindingAndGetSource(binding_str, &bkey, &bsrc))
							continue;

						if (bkey.source_subtype == InputSubclass::ControllerButton)
						{
							s_controller_button_generic_map.emplace(bkey.MaskDirection(), bi.generic_mapping);
						}
						else if (bkey.source_subtype == InputSubclass::ControllerAxis)
						{
							auto& entry = s_controller_axis_generic_map[bkey.MaskDirection()];
							// Negate modifier = negative half of axis (e.g. "-Axis0" → LeftStickLeft)
							if (bkey.modifier == InputModifier::Negate)
								entry[0] = bi.generic_mapping;
							else
								entry[1] = bi.generic_mapping;
						}
					}
				}
			}
			break;

				// TODO: Move vibration motors in here.

			default:
				break;
		}
	}

	for (u32 macro_button_index = 0; macro_button_index < Pad::NUM_MACRO_BUTTONS_PER_CONTROLLER; macro_button_index++)
	{
		const std::vector<std::string> bindings(si.GetStringList(section.c_str(), fmt::format("Macro{}", macro_button_index + 1).c_str()));
		if (!bindings.empty())
		{
			const float deadzone = si.GetFloatValue(section.c_str(), fmt::format("Macro{}Deadzone", macro_button_index + 1).c_str(), 0.0f);
			AddBindings(
				bindings, InputAxisEventHandler{[pad_index, macro_button_index, deadzone](InputBindingKey key, float value) {
					const bool state = (value > deadzone);
					Pad::SetMacroButtonState(key, pad_index, macro_button_index, state);
				}},
				InputBindingInfo::Type::Macro, si, section.c_str(), fmt::format("Macro{}", macro_button_index + 1).c_str(), is_profile);
		}
	}

	if (cinfo->vibration_caps != Pad::VibrationCapabilities::NoVibration)
	{
		PadVibrationBinding vib;
		vib.pad_index = pad_index;

		bool has_any_bindings = false;
		switch (cinfo->vibration_caps)
		{
			case Pad::VibrationCapabilities::LargeSmallMotors:
			{
				if (const std::string large_binding(si.GetStringValue(section.c_str(), "LargeMotor")); !large_binding.empty())
					has_any_bindings |= ParseBindingAndGetSource(large_binding, &vib.motors[0].binding, &vib.motors[0].source);
				if (const std::string small_binding(si.GetStringValue(section.c_str(), "SmallMotor")); !small_binding.empty())
					has_any_bindings |= ParseBindingAndGetSource(small_binding, &vib.motors[1].binding, &vib.motors[1].source);
			}
			break;

			case Pad::VibrationCapabilities::SingleMotor:
			{
				if (const std::string binding(si.GetStringValue(section.c_str(), "Motor")); !binding.empty())
					has_any_bindings |= ParseBindingAndGetSource(binding, &vib.motors[0].binding, &vib.motors[0].source);
			}
			break;

			default:
				break;
		}

		if (has_any_bindings)
			s_pad_vibration_array.push_back(std::move(vib));
	}
}

void InputManager::AddUSBBindings(SettingsInterface& si, u32 port, bool is_profile)
{
	const std::string device(USB::GetConfigDevice(si, port));
	if (device.empty() || device == "None")
		return;

	const std::string section(USB::GetConfigSection(port));
	const u32 subtype = USB::GetConfigSubType(si, port, device);
	for (const InputBindingInfo& bi : USB::GetDeviceBindings(device, subtype))
	{
		const std::string bind_name(USB::GetConfigSubKey(device, bi.name));

		switch (bi.bind_type)
		{
			case InputBindingInfo::Type::Button:
			case InputBindingInfo::Type::Axis:
			case InputBindingInfo::Type::HalfAxis:
			{
				// normal bindings
				const std::vector<std::string> bindings(si.GetStringList(section.c_str(), bind_name.c_str()));
				if (!bindings.empty())
				{
					const float sensitivity = si.GetFloatValue(section.c_str(), fmt::format("{}Scale", bi.name).c_str(), 1.0f);
					const float deadzone = si.GetFloatValue(section.c_str(), fmt::format("{}Deadzone", bi.name).c_str(), 0.0f);
					AddBindings(
						bindings, InputAxisEventHandler{[port, bind_index = bi.bind_index, sensitivity, deadzone](InputBindingKey key, float value) {
							USB::SetDeviceBindValue(port, bind_index, ApplySingleBindingScale(sensitivity, deadzone, value));
						}},
						bi.bind_type, si, section.c_str(), bind_name.c_str(), is_profile);
				}
			}
			break;

			case InputBindingInfo::Type::Keyboard:
			{
				// set up to receive keyboard events
				s_keyboard_event_callbacks.push_back([port, base = static_cast<u32>(bi.bind_index)](InputBindingKey key, float value) {
					USB::SetDeviceBindValue(port, base + key.data, value);
				});
			}
			break;

			case InputBindingInfo::Type::Pointer:
			{
				const std::vector<std::string> bindings(si.GetStringList(section.c_str(), bind_name.c_str()));
				for (const std::string& binding : bindings)
				{
					const std::optional<u32> key(GetIndexFromPointerBinding(binding));
					if (!key.has_value())
						continue;

					s_pointer_move_callbacks.emplace_back(key.value(), [port, base = bi.bind_index](InputBindingKey key, float value) {
						USB::SetDeviceBindValue(port, base + key.data, value);
					});
				}
			}
			break;

			case InputBindingInfo::Type::Motor:
			{
				const std::vector<std::string> bindings(si.GetStringList(section.c_str(), bind_name.c_str()));
				for (const std::string& binding : bindings)
				{
					PadVibrationBinding vib;
					vib.pad_index = Pad::NUM_CONTROLLER_PORTS + port;
					ParseBindingAndGetSource(binding, &vib.motors[0].binding, &vib.motors[0].source);
					s_pad_vibration_array.push_back(std::move(vib));
				}
			}
			break;

			default:
				break;
		}
	}
}

// ------------------------------------------------------------------------
// Event Handling
// ------------------------------------------------------------------------

bool InputManager::HasAnyBindingsForKey(InputBindingKey key)
{
	std::unique_lock lock(s_binding_map_write_lock);
	return (s_binding_map.find(key.MaskDirection()) != s_binding_map.end());
}

bool InputManager::HasAnyBindingsForSource(InputBindingKey key)
{
	std::unique_lock lock(s_binding_map_write_lock);
	for (const auto& it : s_binding_map)
	{
		const InputBindingKey& okey = it.first;
		if (okey.source_type == key.source_type && okey.source_index == key.source_index && okey.source_subtype == key.source_subtype)
		{
			return true;
		}
	}

	return false;
}

bool InputManager::IsAxisHandler(const InputEventHandler& handler)
{
	return std::holds_alternative<InputAxisEventHandler>(handler);
}

bool InputManager::IsKeyboardAxisBinding(const InputBinding* binding)
{
	if (!IsAxisHandler(binding->handler))
		return false;
	for (u32 i = 0; i < binding->num_keys; i++)
	{
		if (binding->keys[i].source_type != InputSourceType::Keyboard)
			return false;
	}
	return true;
}

bool InputManager::IsShadowedByActiveChord(const InputBinding* binding)
{
	// A fully held longer chord that contains every key of this binding takes the input.
	for (u32 i = 0; i < binding->num_keys; i++)
	{
		const auto related = s_binding_map.equal_range(binding->keys[i].MaskDirection());
		for (auto other = related.first; other != related.second; ++other)
		{
			const InputBinding* longer = other->second.get();
			if (longer == binding || longer->num_keys <= binding->num_keys ||
				longer->current_mask != longer->full_mask)
			{
				continue;
			}

			bool contains_binding = true;
			for (u32 j = 0; j < binding->num_keys; j++)
			{
				bool found = false;
				for (u32 k = 0; k < longer->num_keys; k++)
					found |= (binding->keys[j].MaskDirection() == longer->keys[k].MaskDirection());
				contains_binding &= found;
			}
			if (contains_binding)
				return true;
		}
	}

	return false;
}

InputManager::ScopedDeferHotkeys::ScopedDeferHotkeys(bool defer)
	: m_prev(s_defer_hotkey_handlers)
{
	s_defer_hotkey_handlers = defer;
}

InputManager::ScopedDeferHotkeys::~ScopedDeferHotkeys()
{
	s_defer_hotkey_handlers = m_prev;
}

static void QueueHostEvent(HostEvent event)
{
	bool was_empty;
	{
		std::lock_guard lock(s_host_event_mutex);
		was_empty = s_host_event_queue.empty();
		s_host_event_queue.push_back(std::move(event));
	}
	if (was_empty)
		Host::RunOnCPUThread([]() { InputManager::DrainHostEvents(false); });
}

void InputManager::EnqueueHostEvent(InputBindingKey key, float value)
{
	QueueHostEvent({key, value, {}});
}

void InputManager::EnqueueKeyboardEvent(InputBindingKey key, bool pressed, NetplayChat::Key data)
{
	QueueHostEvent({key, static_cast<float>(pressed), std::move(data)});
}

void InputManager::EnqueueKeyboardFocusLoss()
{
	QueueHostEvent({MakeHostKeyboardKey(0), 0, {}, true});
}

void InputManager::ResetChatBindings()
{
	s_held.clear();
	for (const ChatBinding& chat : s_chat_bindings)
		chat.binding->current_mask = 0;
}

namespace
{
	static void ReleaseKeyboard()
	{
		std::erase_if(s_deferred_hotkeys, [](const auto& event) {
			const auto& binding = *event.first;
			for (u32 i = 0; i < binding.num_keys; ++i)
			{
				if (binding.keys[i].source_type == InputSourceType::Keyboard)
					return true;
			}
			return false;
		});
		InputManager::ClearSource(InputManager::MakeHostKeyboardKey(0), true);
		for (HeldKey& held : s_held)
		{
			if (!held.consumed)
				InputManager::PreprocessEvent(held.key, 0.0f, GenericInputBinding::Unknown, GenericInputBinding::Unknown, GenericInputBinding::Unknown);
			held.consumed = true;
			held.repeat = false;
		}
	}

	static void CancelKeyboard()
	{
		if (NetplayChat::Open())
			NetplayChat::Activate(NetplayChat::Action::Close);
		ReleaseKeyboard();
		InputManager::ResetChatBindings();
	}

	static void ActivateChat(NetplayChat::Action action)
	{
		const bool was_open = NetplayChat::Open();
		NetplayChat::Activate(action);
		if (!was_open && NetplayChat::Open())
			ReleaseKeyboard();
	}

	static bool ChatEvent(InputBindingKey key, float value, const NetplayChat::Key* data)
	{
		using Action = NetplayChat::Action;
		const bool open = NetplayChat::Open();
		HeldKey* held = nullptr;
		bool consumed = false;
		if (data)
		{
			// A text-only event (e.g. an IME commit) has no physical key.
			if (!key.data)
			{
				if (open)
					NetplayChat::Type(*data);
				return true;
			}
			auto it = std::find_if(s_held.begin(), s_held.end(), [key](const auto& h) { return h.key == key; });
			if (data->repeat)
			{
				if (open && value && it != s_held.end() && it->repeat)
					NetplayChat::Type(*data);
				return true;
			}
			if (value)
			{
				if (it != s_held.end())
					return true;
				held = &s_held.emplace_back(HeldKey{key});
			}
			else if (it != s_held.end())
			{
				consumed = it->consumed;
				s_held.erase(it);
			}
		}

		const ChatBinding* winner = nullptr;
		for (const ChatBinding& chat : s_chat_bindings)
		{
			auto& b = *chat.binding;
			for (u32 i = 0; i < b.num_keys; ++i)
			{
				if (b.keys[i].MaskDirection() != key.MaskDirection())
					continue;
				const u8 bit = static_cast<u8>(1u << i);
				const bool down = b.keys[i].modifier == InputModifier::Negate ? value < 0 : value > 0;
				const bool was_active = b.current_mask == b.full_mask;
				b.current_mask = down ? (b.current_mask | bit) : (b.current_mask & ~bit);
				if (!was_active && b.current_mask == b.full_mask &&
					(!winner || b.num_keys > winner->binding->num_keys) &&
					!(open && chat.action == Action::Open) && !(!open && chat.action == Action::Close) &&
					(!data || b.num_keys > static_cast<u32>(data->control) + static_cast<u32>(data->alt)))
					winner = &chat;
			}
		}
		if (winner)
		{
			if (held)
				held->consumed = true;
			ActivateChat(winner->action);
			return true;
		}
		if (data && open)
		{
			if (held)
			{
				held->consumed = true;
				held->repeat = true;
				NetplayChat::Type(*data);
			}
			return true;
		}
		return consumed;
	}
}

void InputManager::DrainHostEvents(bool defer_hotkeys)
{
	const NetplayTiming::Scope timing(NetplayTiming::CPU::Poll);
	std::vector<HostEvent> events;
	{
		std::lock_guard lock(s_host_event_mutex);
		events.swap(s_host_event_queue);
	}

	ScopedDeferHotkeys defer(defer_hotkeys);
	if (!defer_hotkeys && !s_deferred_hotkeys.empty())
	{
		auto deferred = std::move(s_deferred_hotkeys);
		s_deferred_hotkeys.clear();
		for (const auto& [binding, pressed] : deferred)
			std::get<InputButtonEventHandler>(binding->handler)(pressed);
	}

	for (const HostEvent& event : events)
	{
		if (event.focus_loss)
		{
			if (NetplayChat::Enabled())
				CancelKeyboard();
			continue;
		}
		if (event.key.source_type == InputSourceType::Keyboard)
		{
			if (NetplayChat::Enabled() && ChatEvent(event.key, event.value, &event.data))
				continue;
			if (event.data.repeat || event.key.data == 0)
				continue;
		}
		InvokeEvents(event.key, event.value);
	}
}

bool InputManager::InvokeEvents(InputBindingKey key, float value, GenericInputBinding generic_key,
	GenericInputBinding axis_neg_key, GenericInputBinding axis_pos_key)
{
	if (DoEventHook(key, value))
		return true;
	if (key.source_type != InputSourceType::Keyboard && NetplayChat::Enabled() && ChatEvent(key, value, nullptr))
		return true;

	if (static_cast<u32>(key.source_type) >= FIRST_EXTERNAL_INPUT_SOURCE)
		Netplay::Trace::Event(Netplay::Trace::Kind::ControllerActivity);

	// If imgui ate the event, don't fire our handlers.
	const bool skip_button_handlers = PreprocessEvent(key, value, generic_key, axis_neg_key, axis_pos_key);
	return ProcessEvent(key, value, skip_button_handlers);
}

bool InputManager::ProcessEvent(InputBindingKey key, float value, bool skip_button_handlers)
{
	// find all the bindings associated with this key
	const InputBindingKey masked_key = key.MaskDirection();
	const auto range = s_binding_map.equal_range(masked_key);
	if (range.first == s_binding_map.end())
		return false;

	// Now we can actually fire/activate bindings.
	u32 min_num_keys = 0;
	std::vector<InputBinding*> consumed_axis_bindings;
	for (auto it = range.first; it != range.second; ++it)
	{
		InputBinding* binding = it->second.get();

		// find the key which matches us
		for (u32 i = 0; i < binding->num_keys; i++)
		{
			if (binding->keys[i].MaskDirection() != masked_key)
				continue;

			const u8 bit = static_cast<u8>(1) << i;
			const bool negative = binding->keys[i].modifier == InputModifier::Negate;
			const bool new_state = (negative ? (value < 0.0f) : (value > 0.0f));

			float value_to_pass = 0.0f;
			switch (binding->keys[i].modifier)
			{
				case InputModifier::None:
					if (value > 0.0f)
						value_to_pass = value;
					break;
				case InputModifier::Negate:
					if (value < 0.0f)
						value_to_pass = -value;
					break;
				case InputModifier::FullAxis:
					value_to_pass = value * 0.5f + 0.5f;
					break;
			}

			// handle inverting, needed for some wheels.
			value_to_pass = binding->keys[i].invert ? (1.0f - value_to_pass) : value_to_pass;

			// axes are fired regardless of a state change, unless they're zero
			// (but going from not-zero to zero will still fire, because of the full state)
			// for buttons, we can use the state of the last chord key, because it'll be 1 on press,
			// and 0 on release (when the full state changes).
			if (IsAxisHandler(binding->handler))
			{
				if (IsKeyboardAxisBinding(binding))
				{
					const bool active = new_state && !skip_button_handlers;
					binding->current_mask = active ? (binding->current_mask | bit) : (binding->current_mask & ~bit);
					binding->axis_values[i] = active ? value_to_pass : 0.0f;
					if (!new_state)
						binding->consumed_mask &= ~bit;
				}
				else if (value_to_pass >= 0.0f && (!skip_button_handlers || value_to_pass == 0.0f))
				{
					// Controller pad inputs that are part of a held hotkey chord stay released.
					std::get<InputAxisEventHandler>(binding->handler)(
						key, IsShadowedByActiveChord(binding) ? 0.0f : value_to_pass);
				}
			}
			else if (binding->num_keys >= min_num_keys)
			{
				// update state based on whether the whole chord was activated
				const u8 new_mask = (new_state ? (binding->current_mask | bit) : (binding->current_mask & ~bit));
				const bool prev_full_state = (binding->current_mask == binding->full_mask);
				const bool new_full_state = (new_mask == binding->full_mask);
				binding->current_mask = new_mask;

				// Workaround for multi-key bindings that share the same keys.
				if (binding->num_keys > 1 && new_full_state && prev_full_state != new_full_state && range.first != range.second)
				{
					// Because the binding map isn't ordered, we could iterate in the order of Shift+F1 and then
					// F1, which would mean that F1 wouldn't get cancelled and still activate. So, to handle this
					// case, we skip activating any future bindings with a fewer number of keys.
					min_num_keys = std::max<u32>(min_num_keys, binding->num_keys);

					// Basically, if we bind say, F1 and Shift+F1, and press shift and then F1, we'll fire bindings
					// for both F1 and Shift+F1, when we really only want to fire the binding for Shift+F1. So,
					// when we activate a multi-key chord (key press), we go through the binding map for all the
					// other keys in the chord, and cancel them if they have a shorter chord. If they're longer,
					// they could still activate and take precedence over us, so we leave them alone.
					for (u32 i = 0; i < binding->num_keys; i++)
					{
						const auto range = s_binding_map.equal_range(binding->keys[i].MaskDirection());
						for (auto it = range.first; it != range.second; ++it)
						{
							InputBinding* other_binding = it->second.get();
							if (other_binding == binding || other_binding->num_keys >= binding->num_keys)
								continue;

							// Release controller pad inputs this chord took over; keyboard axis bindings are
							// recomputed below. Needs proper testing with analog inputs inside chords.
							if (IsAxisHandler(other_binding->handler))
							{
								if (!IsKeyboardAxisBinding(other_binding))
								{
									if (IsShadowedByActiveChord(other_binding))
										std::get<InputAxisEventHandler>(other_binding->handler)(other_binding->keys[0], 0.0f);
								}
								else
								{
									// The hotkey keeps this key until it is released, so lifting the chord's other
									// key first doesn't hand it back to the pad.
									for (u32 j = 0; j < other_binding->num_keys; j++)
									{
										if (other_binding->keys[j].MaskDirection() == binding->keys[i].MaskDirection())
											other_binding->consumed_mask |= static_cast<u8>(1) << j;
									}
									consumed_axis_bindings.push_back(other_binding);
								}
								continue;
							}

							// We only need to cancel the binding if it was fully active before. Which in the above
							// case of Shift+F1 / F1, it will be.
							if (other_binding->current_mask == other_binding->full_mask)
							{
								if (s_defer_hotkey_handlers)
									s_deferred_hotkeys.emplace_back(it->second, -1);
								else
									std::get<InputButtonEventHandler>(other_binding->handler)(-1);
							}

							// Zero out the current bits so that we don't release this binding, if the other part
							// of the chord releases first.
							other_binding->current_mask = 0;
						}
					}
				}

				if (prev_full_state != new_full_state && binding->num_keys >= min_num_keys)
				{
					const s32 pressed = skip_button_handlers ? -1 : static_cast<s32>(value_to_pass > 0.0f);
					if (s_defer_hotkey_handlers)
						s_deferred_hotkeys.emplace_back(it->second, pressed);
					else
						std::get<InputButtonEventHandler>(binding->handler)(pressed);
				}
			}

			// bail out, since we shouldn't have the same key twice in the chord
			break;
		}
	}

	// Recompute keyboard axis bindings after all chord masks have been updated. Include bindings
	// for the other keys in a chord, so releasing Shift can restore an already-held plain key.
	std::vector<InputBinding*> affected_axis_bindings;
	const auto add_affected = [&](InputBinding* binding) {
		if (IsKeyboardAxisBinding(binding) &&
			std::find(affected_axis_bindings.begin(), affected_axis_bindings.end(), binding) == affected_axis_bindings.end())
		{
			affected_axis_bindings.push_back(binding);
		}
	};
	for (auto it = range.first; it != range.second; ++it)
	{
		InputBinding* binding = it->second.get();
		add_affected(binding);
		if (!IsKeyboardAxisBinding(binding) || binding->num_keys == 1)
			continue;
		for (u32 i = 0; i < binding->num_keys; i++)
		{
			const auto related = s_binding_map.equal_range(binding->keys[i].MaskDirection());
			for (auto other = related.first; other != related.second; ++other)
				add_affected(other->second.get());
		}
	}
	for (InputBinding* binding : consumed_axis_bindings)
		add_affected(binding);

	for (InputBinding* binding : affected_axis_bindings)
	{
		float next_value = 0.0f;
		if ((binding->current_mask & ~binding->consumed_mask) == binding->full_mask)
		{
			bool shadowed = false;
			for (u32 i = 0; i < binding->num_keys && !shadowed; i++)
			{
				const auto related = s_binding_map.equal_range(binding->keys[i].MaskDirection());
				for (auto other = related.first; other != related.second; ++other)
				{
					const InputBinding* longer = other->second.get();
					if (longer == binding || longer->num_keys <= binding->num_keys ||
						longer->current_mask != longer->full_mask)
					{
						continue;
					}

					bool contains_binding = true;
					for (u32 j = 0; j < binding->num_keys; j++)
					{
						bool found = false;
						for (u32 k = 0; k < longer->num_keys; k++)
							found |= (binding->keys[j].MaskDirection() == longer->keys[k].MaskDirection());
						contains_binding &= found;
					}
					if (contains_binding)
					{
						shadowed = true;
						break;
					}
				}
			}
			if (!shadowed)
			{
				next_value = binding->axis_values[0];
				for (u32 i = 1; i < binding->num_keys; i++)
					next_value = std::min(next_value, binding->axis_values[i]);
			}
		}
		if (next_value != binding->last_axis_value)
		{
			binding->last_axis_value = next_value;
			std::get<InputAxisEventHandler>(binding->handler)(binding->keys[0], next_value);
		}
	}

	return true;
}

void InputManager::ClearBindStateFromSource(InputBindingKey key)
{
	{
		std::lock_guard lock(s_host_event_mutex);
		s_host_event_queue.erase(
			std::remove_if(s_host_event_queue.begin(), s_host_event_queue.end(),
				[key](const auto& entry) { return entry.key.source_type == key.source_type; }),
			s_host_event_queue.end());
	}

	if (key.source_type == InputSourceType::Keyboard && NetplayChat::Enabled())
		CancelKeyboard();
	else
		ClearSource(key, false);
}

void InputManager::ClearSource(InputBindingKey key, bool cancel)
{
	// Why are we doing it this way? Because any of the bindings could cause a reload and invalidate our iterators :(.
	// Axis handlers should be fine, so we'll do those as a first pass.
	for (const auto& [match_key, binding] : s_binding_map)
	{
		if (key.source_type != match_key.source_type || key.source_subtype != match_key.source_subtype ||
			key.source_index != match_key.source_index || !IsAxisHandler(binding->handler))
		{
			continue;
		}

		for (u32 i = 0; i < binding->num_keys; i++)
		{
			if (binding->keys[i].MaskDirection() != match_key)
				continue;

			if (IsKeyboardAxisBinding(binding.get()))
			{
				binding->current_mask &= ~(static_cast<u8>(1) << i);
				binding->consumed_mask &= ~(static_cast<u8>(1) << i);
				binding->axis_values[i] = 0.0f;
				if (binding->last_axis_value != 0.0f)
				{
					binding->last_axis_value = 0.0f;
					std::get<InputAxisEventHandler>(binding->handler)(binding->keys[0], 0.0f);
				}
			}
			else
			{
				std::get<InputAxisEventHandler>(binding->handler)(match_key, 0.0f);
			}
			break;
		}
	}

	// Now go through the button handlers, and pick them off.
	bool matched;
	do
	{
		matched = false;

		for (const auto& [match_key, binding] : s_binding_map)
		{
			if (key.source_type != match_key.source_type || key.source_subtype != match_key.source_subtype ||
				key.source_index != match_key.source_index || IsAxisHandler(binding->handler))
			{
				continue;
			}

			for (u32 i = 0; i < binding->num_keys; i++)
			{
				if (binding->keys[i].MaskDirection() != match_key)
					continue;

				// Skip if we weren't pressed.
				const u8 bit = static_cast<u8>(1) << i;
				if ((binding->current_mask & bit) == 0)
					continue;

				// Only fire handler if we're changing from active state.
				const u8 current_mask = binding->current_mask;
				binding->current_mask &= ~bit;

				if (!cancel && current_mask == binding->full_mask)
				{
					std::get<InputButtonEventHandler>(binding->handler)(0.0f);
					matched = true;
					break;
				}
			}

			// Need to start again, might've reloaded.
			if (matched)
				break;
		}
	} while (matched);
}

bool InputManager::PreprocessEvent(InputBindingKey key, float value, GenericInputBinding generic_key,
	GenericInputBinding axis_neg_key, GenericInputBinding axis_pos_key)
{
	// does imgui want the event?
	if (key.source_type == InputSourceType::Keyboard)
	{
		// While Big Picture has the keyboard, a key bound to a pad button acts as that button does on a controller,
		// and does nothing else. Typing into a text field keeps the keys as keys.
		const InputBindingKey masked = key.MaskDirection();
		const u32 controller_id = static_cast<u32>(InputSourceType::Keyboard) << 8;
		const auto held = std::find_if(s_keyboard_generic_held.begin(), s_keyboard_generic_held.end(),
			[&masked](const auto& entry) { return entry.first == masked; });
		if (value == 0.0f && held != s_keyboard_generic_held.end())
		{
			ImGuiManager::ProcessGenericInputEvent(held->second, InputLayout::Unknown, 0.0f, controller_id);
			s_keyboard_generic_held.erase(held);
			return false;
		}
		if (value != 0.0f && ImGuiManager::WantsKeyboardInput() && !ImGuiManager::WantsTextInput())
		{
			const auto it = s_keyboard_generic_map.find(masked);
			if (it != s_keyboard_generic_map.end())
			{
				ImGuiManager::ProcessGenericInputEvent(it->second, InputLayout::Unknown, value, controller_id);
				if (held == s_keyboard_generic_held.end())
					s_keyboard_generic_held.emplace_back(masked, it->second);
				return true;
			}
		}

		if (ImGuiManager::ProcessHostKeyEvent(key, value))
			return true;

		for (const KeyboardEventCallback& kbc : s_keyboard_event_callbacks)
			kbc(key, value);
	}
	else if (key.source_type == InputSourceType::Pointer && key.source_subtype == InputSubclass::PointerButton)
	{
		if (ImGuiManager::ProcessPointerButtonEvent(key, value))
			return true;
	}
	else if (key.source_subtype == InputSubclass::ControllerButton)
	{
		// Static table takes priority; falls back to the Shared/global map only if the source has none (e.g. DInput).
		GenericInputBinding resolved = generic_key;
		if (resolved == GenericInputBinding::Unknown)
		{
			const auto it = s_controller_button_generic_map.find(key.MaskDirection());
			if (it != s_controller_button_generic_map.end())
				resolved = it->second;
		}
		if (resolved != GenericInputBinding::Unknown)
		{
			const u32 controller_id = (static_cast<u32>(key.source_type) << 8) | key.source_index;
			const InputLayout layout = s_input_sources[static_cast<u32>(key.source_type)]->GetControllerLayout(key.source_index);
			if (ImGuiManager::ProcessGenericInputEvent(resolved, layout, value, controller_id) && value != 0.0f)
				return true;
		}
	}
	else if (key.source_subtype == InputSubclass::ControllerAxis)
	{
		// Same priority as above; map only fills in directions the source couldn't resolve.
		GenericInputBinding neg = axis_neg_key;
		GenericInputBinding pos = axis_pos_key;
		if (neg == GenericInputBinding::Unknown || pos == GenericInputBinding::Unknown)
		{
			const auto it = s_controller_axis_generic_map.find(key.MaskDirection());
			if (it != s_controller_axis_generic_map.end())
			{
				if (neg == GenericInputBinding::Unknown)
					neg = it->second[0];
				if (pos == GenericInputBinding::Unknown)
					pos = it->second[1];
			}
		}
		if (neg != GenericInputBinding::Unknown || pos != GenericInputBinding::Unknown)
		{
			const u32 controller_id = (static_cast<u32>(key.source_type) << 8) | key.source_index;
			const InputLayout layout = s_input_sources[static_cast<u32>(key.source_type)]->GetControllerLayout(key.source_index);
			ImGuiManager::ProcessGenericAxisEvent(neg, pos, layout, value, controller_id);
		}
	}

	return false;
}

void InputManager::GenerateRelativeMouseEvents()
{
	for (u32 device = 0; device < MAX_POINTER_DEVICES; device++)
	{
		for (u32 axis = 0; axis < static_cast<u32>(static_cast<u8>(InputPointerAxis::Count)); axis++)
		{
			const InputBindingKey key(MakePointerAxisKey(device, static_cast<InputPointerAxis>(axis)));

			PointerAxisState& state = s_pointer_state[device][axis];
			const float delta = static_cast<float>(state.delta.exchange(0, std::memory_order_acquire)) / 65536.0f;
			float value = 0.0f;

			if (axis <= static_cast<u32>(InputPointerAxis::Y))
			{
				s_pointer_pos[axis] += delta * s_pointer_axis_speed[axis];
				value = std::clamp(s_pointer_pos[axis], -1.0f, 1.0f);
				s_pointer_pos[axis] -= value;
				s_pointer_pos[axis] *= s_pointer_inertia;

				value *= s_pointer_axis_range[axis];
				if (value > 0.0f)
					value += s_pointer_axis_dead_zone[axis];
				else if (value < 0.0f)
					value -= s_pointer_axis_dead_zone[axis];
			}
			else
			{
				// ImGui can consume mouse wheel events when the mouse is over a UI element.
				if (delta != 0.0f && ImGuiManager::ProcessPointerAxisEvent(key, delta))
					continue;

				value = std::clamp(delta, -1.0f, 1.0f);
			}

			if (value != state.last_value)
			{
				state.last_value = value;
				ProcessEvent(key, value, false);
			}

			if (delta != 0.0f)
			{
				for (const std::pair<u32, PointerMoveCallback>& pmc : s_pointer_move_callbacks)
				{
					if (pmc.first == device)
						pmc.second(key, delta);
				}
			}
		}
	}
}

std::pair<float, float> InputManager::GetPointerAbsolutePosition(u32 index)
{
	return std::make_pair(s_host_pointer_positions[index][static_cast<u8>(InputPointerAxis::X)],
		s_host_pointer_positions[index][static_cast<u8>(InputPointerAxis::Y)]);
}

void InputManager::UpdatePointerAbsolutePosition(u32 index, float x, float y)
{
	const float dx = x - std::exchange(s_host_pointer_positions[index][static_cast<u8>(InputPointerAxis::X)], x);
	const float dy = y - std::exchange(s_host_pointer_positions[index][static_cast<u8>(InputPointerAxis::Y)], y);

	if (dx != 0.0f)
		s_pointer_state[index][static_cast<u8>(InputPointerAxis::X)].delta.fetch_add(
			static_cast<s32>(dx * 65536.0f), std::memory_order_release);
	if (dy != 0.0f)
		s_pointer_state[index][static_cast<u8>(InputPointerAxis::Y)].delta.fetch_add(
			static_cast<s32>(dy * 65536.0f), std::memory_order_release);

	if (index == 0)
		ImGuiManager::UpdateMousePosition(x, y);
}

void InputManager::UpdatePointerRelativeDelta(u32 index, InputPointerAxis axis, float d, bool raw_input)
{
	s_host_pointer_positions[index][static_cast<u8>(axis)] += d;
	s_pointer_state[index][static_cast<u8>(axis)].delta.fetch_add(static_cast<s32>(d * 65536.0f), std::memory_order_release);

	if (index == 0 && axis <= InputPointerAxis::Y)
		ImGuiManager::UpdateMousePosition(s_host_pointer_positions[0][0], s_host_pointer_positions[0][1]);
}

void InputManager::OnInputDeviceConnected(const std::string_view identifier, const std::string_view device_name, bool announce)
{
	if (VMManager::HasValidVM())
		USB::InputDeviceConnected(identifier);

	Netplay::Trace::Event(Netplay::Trace::Kind::Controller, 1);
	Host::OnInputDeviceConnected(identifier, device_name, announce);
}

void InputManager::OnInputDeviceDisconnected(const InputBindingKey key, const std::string_view identifier)
{
	if (VMManager::HasValidVM())
		USB::InputDeviceDisconnected(identifier);

	Netplay::Trace::Event(Netplay::Trace::Kind::Controller, 0);
	Host::OnInputDeviceDisconnected(key, identifier);
}

// ------------------------------------------------------------------------
// Vibration
// ------------------------------------------------------------------------

void InputManager::SetUSBVibrationIntensity(u32 port, float large_or_single_motor_intensity, float small_motor_intensity)
{
	SetPadVibrationIntensity(Pad::NUM_CONTROLLER_PORTS + port, large_or_single_motor_intensity, small_motor_intensity);
}

void InputManager::SetPadVibrationIntensity(u32 pad_index, float large_or_single_motor_intensity, float small_motor_intensity)
{
	if (Netplay::IsSilentFrame())
		return;

	for (PadVibrationBinding& pad : s_pad_vibration_array)
	{
		if (pad.pad_index != pad_index)
			continue;

		PadVibrationBinding::Motor& large_motor = pad.motors[0];
		PadVibrationBinding::Motor& small_motor = pad.motors[1];
		if (large_motor.last_intensity == large_or_single_motor_intensity && small_motor.last_intensity == small_motor_intensity)
			continue;

		if (pad.AreMotorsCombined())
		{
			// if the motors are combined, we need to adjust to the maximum of both
			const float report_intensity = std::max(large_or_single_motor_intensity, small_motor_intensity);
			if (large_motor.source)
			{
				large_motor.last_update_time = Common::Timer::GetCurrentValue();
				large_motor.source->UpdateMotorState(large_motor.binding, report_intensity);
			}
		}
		else if (large_motor.source == small_motor.source)
		{
			// both motors are bound to the same source, do an optimal update
			large_motor.last_update_time = Common::Timer::GetCurrentValue();
			large_motor.source->UpdateMotorState(
				large_motor.binding, small_motor.binding, large_or_single_motor_intensity, small_motor_intensity);
		}
		else
		{
			// update motors independently
			if (large_motor.source && large_motor.last_intensity != large_or_single_motor_intensity)
			{
				large_motor.last_update_time = Common::Timer::GetCurrentValue();
				large_motor.source->UpdateMotorState(large_motor.binding, large_or_single_motor_intensity);
			}
			if (small_motor.source && small_motor.last_intensity != small_motor_intensity)
			{
				small_motor.last_update_time = Common::Timer::GetCurrentValue();
				small_motor.source->UpdateMotorState(small_motor.binding, small_motor_intensity);
			}
		}

		large_motor.last_intensity = large_or_single_motor_intensity;
		small_motor.last_intensity = small_motor_intensity;
	}
}

void InputManager::PauseVibration()
{
	for (PadVibrationBinding& binding : s_pad_vibration_array)
	{
		for (u32 motor_index = 0; motor_index < MAX_MOTORS_PER_PAD; motor_index++)
		{
			PadVibrationBinding::Motor& motor = binding.motors[motor_index];
			if (!motor.source || motor.last_intensity == 0.0f)
				continue;

			// we deliberately don't zero the intensity here, so it can resume later
			motor.last_update_time = 0;
			motor.source->UpdateMotorState(motor.binding, 0.0f);
		}
	}
}

void InputManager::UpdateContinuedVibration()
{
	// update vibration intensities, so if the game does a long effect, it continues
	const u64 current_time = Common::Timer::GetCurrentValue();
	for (PadVibrationBinding& pad : s_pad_vibration_array)
	{
		if (pad.AreMotorsCombined())
		{
			// motors are combined
			PadVibrationBinding::Motor& large_motor = pad.motors[0];
			if (!large_motor.source)
				continue;

			// so only check the first one
			const double dt = Common::Timer::ConvertValueToSeconds(current_time - large_motor.last_update_time);
			if (dt < VIBRATION_UPDATE_INTERVAL_SECONDS)
				continue;

			// but take max of both motors for the intensity
			const float intensity = pad.GetCombinedIntensity();
			if (intensity == 0.0f)
				continue;

			large_motor.last_update_time = current_time;
			large_motor.source->UpdateMotorState(large_motor.binding, intensity);
		}
		else
		{
			// independent motor control
			for (u32 i = 0; i < MAX_MOTORS_PER_PAD; i++)
			{
				PadVibrationBinding::Motor& motor = pad.motors[i];
				if (!motor.source || motor.last_intensity == 0.0f)
					continue;

				const double dt = Common::Timer::ConvertValueToSeconds(current_time - motor.last_update_time);
				if (dt < VIBRATION_UPDATE_INTERVAL_SECONDS)
					continue;

				// re-notify the source of the continued effect
				motor.last_update_time = current_time;
				motor.source->UpdateMotorState(motor.binding, motor.last_intensity);
			}
		}
	}
}

// ------------------------------------------------------------------------
// Hooks/Event Intercepting
// ------------------------------------------------------------------------

void InputManager::SetHook(InputInterceptHook::Callback callback)
{
	std::unique_lock<std::mutex> lock(m_event_intercept_mutex);
	pxAssert(!m_event_intercept_callback);
	m_event_intercept_callback = std::move(callback);
}

void InputManager::RemoveHook()
{
	std::unique_lock<std::mutex> lock(m_event_intercept_mutex);
	if (m_event_intercept_callback)
		m_event_intercept_callback = {};
}

bool InputManager::HasHook()
{
	std::unique_lock<std::mutex> lock(m_event_intercept_mutex);
	return (bool)m_event_intercept_callback;
}

bool InputManager::DoEventHook(InputBindingKey key, float value)
{
	std::unique_lock<std::mutex> lock(m_event_intercept_mutex);
	if (!m_event_intercept_callback)
		return false;

	const InputInterceptHook::CallbackResult action = m_event_intercept_callback(key, value);
	if (action >= InputInterceptHook::CallbackResult::RemoveHookAndStopProcessingEvent)
		m_event_intercept_callback = {};

	return (action == InputInterceptHook::CallbackResult::RemoveHookAndStopProcessingEvent ||
			action == InputInterceptHook::CallbackResult::StopProcessingEvent);
}

// ------------------------------------------------------------------------
// Binding Updater
// ------------------------------------------------------------------------

void InputManager::ReloadBindings(SettingsInterface& si, SettingsInterface& binding_si, SettingsInterface& hotkey_binding_si, bool is_binding_profile, bool is_hotkey_profile)
{
	PauseVibration();

	std::unique_lock lock(s_binding_map_write_lock);

	s_binding_map.clear();
	s_deferred_hotkeys.clear();
	s_pad_vibration_array.clear();
	s_keyboard_event_callbacks.clear();
	s_pointer_move_callbacks.clear();
	s_controller_button_generic_map.clear();
	s_controller_axis_generic_map.clear();
	s_keyboard_generic_map.clear();

	// Hotkeys use the base configuration, except if the custom hotkeys option is enabled.
	AddHotkeyBindings(hotkey_binding_si, is_hotkey_profile);

	// nav_si is always the base config, so per-game profiles can't affect UI navigation.
	const LayeredSettingsInterface& lsi = static_cast<LayeredSettingsInterface&>(si);
	SettingsInterface* base_si = lsi.GetLayer(LayeredSettingsInterface::LAYER_BASE);
	for (u32 pad = 0; pad < Pad::NUM_CONTROLLER_PORTS; pad++)
		AddPadBindings(binding_si, pad, is_binding_profile, base_si);

	constexpr float ui_ctrl_range = 100.0f;
	constexpr float pointer_sensitivity = 0.05f;
	for (u32 axis = 0; axis <= static_cast<u32>(InputPointerAxis::Y); axis++)
	{
		s_pointer_axis_speed[axis] = si.GetFloatValue("Pad", fmt::format("Pointer{}Speed", s_pointer_axis_setting_names[axis]).c_str(), 40.0f) /
		                             ui_ctrl_range * pointer_sensitivity;
		s_pointer_axis_dead_zone[axis] = std::min(
			si.GetFloatValue("Pad", fmt::format("Pointer{}DeadZone", s_pointer_axis_setting_names[axis]).c_str(), 20.0f) / ui_ctrl_range, 1.0f);
		s_pointer_axis_range[axis] = 1.0f - s_pointer_axis_dead_zone[axis];
	}
	s_pointer_inertia = si.GetFloatValue("Pad", "PointerInertia", 10.0f) / ui_ctrl_range;
	s_pointer_pos = {};

	for (u32 port = 0; port < USB::NUM_PORTS; port++)
		AddUSBBindings(binding_si, port, is_binding_profile);

	UpdateHostMouseMode();
}

void InputManager::UpdateHostMouseMode()
{
	// Check for relative mode bindings, and enable if there's anything using it.
	bool has_relative_mode_bindings = !s_pointer_move_callbacks.empty();
	if (!has_relative_mode_bindings)
	{
		for (const auto& it : s_binding_map)
		{
			const InputBindingKey& key = it.first;
			if (key.source_type == InputSourceType::Pointer && key.source_subtype == InputSubclass::PointerAxis &&
				key.data >= static_cast<u32>(InputPointerAxis::X) && key.data <= static_cast<u32>(InputPointerAxis::Y))
			{
				has_relative_mode_bindings = true;
				break;
			}
		}
	}

	const bool has_software_cursor = ImGuiManager::HasSoftwareCursor(0);
	Host::SetMouseMode(has_relative_mode_bindings, has_relative_mode_bindings || has_software_cursor);
}

// ------------------------------------------------------------------------
// Source Management
// ------------------------------------------------------------------------

bool InputManager::ReloadDevices()
{
	bool changed = false;

	for (u32 i = FIRST_EXTERNAL_INPUT_SOURCE; i < LAST_EXTERNAL_INPUT_SOURCE; i++)
	{
		if (s_input_sources[i]->IsInitialized())
			changed |= s_input_sources[i]->ReloadDevices();
	}

	return changed;
}

void InputManager::CloseSources()
{
	s_deferred_hotkeys.clear();
	{
		std::lock_guard lock(s_host_event_mutex);
		s_host_event_queue.clear();
	}

	for (u32 i = FIRST_EXTERNAL_INPUT_SOURCE; i < LAST_EXTERNAL_INPUT_SOURCE; i++)
	{
		if (s_input_sources[i] && s_input_sources[i]->IsInitialized())
		{
			s_input_sources[i]->Shutdown();
		}
		s_input_sources[i].reset();
	}
}

void InputManager::PollSources()
{
	const NetplayTiming::Scope timing(NetplayTiming::CPU::Poll);
	for (u32 i = FIRST_EXTERNAL_INPUT_SOURCE; i < LAST_EXTERNAL_INPUT_SOURCE; i++)
	{
		if (s_input_sources[i]->IsInitialized())
			s_input_sources[i]->PollEvents();
	}

	GenerateRelativeMouseEvents();

	if (VMManager::GetState() == VMState::Running && !s_pad_vibration_array.empty())
		UpdateContinuedVibration();
}


std::vector<std::pair<std::string, std::string>> InputManager::EnumerateDevices()
{
	std::vector<std::pair<std::string, std::string>> ret;

	ret.emplace_back("Keyboard", "Keyboard");
	ret.emplace_back("Mouse", "Mouse");

	for (u32 i = FIRST_EXTERNAL_INPUT_SOURCE; i < LAST_EXTERNAL_INPUT_SOURCE; i++)
	{
		if (s_input_sources[i]->IsInitialized())
		{
			std::vector<std::pair<std::string, std::string>> devs(s_input_sources[i]->EnumerateDevices());
			if (ret.empty())
				ret = std::move(devs);
			else
				std::move(devs.begin(), devs.end(), std::back_inserter(ret));
		}
	}

	return ret;
}

std::vector<InputBindingKey> InputManager::EnumerateMotors()
{
	std::vector<InputBindingKey> ret;

	for (u32 i = FIRST_EXTERNAL_INPUT_SOURCE; i < LAST_EXTERNAL_INPUT_SOURCE; i++)
	{
		if (s_input_sources[i]->IsInitialized())
		{
			std::vector<InputBindingKey> devs(s_input_sources[i]->EnumerateMotors());
			if (ret.empty())
				ret = std::move(devs);
			else
				std::move(devs.begin(), devs.end(), std::back_inserter(ret));
		}
	}

	return ret;
}

static void GetKeyboardGenericBindingMapping(std::vector<std::pair<GenericInputBinding, std::string>>* mapping)
{
	mapping->emplace_back(GenericInputBinding::DPadUp, "Keyboard/Up");
	mapping->emplace_back(GenericInputBinding::DPadRight, "Keyboard/Right");
	mapping->emplace_back(GenericInputBinding::DPadDown, "Keyboard/Down");
	mapping->emplace_back(GenericInputBinding::DPadLeft, "Keyboard/Left");
	mapping->emplace_back(GenericInputBinding::LeftStickUp, "Keyboard/W");
	mapping->emplace_back(GenericInputBinding::LeftStickRight, "Keyboard/D");
	mapping->emplace_back(GenericInputBinding::LeftStickDown, "Keyboard/S");
	mapping->emplace_back(GenericInputBinding::LeftStickLeft, "Keyboard/A");
	mapping->emplace_back(GenericInputBinding::RightStickUp, "Keyboard/T");
	mapping->emplace_back(GenericInputBinding::RightStickRight, "Keyboard/H");
	mapping->emplace_back(GenericInputBinding::RightStickDown, "Keyboard/G");
	mapping->emplace_back(GenericInputBinding::RightStickLeft, "Keyboard/F");
	mapping->emplace_back(GenericInputBinding::Start, "Keyboard/Return");
	mapping->emplace_back(GenericInputBinding::Select, "Keyboard/Backspace");
	mapping->emplace_back(GenericInputBinding::Triangle, "Keyboard/I");
	mapping->emplace_back(GenericInputBinding::Circle, "Keyboard/L");
	mapping->emplace_back(GenericInputBinding::Cross, "Keyboard/K");
	mapping->emplace_back(GenericInputBinding::Square, "Keyboard/J");
	mapping->emplace_back(GenericInputBinding::L1, "Keyboard/Q");
	mapping->emplace_back(GenericInputBinding::L2, "Keyboard/1");
	mapping->emplace_back(GenericInputBinding::L3, "Keyboard/2");
	mapping->emplace_back(GenericInputBinding::R1, "Keyboard/E");
	mapping->emplace_back(GenericInputBinding::R2, "Keyboard/3");
	mapping->emplace_back(GenericInputBinding::R3, "Keyboard/4");
}

static bool GetInternalGenericBindingMapping(const std::string_view device, InputManager::GenericInputBindingMapping* mapping)
{
	if (device == "Keyboard")
	{
		GetKeyboardGenericBindingMapping(mapping);
		return true;
	}

	return false;
}

InputManager::GenericInputBindingMapping InputManager::GetGenericBindingMapping(const std::string_view device)
{
	GenericInputBindingMapping mapping;

	if (!GetInternalGenericBindingMapping(device, &mapping))
	{
		for (u32 i = FIRST_EXTERNAL_INPUT_SOURCE; i < LAST_EXTERNAL_INPUT_SOURCE; i++)
		{
			if (s_input_sources[i]->IsInitialized() && s_input_sources[i]->GetGenericBindingMapping(device, &mapping))
				break;
		}
	}

	return mapping;
}

void InputManager::SetPhysicalInputDisabled(bool disabled)
{
	s_physical_input_disabled = disabled;
}

bool InputManager::IsInputSourceEnabled(SettingsInterface& si, InputSourceType type)
{
	if (s_physical_input_disabled)
		return false;

	return si.GetBoolValue("InputSources", InputManager::InputSourceToString(type), InputManager::GetInputSourceDefaultEnabled(type));
}

template <typename T>
void InputManager::UpdateInputSourceState(SettingsInterface& si, std::unique_lock<std::mutex>& settings_lock, InputSourceType type)
{
	if (!s_input_sources[static_cast<u32>(type)])
	{
		// Binding display needs the source object even when its driver is disabled.
		std::unique_ptr<InputSource> source = std::make_unique<T>();
		if (IsInputSourceEnabled(si, type) && !source->Initialize(si, settings_lock))
			Console.Error("(InputManager) Source '%s' failed to initialize.", InputSourceToString(type));

		s_input_sources[static_cast<u32>(type)] = std::move(source);
	}

	// Initialization can release the settings lock, so recheck before updating the source.
	if (IsInputSourceEnabled(si, type))
	{
		if (s_input_sources[static_cast<u32>(type)]->IsInitialized())
		{
			s_input_sources[static_cast<u32>(type)]->UpdateSettings(si, settings_lock);
		}
		else if (!s_input_sources[static_cast<u32>(type)]->Initialize(si, settings_lock))
		{
			Console.Error("(InputManager) Source '%s' failed to initialize.", InputSourceToString(type));
		}
	}
	else
	{
		if (s_input_sources[static_cast<u32>(type)]->IsInitialized())
		{
			settings_lock.unlock();
			s_input_sources[static_cast<u32>(type)]->Shutdown();
			settings_lock.lock();
		}
	}
}

#include "Input/SDLInputSource.h"

#ifdef _WIN32
#include "Input/DInputSource.h"
#include "Input/XInputSource.h"
#endif

void InputManager::ReloadSources(SettingsInterface& si, std::unique_lock<std::mutex>& settings_lock)
{
	UpdateInputSourceState<SDLInputSource>(si, settings_lock, InputSourceType::SDL);
#ifdef _WIN32
	UpdateInputSourceState<DInputSource>(si, settings_lock, InputSourceType::DInput);
	UpdateInputSourceState<XInputSource>(si, settings_lock, InputSourceType::XInput);
#endif
}
