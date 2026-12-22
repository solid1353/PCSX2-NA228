// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "Config.h"
#include "Input/InputManager.h"
#include "SIO/Pad/PadTypes.h"

#include <memory>

class PadBase;

enum class GenericInputBinding : u8;
class SettingsInterface;
class StateWrapper;

namespace Pad
{
	constexpr size_t DEFAULT_EJECT_TICKS = 50;

	bool Initialize();
	void Shutdown();

	// Returns the default type for the specified port.
	Pad::ControllerType GetDefaultPadType(u32 pad);

	// Reloads configuration.
	void LoadConfig(const SettingsInterface& si);

	// Restores default configuration.
	void SetDefaultControllerConfig(SettingsInterface& si);
	void SetDefaultHotkeyConfig(SettingsInterface& si);

	// Clears all bindings for a given port.
	void ClearPortBindings(SettingsInterface& si, u32 port);

	// Copies pad configuration from one interface (ini) to another.
	void CopyConfiguration(SettingsInterface* dest_si, const SettingsInterface& src_si, bool copy_pad_config = true,
		bool copy_pad_bindings = true, bool copy_hotkey_bindings = true);

	// Returns a list of controller type names. Pair of [name, display name].
	const std::vector<std::pair<const char*, const char*>> GetControllerTypeNames();

	// Returns general information for the specified controller type.
	const ControllerInfo* GetControllerInfo(Pad::ControllerType type);
	const ControllerInfo* GetControllerInfoByName(const std::string_view name);

	// Returns controller info based on the type in the config.
	// Needed because we can't just read EmuConfig when altering input profiles.
	const ControllerInfo* GetConfigControllerType(const SettingsInterface& si, const char* section, u32 port);

	// Performs automatic controller mapping with the provided list of generic mappings.
	bool MapController(
		SettingsInterface& si, u32 controller, const std::vector<std::pair<GenericInputBinding, std::string>>& mapping);

	// Run by the NA2.28 app, maps the keyboard as the app's own layout for pad 1 does, which `layout_si` holds, onto
	// pad `port` in `si`, as automatic mapping maps a device: the pad's other bindings go. False without that layout.
	bool MapNA228AppKeyboard(SettingsInterface& si, const SettingsInterface& layout_si, u32 port);

	// Resolves a pad setting's default from [NA228/<section>Defaults] in `defaults_si` when `app_mode` is true,
	// falling back to `si`'s generic default otherwise or when absent.
	bool GetNA228AppSettingDefaultBool(const SettingsInterface& defaults_si, std::string_view section, const SettingInfo& si, bool app_mode);
	s32 GetNA228AppSettingDefaultInt(const SettingsInterface& defaults_si, std::string_view section, const SettingInfo& si, bool app_mode);
	float GetNA228AppSettingDefaultFloat(const SettingsInterface& defaults_si, std::string_view section, const SettingInfo& si, bool app_mode);
	std::string GetNA228AppSettingDefaultString(const SettingsInterface& defaults_si, std::string_view section, const SettingInfo& si, bool app_mode);

	// Returns a list of input profiles available.
	std::vector<std::string> GetInputProfileNames();
	std::string GetConfigSection(u32 pad_index);

	bool HasConnectedPad(u8 unifiedSlot);

	PadBase* GetPad(u8 port, u8 slot);
	PadBase* GetPad(const u8 unifiedSlot);

	// Sets the specified bind on a controller to the specified pressure (normalized to 0..1).
	void SetControllerState(u32 controller, u32 bind, float value);

	bool Freeze(StateWrapper& sw);

	// Sets the state of the specified macro button.
	void SetMacroButtonState(InputBindingKey& key, u32 pad, u32 index, bool state);
	void UpdateMacroButtons();
}; // namespace Pad
