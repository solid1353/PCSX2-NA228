# PINE agent control

The fork extends PINE protocol version 1 with opcodes `0x10` through `0x2A`
and `0x80` through `0x88`.
Opcodes `0x00` through `0x0F` keep their upstream meaning. The server is in
`pcsx2/PINE.cpp` and the CPU debugger in `pcsx2/PINEDebugger.cpp`.

## Transport and framing

PINE listens on TCP `127.0.0.1` at the configured slot on all platforms.
The default port is `28011`. The
[`-pine-port`](launch_options.md#process-overrides) launch option changes it
for one process.

All integers are little-endian. A request is `u32 total_size` (including the
size field) followed by one or more commands, each an opcode byte and its
arguments. Clients have separate connections. The server serializes messages
and executes each message's commands in order. A successful reply is
`u32 total_size, u8 0x00` followed by each command's reply payload. If any
command fails, the whole reply is `u32 5, u8 0xFF`; commands earlier in the
same message have already run.

## Netplay sessions

An active netplay session, including match replay and starting state
creation, rejects memory writes (`0x04` through `0x07`), patch reloads
(`0x10`), cache resets (`0x14`) and CPU debugger commands (`0x22` through
`0x2A`).
Memory reads, screenshots, status and the netplay opcodes remain available.
[Agent input](#agent-input-opcodes) reaches the console through the session's
own input handling.

The `0x80` status reply includes `cap=<frames>` once the live room reports
its input delay. This is the configured maximum rollback depth for the match,
including when both peers use the default. It stays fixed even during periods
with no corrections. Other sessions omit this field.

During a connected live match, `0x88` takes `u8 1, u16 lag_ms, u16 jitter_ms`
and replies `u8 1`. Each new incoming packet waits for `lag_ms` plus a random
delay from zero through `jitter_ms`. Queued packets keep their arrival times.
Send the command to both peers to change both directions. Two zeros remove
the added delay. The command fails outside live play.

## CPU debugger

Use the same persistent TCP connection for all commands in a session. Each
request below starts with the opcode and `u8 1`. Every successful payload
starts with `u8 1`. The table omits those bytes. Fields are packed, with no
padding. `str` is a little-endian `u16` byte count followed by exactly that
many UTF-8 bytes, without a terminator. All addresses are unsigned.

| Opcode | Request | Reply |
| --- | --- | --- |
| `0x22` inspect | `u8 cpu` | `context` |
| `0x23` registers | `u8 cpu` | `u16 count`, then count × `{u8 category, u8 index, u16 bits, str group, str name, u8 value[16]}` |
| `0x24` threads | `u8 cpu` | `u16 count`, then count × `{u32 tid, pc, entry, priority, status, wait, wait_id}` |
| `0x25` stack | `u8 cpu, u32 tid` | `u16 count`, then count × `{u32 entry, pc, sp, i32 size}` |
| `0x26` add | `point` | `u32 id` |
| `0x27` remove | `u32 id` | none |
| `0x28` list | none | `u16 count`, then count × `{u32 id, point}` |
| `0x29` run until or step | `u8 cpu, u8 mode, u32 max_vblanks, str condition` | `context` |
| `0x2A` evaluate | `u8 cpu, str expression` | `u64 value` |

`cpu` is 1 for EE or 2 for IOP. These commands require a valid offline VM,
including read-only input replays. Pause with `0x12` before inspecting CPU
data, changing points or starting a run. Inspect and list also work while
running. A running inspection is a sample. Collect a stable snapshot by
reading registers, stack and memory while paused after `0x29`.

`context` is `u8 cpu, u8 paused, u8 reason, u8 access`, then **ten u32**
fields in order `vblank, replay_frame, replay_total, pc, instruction, id,
hit_pc, hit_instruction, address, size`, then `str disassembly`. The text
describes the instruction at the current PC. An unreadable instruction
has value zero and empty text. Both replay fields are `0xffffffff` outside
a replay. Inspect returns the requested CPU. Run returns the CPU that hit,
or the requested CPU for a non-hit stop.

| Reason | Meaning |
| --- | --- |
| 0 | No recorded stop for this CPU |
| 1 | Execution breakpoint |
| 2 | Watchpoint |
| 3 | Run condition true |
| 4 | VBlank limit |
| 5 | Instruction step target reached |
| 6 | End of replay |
| 7 | Other pause, including an independent debugger stop |
| 8 | Condition evaluation failed |

For reasons 1 and 2, `id` identifies the triggering point and `hit_pc` and
`hit_instruction` identify the instruction before it executes. A delay-slot
hit can have its branch at `pc` and the slot at `hit_pc`. A watchpoint also
reports `access` (1 read, 2 write), actual virtual start `address` and
access width `size` in bytes. Unused hit fields are zero.

`point` is `u8 cpu, u8 kind, u32 address, u32 size, str condition`.
Kind 1 is execution at an aligned PC with size 4. Kinds 2, 3 and 4 watch
CPU reads, writes or both over the half-open interval starting at address
with positive byte size. The range must not wrap. A session can hold 256
points. CPU watchpoints cover overlapping guest instructions, excluding
DMA and host memory edits.
Watchpoints check the same EE address aliases as the desktop debugger
and the IOP's masked physical address, including mirrored RAM. Hit details
retain the actual virtual address. A branch and its slot are inspected
together from the state before the branch. An annulled branch-likely
slot cannot hit.
Conditions use PCSX2 debugger expressions, up to 1024 bytes. An empty
condition means unconditional. The first matching point in insertion order
wins. IDs are nonzero. Removing ID zero clears this connection's points.
List returns only this connection's points. A second connection cannot take
over another connection's active debugger. Disconnect, reset and shutdown
clear the relevant session without deleting desktop debugger points.

Mode 0 continues to any installed point, a nonzero condition, the VBlank
limit, replay end or another pause. A nonempty run condition is checked
before resuming and at each VBlank after the input poll. For an exact
instruction condition, install a conditional point first. Modes 1, 2 and
3 step into, over and out respectively and take an empty condition. A
branch includes its delay slot. Over skips calls. Out requires an available
caller. All modes require a positive VBlank bound. Stops leave the VM paused.
Resume skips the triggering instruction's checks once so it can execute.
An invalid request, unavailable step target or a stopped VM returns standard
PINE failure. No command changes read-only replay input.

Registers carry raw little-endian bits. Thread status is the BIOS value
(1 running, 2 ready, 4 waiting, 8 suspended, 12 suspended and waiting,
16 dormant). Wait codes 0 through 7 mean none, semaphore, sleep, delay,
event flag, mailbox, variable pool and fixed pool. For stack, `0xffffffff`
selects the running CPU. Frames are innermost first. An unavailable thread
list or stack can be empty, especially before BIOS initialization.

## VM control opcodes

Each of these opcodes fails when no VM is running, and `0x10` and `0x14` fail
during a [netplay session](#netplay-sessions).

| Opcode | Arguments | Reply payload | Behavior |
| ---: | --- | --- | --- |
| `0x10` | none | none | Reloads patches from disk and clears CPU execution caches, then replies. |
| `0x11` | none | none | Queues a screenshot with the default snapshot name. |
| `0x12` | none | none | Pauses the VM, then replies. |
| `0x13` | none | none | Resumes the VM, then replies. |
| `0x14` | none | none | Clears CPU execution caches, then replies. |
| `0x15` | `u8 pad, u8 button, u16 milliseconds` | none | Presses one DualShock 2 button, waits on the PINE thread, then releases it. |
| `0x1F` | `u8 1`, `u32 length`, path bytes | `u8 1` | Saves a screenshot as PNG to an exact path, then replies once the file is written. |

For `0x15`, `pad` is a unified slot (see [pad slots](#pad-slots)) holding a
DualShock 2, `milliseconds` is `1` through `1000`, and `button` is a digital
input in this order: Up `0`, Right `1`, Down `2`, Left `3`, Triangle `4`,
Circle `5`, Cross `6`, Square `7`, Select `8`, Start `9`, L1 `10`, L2 `11`,
R1 `12`, R2 `13`, L3 `14`, R3 `15`.

`0x1F` takes an absolute path of 1 through 32,768 bytes, without NUL characters,
ending in `.png` (case-insensitive), and needs no replay or pause. It captures
the next presented frame, or the current frame while paused, at the size and PNG
compression of ordinary screenshots, and replies only after the file is written.
It fails on an invalid path, while another screenshot is pending, when the image
cannot be rendered or written, or when no frame is presented within 30 seconds.

## Video capture opcodes

Both commands accept a running or paused VM, including a surfaceless instance.
Each request starts with protocol version `1`, and each successful reply
payload consists of that same version byte.

| Opcode | Request after the version | Reply payload after the version |
| ---: | --- | --- |
| `0x20` start video capture | `u32 length`, path bytes | none |
| `0x21` stop video capture | none | none |

- **Start** takes an absolute UTF-8 path of 1 through 32,768 bytes with no
  NUL terminator, ending in `.mkv` (case-insensitive). The parent directory
  must exist and an existing file at the path is overwritten. The capture
  includes video and game audio, even with host playback muted. Resolution,
  display aspect ratio, codecs and encoder options come from the same
  capture pipeline as the GUI. The reply follows encoder initialization
  and writing the container header. Start fails if a capture is already
  active, the path is invalid, or setup fails. If the game has yet to set
  a supported video mode or automatic capture resolution is still zero,
  start returns the standard failure reply. Retry after the game renders.
- **Stop** drains pending frames and the encoders, writes the container
  trailer, and closes the file before replying. It fails if no capture is
  active, if no video frames were written, or if encoding or finalization
  fails or the file cannot be reopened for reading.

Both commands return the standard failure reply if there is no valid VM.
For frame-stepped capture, start while paused, advance the shot's frames,
then stop while paused. A GS reopen or hardware reset can split the
recording into numbered parts, as with GUI capture.

## Agent input opcodes

Agent input replaces the complete state of chosen controllers after each host
input poll. Every agent request starts with protocol version `1`, and every
successful reply payload starts with that version byte.

| Opcode | Request after the version | Reply payload after the version |
| ---: | --- | --- |
| `0x16` set states | `u8 count`, `count` records | none |
| `0x17` step | `u32 frames`, `u8 count`, `count` records | `u32 start_frame, u32 end_frame` |
| `0x18` get states | `u8 count`, `count` slot bytes | `u8 count`, `count` × `{u8 slot, u8 controlled, u8 state[18]}` |
| `0x19` release | `u8 count`, `count` slot bytes | none |

A record is `{u8 slot, u8 state[18]}`. Set, step, and get take one through
eight unique slots; release takes zero through eight, where zero releases
every slot owned by the requesting connection. `frames` must be positive.
Every slot named by set, step, or get must hold a DualShock 2. A set or
step that would take over another connection's slot fails as a whole.

- **Set states** installs persistent overrides for the listed slots and applies
  them immediately. Other controlled slots keep their states. Overrides stay
  until they are replaced, released, or cleared by a failure.
- **Step** installs the listed states for the duration of the step only, runs
  exactly `frames` frames, and then restores what those slots had before the
  step: a persistent override returns, and a slot that was not controlled is
  released and set to neutral. Slots not listed keep their persistent
  overrides. The reply is sent after the step completes, so the PINE thread is
  blocked for the whole step.
- **Get states** reports, for each requested slot, whether an override
  controls it and the pad's effective state after overrides are applied.
- **Release** removes overrides from the listed slots, ignores listed slots
  owned by other clients or uncontrolled, and sets each released slot to neutral. Host input
  is no longer overridden for those slots.

Agent input is refused while an input recording is replaying. It is allowed
with no active recording and while recording, in which case the recording
stores the overridden input.

### Pad slots

Unified slots are `0` = port 1, `1` = port 2, `2`–`4` = multitap 1B–1D, and
`5`–`7` = multitap 2B–2D.

### State format

The 18-byte state is the input recording's DualShock 2 layout:

| Bytes | Content |
| --- | --- |
| `0` | Active-low buttons: bit 0 Select, 1 L3, 2 R3, 3 Start, 4 Up, 5 Right, 6 Down, 7 Left. |
| `1` | Active-low buttons: bit 0 L2, 1 R2, 2 L1, 3 R1, 4 Triangle, 5 Circle, 6 Cross, 7 Square. |
| `2`–`5` | Analog axes `RX, RY, LX, LY`; `0x7F` is centered. |
| `6`–`17` | Pressure for Right, Left, Up, Down, Triangle, Circle, Cross, Square, L1, R1, L2, R2. |

Neutral is `FF FF 7F 7F 7F 7F` followed by twelve zero bytes. Because each
record is a complete state, a step never inherits a button from an earlier
request for the slots it lists.

### Step frame intervals

`start_frame` and `end_frame` are values of the emulator's VBlank frame
counter, and a successful step satisfies
`(end_frame - start_frame) mod 2^32 == frames`.

- **Paused VM.** The step applies its states, frame-advances `frames`
  VBlanks, and reports the counter before advancing and after the advance
  pauses. The previous states are restored after the final frame's input
  poll has been processed, and the VM stays paused.
- **Running VM.** The step starts at the next input poll and covers `frames`
  consecutive polls. It reports the half-open interval from the first polled
  frame to one past the last. The previous states are restored at the
  following poll, before a recording samples it, so the game consumes the
  step's input for the full final frame. The VM keeps running.

### Fail-closed behavior

A failed agent request clears the requesting connection's overrides, aborts
its step, sets the released slots to neutral and returns the standard failure
reply. Failures include a malformed or wrongly versioned request, a missing VM, a
replay conflict, a slot without a DualShock 2, a step while another step is
in progress, and a step that cannot start or whose frame advance does not
start.

Disconnect releases only that connection's overrides. An unexpected pause
during a step clears that step owner's overrides. VM reset, shutdown or
switching into replay clears all overrides. Released slots return to neutral.

## Replay analysis opcodes

These opcodes inspect a read-only input recording replay. Every request
starts with protocol version `1`, and every successful reply payload starts
with that version byte.

| Opcode | Request after the version | Reply payload after the version | Requires |
| ---: | --- | --- | --- |
| `0x1A` status | none | `u32 replay_frame, u32 total_frames, u32 vblank` | Replay |
| `0x1B` step | `u32 vblanks` | `u32 start_replay_frame, u32 end_replay_frame, u32 start_vblank, u32 end_vblank` | Paused replay |
| `0x1C` screenshot | `u32 length`, path bytes | none | Paused replay |
| `0x1D` shutdown | none | none | Paused replay, or paused [agent replay](#agent-replay) |
| `0x1E` GS dump | `u32 frames`, `u32 length`, path bytes | none | Paused replay |

"Replay" means an active input recording that is replaying and not recording.

- **Step** advances a positive number of VBlanks forward and pauses again. It
  fails when the step would pass the recording's last frame. A successful step
  advances the replay frame by exactly `vblanks`, and the VBlank counter by the
  same amount, except that a step starting at replay frame `0` and VBlank `0`
  advances the VBlank counter by `vblanks - 1`. Any other result is a failure.
- **Screenshot** writes a PNG to an absolute path of 1 through 32,768 bytes
  without NUL characters, using the same encoder and size as savestate
  screenshots, and replies after the file is written.
- **Shutdown** requests a VM shutdown and replies without waiting for it to
  finish.
- **GS dump** takes a positive GS frame count and an absolute path ending in
  `.png` (case-insensitive) with the same length limits. It queues a GS dump and
  replies once the request reaches the GS thread. The dump is written while
  later frames run: the path without `.png` is the base name for the dump
  (`.gs`, `.gs.xz`, or `.gs.zst`, following the GS dump compression setting)
  and for a screenshot. A request made while another snapshot is pending is
  ignored but still replies successfully.

A failed replay-analysis request returns the standard failure reply and does
not change agent input overrides. A replay step in progress is aborted when
its own connection ends or the VM resets or shuts down. Another client's
disconnect has no effect.

## Agent replay

The [`-agent-replay`](launch_options.md#agent-replay) launch option starts an
input recording replay paused, without a window, for analysis through these
opcodes. Replays launched without it can be analyzed the same way. A replay
that reaches its last frame pauses; resuming it there ends the replay, after
which the other replay-analysis opcodes fail and, in agent replay, shutdown
still succeeds once the VM is paused again.

## Lifecycle limitations

- A debugger run checks the client connection while awaiting a stop.
  The server checks for a disconnect during `0x17` or `0x1B` only after
  that step finishes.
- Disabling PINE or changing its slot while a step is in progress can
  deadlock. The new setting is applied on the CPU thread, which calls
  `PINEServer::Deinitialize()` and joins the PINE thread while that thread
  waits for the CPU thread to finish the step. Nothing aborts the step before
  the join. The same wait affects synchronous PINE requests that are
  waiting for the CPU thread at that moment. The debugger commands use
  asynchronous CPU calls and abandon their wait on shutdown.
- A failed VM-control, upstream, unknown, video capture, or replay-analysis command does not
  clear installed agent overrides. They remain until released, replaced, or
  cleared by an agent failure, disconnect, reset, or shutdown.

## Tests

- `tests/ctest/core/pine_agent_control_tests.cpp` covers agent opcode values,
  request parsing and rejection, slot ownership, override and step-scoped restore
  state, running-step frame sequencing and half-open intervals, the
  recording/replay rule, and the state layout.
- `tests/ctest/core/pine_debugger_tests.cpp` covers framing, limits, point
  validation, IOP transfers, expression failures and signed, partial and
  aligned access ranges.
- `tests/ctest/core/pine_replay_analysis_tests.cpp` covers replay-analysis
  request parsing, path validation, the read-only replay rule, step bounds,
  interval matching, and the versioned Matroska capture path.
