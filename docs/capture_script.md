# Scripted takes

`-capture-script "<statements>" <boot.iso>` runs a take inside the emulator,
starting at power-on. The argument contains the script itself, not a filename.
Statements are separated by `;`; a final `;` is optional. Pass the entire
script as one argument, including on macOS. Names are lowercase.

```text
-surfaceless -mute -unlimited -capture-script "wait [[0x00607604]+8]>>16 == 4 within 7200; run 60; capture D:\out\take.mkv; run 30; hold cross; run 4; hold none; run 300; stop" "game.iso"
```

## Statements

| Statement | Effect |
| --- | --- |
| `wait <condition> within <frames>` | Execute frames and check the condition at each completed VSync. The last allowed frame may satisfy it; otherwise fail at that boundary. Always executes at least one frame. |
| `wait <read> changes within <frames>` | Snapshot the read when the statement starts, then execute frames until its value differs at a completed VSync. Always executes at least one frame; the last allowed frame may satisfy it, otherwise fail. |
| `load <path>` | Read and validate a text memory file, then write its bytes to EE RAM before the next interval. Consumes no frames. Relative paths use the working directory. Spaces are accepted; optional double quotes around the path are removed. |
| `run <frames>` | Execute that many VSync intervals. Zero is allowed. |
| `hold <buttons>` | Replace pad 0's held buttons for the next interval and all following intervals until another `hold`. |
| `sticks <rx> <ry> <lx> <ly>` | Replace pad 0's right X/Y and left X/Y stick bytes for the next interval and following intervals until another `sticks`. Each axis is an integer in 0–255, decimal or hexadecimal. |
| `capture <path.mkv>` | Arm video and audio capture for the next interval. The parent folder must exist; replace an existing file. Relative paths use the working directory. Spaces in the path are accepted; optional double quotes around the path are removed. |
| `stop` | Drain and finalize the active capture before executing another statement. |
| `log <path> <read> ...` | Log the reads after every completed VSync from the next interval on (see [logging memory](#logging-memory)). |
| `log stop` | Close the open log. |
| `hook <pc> <word> counter <read> record [<reg>+<offset>] port <offset> packet <offset> nonzero <reg>` | Install the pad-read hook before boot (see [input at the game's pad read](#input-at-the-games-pad-read)). Only as the first statement. |
| `updates <condition or change> within <frames> for <count> [log <path> <read> ...]` | Start the update-keyed part at the hook and wait until it starts. |
| `at <update> [pad0\|pad1] hold <buttons>` / `at <update> [pad0\|pad1] sticks <rx> <ry> <lx> <ly>` | Change a pad's state at that update of the update-keyed part. |

Buttons are `cross`, `circle`, `square`, `triangle`, `up`, `down`, `left`,
`right`, `l1`, `l2`, `l3`, `r1`, `r2`, `r3`, `start`, and `select`, joined
with `+`. `hold none` releases the buttons without changing the sticks.
Both pads start neutral, with all stick axes at 127, and pressure buttons use
full pressure. Host pad bindings and macros cannot supply input during a script.

`hold` and `sticks` drive pad 0, the first controller port. Prefix them with
`pad1` to drive pad 1, the second port, instead; `pad0` names pad 0
explicitly. Each pad keeps its own buttons and sticks, so one pad's statements
never change the other's:

```text
hold start; pad1 hold start; run 2; hold none; pad1 hold none
```

Stick values and their order exactly match recording pad bytes 2–5:
right X, right Y, left X, left Y. Zero is left/up, 255 is right/down, and
127 is centered. `sticks 127 127 127 127` centers both sticks. Button and
stick statements are independent, so both can remain held across `run` and
`wait` statements. For example:

```text
sticks 127 127 255 127; hold cross; run 30; hold none; sticks 127 127 127 127
```

Instant statements consume no frames. `capture take.mkv; run N; stop` writes
exactly N frames and the SPU2 samples produced during those intervals. A
capture must have a matching `stop`; nested captures, stopping without capture,
and an empty capture fail. Multiple captures in one script are supported.

## Conditions

A comparison is `<read> <operator> <number>`. Operators are `==`, `!=`, `<`,
`<=`, `>`, and `>=`. Join comparisons with `&&` and `||`; `&&` binds tighter.

Reads are `[address]` (u32), `h[address]` (u16), `sh[address]` (s16), and
`b[address]` (u8), using little-endian EE RAM. An address is a number or a
nested read followed by any number of `+number` offsets. Each read may have
one `>>number` and one `&number`, evaluated in their written order. Shifts
are 0–31 and arithmetic for signed reads. Masks are unsigned 32-bit values.
Numbers are decimal or `0x` hexadecimal; a comparison's right side also
accepts negative numbers for signed reads.

Null pointer dereferences, overflowing addresses, and reads that cross or
lie outside exposed EE RAM make their comparison false, including `!=`.
A literal address zero is valid RAM. Pointer aliases outside that RAM range
are not mapped. Nesting is limited to 64 reads.

```text
wait [[[0x00607620]+0x34]] != 0 && [[[0x00607620]+0x34]] != 1 && [[[0x00607620]+0x34]] != 6 within 7200
```

Change waits accept the same reads, widths, shifts, and masks as comparisons.
They compare the resulting value against the snapshot taken at the start of
that statement, including after preceding instant statements. A failed read
counts as unchanged; if the initial read fails, the wait times out.

```text
wait [[0x006073FC]+8]>>16&0xff changes within 120
```

## Loading memory

Each non-empty line of a load file is `<address> <hex bytes>`. Blank lines and
surrounding whitespace are accepted. The address uses the syntax inside a
condition read: a decimal or `0x` number, or a nested read, followed by any
number of `+number` offsets. Hex bytes are one uninterrupted, non-empty string
of an even number of hexadecimal digits, without a `0x` prefix, written in
their listed order. For example:

```text
0x100 1234abcd
[0x006073FC]+0x10+4 01000000
```

The whole file is read and validated when `load` executes. Missing or unreadable
files, malformed lines, odd hex digits, failed pointer reads, address overflow,
or any write outside exposed EE RAM fail the script and write nothing from
that file. All pointers resolve against RAM before any writes are applied;
overlapping writes apply in file order. Literal address zero is valid.

Load the random generator state and update counter at the fight's start, then
wait for the counter to change before capturing:

```text
load "fight start.txt"; wait [0x100] changes within 120; capture take.mkv; run 300; stop
```

## Logging memory

`log <path> <read> [<read> ...]` creates or replaces the file at `<path>`;
its parent folder must exist, and relative paths use the working directory.
Because reads follow it, a path containing spaces must be written in double
quotes. After every completed VSync from the next interval on, the log gains
one line: the frame index since the `log` statement, starting at 0, then each
read's value, separated by tabs and ending in LF. Logging continues through
`run`, `wait`, and captures, and a script may log without capturing.

Reads are those of [conditions](#conditions), printed in decimal after their
shift and mask, plus `f[address]`, which prints the 32-bit float with nine
significant digits so it reads back exactly. `f[]` takes no shift or mask and
appears only in logs. A read that fails, such as one through a null pointer,
prints `-` without failing the script.

`log stop` closes the log; a new `log` closes the previous one, and the
script's end or failure closes it too. A file that cannot be created fails the
script. For example, a word and a float behind a pointer for 600 frames:

```text
log "values 60fps.txt" [0x00100000] f[[0x00100004]+0x10]; run 600; log stop
```

## Input at the game's pad read

VSync-keyed input reaches the emulated pad at VSync start, and the game reads a
copy of it that the IOP sends over afterwards, so whether a given game update
sees it depends on emulated timing. The pad-read hook instead writes the
script's pad state into the game's own copy of the packet, right after the game
makes it and before it decodes it, and keys input changes to the game's update
counter:

```text
hook 0x00113844 0x<word> counter [[0x006073FC]+0x194] record [sp+0x70] port 0x47 packet 0x08 nonzero v0;
wait [[0x00607604]+8]>>16 == 4 within 7200;
updates [[0x00607604]+8]>>16 == 4 within 600 for 400 log "updates.txt" [[0x006073FC]+0x194] [[0x006073FC]+0x80];
capture take.mkv; run 400; stop;
at 30 hold cross; at 34 hold none
```

- `hook` names the instruction the hook runs at and the word expected there.
  It runs every time the EE reaches that PC, in the recompiler without
  splitting its block and in the interpreter, and never pauses or changes
  emulated timing. A run over any other word is ignored, since boot code or
  another overlay may sit at that address. The PC must not be a branch delay
  slot. Registers are named as in MIPS (`zero`, `at`, `v0`, … `sp`, `fp` or
  `s8`, `ra`).
- At each run, the pad record is the word at `<reg>+<offset>`, its port is the
  byte at record+`port`, and the packet copy starts at record+`packet`. The
  hook writes that port's buttons, active-low, at packet+2 and +3, the sticks
  at +4 to +7, and the 12 pressures at +8 to +19 (Right, Left, Up, Down,
  Triangle, Circle, Cross, Square, L1, R1, L2, R2), 0xFF for a held button
  and 0 otherwise. It writes only during the update-keyed part.
- `updates` arms the part and waits, like `wait`, until it starts: at the
  first hook run for port 0 at which its condition holds, or at which its read
  differs from the value it had when the statement ran. That run is update 0;
  each later counter value is the next update, and the hook runs for port 0
  and then port 1 within an update. The part lasts `<count>` updates and ends
  at the first run of the update after them. Statements after `updates`,
  such as `capture` and `run`, keep counting VSyncs beside it, and the script
  completes only once both are done. A `load` that runs during the part may
  set the counter: port 0's next run then starts the next update at whatever
  counter it finds, and continuity is checked from there.
- `at <update>` statements may come anywhere after `updates`, in update order,
  below its count. They apply at port 0's run of that update, before its write,
  and change the same state `hold` and `sticks` do, so VSync input into the
  emulated pad keeps matching what the game read.
- The `log` clause writes a line at port 0's run of every update: the update
  number, then each read's value, as `log` prints them, taken before that
  update's pad decode.
- The script fails when the hook never runs over its word, or the start
  doesn't hold, within the `updates` statement's frames; when the hook stops
  running for that many frames during the part; when the counter skips or
  repeats an update; when `nonzero`'s register is zero, so the game copied no
  packet; or when the record, its port or its packet can't be read.

## Capture and completion

Capture uses the same internal render resolution, configured capture
encoders and per-frame SPU2 audio as
[`-input-recording-video`](input_recording_capture.md#frame-exact-video).
Audio is sampled before host mute, volume, buffering, and time stretching.
Input changes outside the update-keyed part, conditions, audio, and capture
boundaries depend on emulated VSyncs, not polling or wall-clock time. Scripts use the recording RTC default
(2020-03-04 00:00:00) unless a manual RTC is configured.

`-surfaceless`, `-mute`, `-pnach`, `-pnach-line`, all memory card modes,
and speed options including `-unlimited` can accompany this option. As with
input recording video, repeated takes require the same build, rendering
settings, BIOS, ISO, PNACHs, and initial card contents. Persistent card writes
can change the next launch's input; discard or volatile modes preserve the
source card. Input recording/replay and savestate boot options cannot be
combined with a capture script.

Completion logs `Capture script complete: N emulated frames.` and exits zero
in `-batch` or `-surfaceless` mode. Otherwise the game keeps running with the
last scripted pad state. Parse errors, wait timeouts, boot errors, capture
errors, load errors, or interruption before completion log an error and exit
nonzero. The complete script is parsed before boot. Capture startup fails if
the first selected frame has no valid video mode.
