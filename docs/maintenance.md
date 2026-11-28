# Maintaining the fork

What this fork's code relies on that its source doesn't say, and what merges
have broken before.

## Values each build sets for itself

`pcsx2-qt/RecenterSize.h` sets how tall Recenter makes the window. This fork
uses a fixed 768 device-independent pixels (`SCREEN_HEIGHT_SHARE = 0`,
`FIXED_HEIGHT = 768`); the netplay build uses three quarters of the screen's
free height (`0.75`, `0`). A merge that takes the other side's file takes its
values with it.

## Hotkey sections

Hotkeys live in per-category sections such as `[Hotkeys/System]`, never in
plain `[Hotkeys]`. Code or tests that come from upstream or the netplay
build and read or write `"Hotkeys"` directly must go through
`InputManager::GetHotkeyConfigSection`, or they silently miss the binding.

## Game list shortcuts

`QtUtils::KeySequenceFromInputBinding` and `QtUtils::GetHotkeyShortcuts` in
`pcsx2-qt/QtKeyCodes.cpp` turn the game list's hotkey bindings, such as Copy
File Name, into Qt shortcuts. The netplay build's file had neither, so taking the
other side of a conflict in that file dropped them, and the build fails to link.
That has happened twice. The file needs `pcsx2/Host.h` and
`common/SettingsInterface.h` for them.

## Folder savestates

A savestate is a folder of state files, with its screenshot beside it as
`<folder>.png` (`SaveState_SaveToDirectory`, `SaveState_GetScreenshotPath`).
Zip savestate code from upstream or the netplay build does not apply to these
states: `SaveState_AddToZip`, `SaveState_ZipToDisk`, `SaveState_AddEntry`.

The state's GS dump, `GS.gs.zst`, is made on the GS thread after the state is
written, and the CPU thread writes it into the folder later. A backup or a
replacement that happens in between moves or cancels it through
`VMManager::UpdateSaveStateGSDumpPaths`. `GSWriteSavestateGSDump` must call
its callback every time, with no data when there is no renderer. Otherwise
the pending dump never lets go of its folders.

## Toolbar

The toolbar's buttons can be reordered by dragging and hidden from their
context menu or View > Toolbar Buttons. The order and the hidden buttons are
kept in `ToolbarActionOrder` and `HiddenToolbarActions` in `[UI]`.
`rebuildToolbar` recreates the buttons after every change. Anything that sets
up the buttons, such as `EqualizeToolBarButtons`, therefore runs there, not
once at startup. The toolbar has its own context menu, so it must never get
`Qt::PreventContextMenu`.

## Status bar

The status bar's fields shrink and shorten their text with an ellipsis when
the window is narrow (`StatusLabel`, `StatusBarButton` in
`pcsx2-qt/MainWindow.cpp`). `StatusBarButton` combines the netplay
build's padding with this shrinking. Merges have brought a second class of
the same name, and dropping either part loses its behavior.

## Hidden runs

PCSX2 started with `-surfaceless` shows no window. Every startup and
command-line error goes through `QtHost::ReportStartupError`, which logs it
and shows a dialog only when a window can show. An error that opens a
`QMessageBox` directly blocks a hidden run on a dialog nobody can see.
