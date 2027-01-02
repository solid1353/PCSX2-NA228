# Launch options

These command-line options are added or changed by the fork. None of them
changes persistent settings. Options are parsed in `pcsx2-qt/QtHost.cpp`, and
`pcsx2-qt -help` lists them with the upstream options.

Input recording options are described in
[input recording capture](input_recording_capture.md), and `-pnach` and
`-pnach-line` in [PNACH files](pnach.md).

`-input-recording-video <path.mkv> -input-recording-video-frames <first>-<last>`
captures an inclusive range of the power-on recording's frame counter
(`0..total`) with the configured capture encoders and emulated audio, then
shuts down the VM.
Both options, `-input-recording <recording>`, and a boot filename or `-bios`
are required. Capture failures exit nonzero; successful batch capture exits zero. See
[frame-exact video](input_recording_capture.md#frame-exact-video) for output,
completion, and determinism details.

`-capture-script "<statements>"` with a boot ISO runs a frame-exact scripted
take from power-on, with memory conditions, pad 0 input and the same
capture. See [scripted takes](capture_script.md).

## Process overrides

| Option | Effect |
| --- | --- |
| `-surfaceless` | Runs without creating or activating any window; implies `-nogui` and batch mode. It opens no controllers, so physical controllers and their hotkeys do not reach it; only PINE and input recordings drive it. |
| `-mute` | Mutes audio output. |
| `-read-only-settings` | Prevents every settings INI write. |
| `-setting <Section>/<Key>=<Value>` | Overrides a setting before VM boot for this process, ahead of the settings file and game settings. May be repeated; the last value for the same section and key wins. The override is kept in memory and is never saved. |
| `-pine-port <port>` | Uses PINE slot `1024` through `65535` when PINE is enabled. |
| `-savestate-folder <path>` | Saves and loads every savestate in this folder instead of the Savestates folder, creating it if missing: slots, hotkeys, PINE, and input recording capture savestates. |
| `-textures-folder <path>` | Uses this folder instead of the Textures folder, creating it if missing: texture dumps go to `<path>/<serial>/dumps/` and replacements load from `<path>/<serial>/replacements/`. |
| `-input-recording-folder <path>` | Uses this InputRecordings folder for the process: hotkey saves, menu dialogs, and relative `-input-recording`/`-input-recording-create` paths. Relative folder paths resolve from the launch working directory. Missing folders and parents are created only when writing a recording. |
| `-centered-window` | Sizes the game window to the presented image without borders, with its frame 768 pixels tall independent of display scaling, centers it on its screen, and suppresses starting fullscreen. The window follows later aspect-ratio changes. |
| `-no-recenter` | Turns off the **Recenter Window On Aspect Change** setting for the run, so the window keeps the position it is given. `-centered-window` still applies. |
| `-no-side-frames` | On Windows, the main window has no left, right or bottom frame: its content reaches its window edges, which equal its visible frame (`DWMWA_EXTENDED_FRAME_BOUNDS`), so tiled windows meet with no frame between them. The title bar and its buttons stay; those three edges no longer resize the window or cast a shadow. Maximized and fullscreen windows are unaffected. |

For `-setting`, the section is everything before the last `/` before the first
`=`, and the key is the remaining part before `=`. Both must be non-empty.
The value may be empty and may contain `/` or `=`. Quote the entire argument
when it contains spaces. A missing or malformed argument fails the launch
with an error. Values use the same format as the corresponding INI setting.

Use `-setting EmuCore/Speedhacks/EECycleRate=0` with `-capture-script` or
`-input-recording` to run a take at its recorded EE cycle rate regardless of
the user's global or game settings. Overrides also survive settings reloads
and VM restarts within the process.

Without `-centered-window`, the **Recenter Window On Aspect Change** interface
setting (`RecenterGameWindow` in `[UI]`, on by default) gives every game the
same sizing and centering outside fullscreen, at start and on each later
aspect-ratio change.

## Speed

`-turbo` and `-unlimited` keep their upstream meaning. The fork adds:

| Option | Effect |
| --- | --- |
| `-turbo-for <seconds>` | Uses Turbo for the given time after the game starts, then Normal. |
| `-unlimited-for <seconds>` | Uses Unlimited for the given time after the game starts, then Normal. |
| `-unlimited-for-frames <frames>` | Uses Unlimited for the given number of emulated frames, then Normal, or Turbo when `-turbo` is also given. A VM reset starts the count again. |

A timed mode returns to Normal only if the speed is still that mode. Timed
and frame-counted options cannot be combined with each other or with
`-unlimited`, and the timed options cannot be combined with `-turbo`.

Without a speed option, standalone PCSX2 reads the project's default launch
profile each time it boots an [original disc](content_folders.md#content-aliases)
or an NA2.28 build directly from ISO. An original needs an exact catalog match.
A build needs the [NA2.28 disc marker](../pcsx2/NA228Widescreen.h) because
its serial is shared with an original. An unlisted game uses the profile's
`*` frame count. A reset restarts the countdown. When no profile applies,
**Start Games in Unlimited Mode** controls whether the game starts and resets
in Unlimited.

## Memory cards

| Option | Effect |
| --- | --- |
| `-memory-card <path>` | Uses an existing card file or folder card as the port 1 card: a file as a file card, a folder as a folder card. Other slots keep their settings. |
| `-memory-card none` | Disconnects every slot, including multitap slots. `none` is case-insensitive; give a path to use a file named `none`. |
| `-discard-memory-card-writes` | Reports every memory card write and erase as successful without changing any card. |
| `-volatile-memory-card` | Keeps file card changes in RAM for the life of the process. Folder card changes stay in memory and are dropped when the card is closed or reindexed (game boot or emulation stop). |

When `-memory-card` is repeated, the last one applies.

Outside volatile mode, file cards and folder cards' files are opened with shared
access, so other processes can open the same file. In discard mode they are opened read-only,
the card checksum is not written back, and the memory card never reports
busy, so savestates, state loads, and shutdown are not blocked by card
activity.

In volatile mode, each file card is read once into RAM and later reads see
the writes and erases made during the process, including after the card is
reopened. A missing or empty card file starts as a blank 8 MB card in RAM, and
raw `.bin` or `.mc2` cards are converted in RAM. Source files are never
written. Folder card changes stay in memory and are dropped when the card is
closed or reindexed (game boot or emulation stop), without writing to its folder.

`-volatile-memory-card` cannot be combined with
`-discard-memory-card-writes`, and it replaces the discard mode that
`-agent-replay` otherwise selects.

## Agent replay

`-agent-replay` starts an input recording replay for analysis over
[PINE](pine_agent_control.md). It implies `-surfaceless` and batch mode, mutes
audio, enables PINE, prevents settings writes, and discards memory card writes
unless `-volatile-memory-card` is given. The replay starts paused, and the
**Start Games in Unlimited Mode** setting is ignored.

It requires `-input-recording` playback and `-pine-port`, and it cannot be
combined with capture options or speed options. Batch mode exits PCSX2 when
the VM shuts down, for example after the PINE shutdown opcode.

## Live room timing

The desktop app can pass `-netplay-room-timing <minimum>,<cap>` alongside
`-na228-app` and either `-netplay-host <code>` or `-netplay-join <code>`.
Supply one pair without spaces, for example `0,5` (the default). Minimum input
delay ranges from 0 to 8 frames and the rollback limit from 1 to 8 frames.

Before boot, both peers [agree on the input delay and rollback limit](../pcsx2/Netplay.cpp).
The delay can exceed the supplied minimum to keep late inputs within the
rollback window. It stays fixed for the match so ping spikes cannot change
the timing of a move.

The development overrides `-netplay-delay` and `-netplay-rollback` select
fixed timing instead (defaults 2 and 5 for omitted values). They cannot be
combined with room timing.

The [match summary](netplay_timing.md#match-summary) records the values used.

## Rollback proof

These options serve the tests that prove rollback netcode keeps a replayed
match identical. Each goes with `-netplay-replay`; a launch without it fails
with an error.

| Option | Effect |
| --- | --- |
| `-netplay-digest <file>` | At every frame boundary writes one line to the file: the frame that starts there, then `name=hash` for each part of the console's state, separated by spaces. |
| `-netplay-digest-detail <frame>` | With `-netplay-digest`, at that frame also writes `<file>.<frame>.blocks`: one line per 64 KB block, `ee <address> <hash>` for EE RAM, then `iop <address> <hash>` for IOP RAM, the address in 8 hex digits. |
| `-netplay-test <mode>=<value>` | Runs one of the proof's tests. `caches=<seed>`, the seed decimal or `0x` hex: at the frame boundaries the seed picks, about one in sixty and the same frames every run, clears every recompiler cache as a state load does (the block tracking, then `ClearCPUExecutionCaches`), logging a line each time. |

An unknown `-netplay-test` mode makes PCSX2 quit at once with
`Unknown -netplay-test mode: '<mode>'`, on stderr when it runs hidden, which
is how the proof learns what a build supports. The modes `restore` and
`rollback` come with later steps.

A frame boundary is where a session's CPU loop leaves at each VSync, as the
event test that held the VSync returns. The frame written there is the one
whose inputs the VSync just wrote into the pads, counted from 0 as the
replay's recording counts them; the emulation from power-on or the starting
state to the first VSync has no line. Every hash is XXH3 64-bit, 16 hex
digits. Writing the digest only reads the console's state. The file is
flushed after each line and closed when the session ends, however it ends;
a replay played again after its end writes nothing more.

The parts, in the order a line gives them, are defined in
`pcsx2/StateDigest.cpp` (`DigestConsole`): each memory (`ee_ram`, `iop_ram`,
`scratchpad`, `ee_hw`, `iop_hw`, `iop_page`, `sif_regs`, `gs_regs`,
`vu0_data`, `vu0_code`, `vu1_data`, `vu1_code`, `spu2_ram`, `spu2_regs`), then
what savestates hold besides (`cpu`, `fpu`, `iop`, `tlb`, `cycles`,
`ee_counters`, `iop_counters`, `spr_dma`, `vif`, `gif`, `ipu`, `sif`, `sio0`,
`sio2`, `pads`, `cdvd`, `cdr`, `spu2`, `vu0`, `vu1`, `mvu0_lpstate`,
`mvu1_lpstate`, `ba_dve`), then what savestates leave out
(`iop_event_action`, `queued_dma`, `sif1_dma_stall`, `ipu_carried`, `fmv`,
`spu2_irq_dma`, `spu2_voice_blocks`, `nvram`, `pad_inputs`). `cpu` and `iop`
leave out `cpuRegs.code` and `psxRegs.code`, which the recompilers write as
they compile. Host pointers never reach a hash: SPU2's DMA pointers count as
offsets into IOP RAM, and each voice's decoded block as its place in the ADPCM
cache.

## Tests

`tests/ctest/core/launch_setting_tests.cpp` covers override parsing, repeated
keys, precedence over global and game settings, reloads, and saving the INIs
without the overrides.

`tests/ctest/core/memory_card_tests.cpp` covers volatile cards: RAM-only
writes and erases across reopens, missing cards, raw card conversion, and
folder card changes retained across frames and dropped on close or reindex.
