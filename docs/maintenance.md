# Maintaining the fork

What this fork's code relies on that its source doesn't say, and what merges
have broken before.

## The NA2.28 app's runs

Run with `-na228-app`, PCSX2 keeps the behavior players get, as the
[README](README.md#run-by-the-na228-app) lists. Each of those places checks
`Host::RunByNA228App()`; a merge or an upstream update that takes the other side
of one of them loses that run's behavior. Recenter's height, for one, comes
from `RecenterSize::ScreenHeightShare()` in `pcsx2-qt/RecenterSize.h`: 0.75 of
the screen under the app, a fixed 768 pixels otherwise.

## Hotkey sections

Outside the app, hotkeys live in per-category sections such as
`[Hotkeys/System]`; under the app, in plain `[Hotkeys]`. Code or tests that
come from upstream and read or write `"Hotkeys"` directly must go through
`InputManager::GetHotkeyConfigSection`, or they silently miss the binding.

## Game list shortcuts

`QtUtils::KeySequenceFromInputBinding` and `QtUtils::GetHotkeyShortcuts` in
`pcsx2-qt/QtKeyCodes.cpp` turn the game list's hotkey bindings, such as Copy
File Name, into Qt shortcuts. Upstream's file has neither, so taking upstream's side of
a conflict in that file drops them, and the build fails to link. That has
happened twice. The file needs `pcsx2/Host.h` and
`common/SettingsInterface.h` for them.

## Folder savestates

Outside the app and netplay, a savestate is a folder of state files, with its
screenshot beside it as `<folder>.png` (`SaveState_SaveToDirectory`,
`SaveState_GetScreenshotPath`). Under the app and in netplay it is a zip file,
upstream's format (`SaveState_ZipToDisk`, `SaveState_UnzipFromDisk`), which
`VMManager`'s `SavesZipStates()` picks; loading goes by what is on disk. Code
that finds, deletes or backs up a state takes either kind.

The state's GS dump, `GS.gs.zst`, is made on the GS thread after the state is
written, and the CPU thread writes it into the folder later. A backup or a
replacement that happens in between moves or cancels it through
`VMManager::UpdateSaveStateGSDumpPaths`. `GSWriteSavestateGSDump` must call
its callback every time, with no data when there is no renderer. Otherwise
the pending dump never lets go of its folders.

## Toolbar

Outside the app, the toolbar's buttons can be reordered by dragging and hidden
from their context menu or View > Toolbar Buttons; under the app the toolbar
holds the app's buttons for the mode, set up once. The order and the hidden buttons are
kept in `ToolbarActionOrder` and `HiddenToolbarActions` in `[UI]`.
`rebuildToolbar` recreates the buttons after every change. Anything that sets
up the customizable toolbar's buttons therefore runs there, not once at
startup, and that toolbar has its own context menu, so it never gets
`Qt::PreventContextMenu`.

## Status bar

The status bar's fields shrink and shorten their text with an ellipsis when
the window is narrow (`StatusLabel`, `StatusBarButton` in
`pcsx2-qt/MainWindow.cpp`). `StatusBarButton` combines the app's status bar
padding with this shrinking. Merges have brought a second class of
the same name, and dropping either part loses its behavior.

## Hidden runs

PCSX2 started with `-surfaceless` shows no window. Every startup and
command-line error goes through `QtHost::ReportStartupError`, which logs it
and shows a dialog only when a window can show. An error that opens a
`QMessageBox` directly blocks a hidden run on a dialog nobody can see.
