# Recorded match timings

Each peer stores its own [diagnostic files](../pcsx2/NetplayFiles.h). The
app supplies the same immutable starting state for recording, playback and
video export. PCSX2 checks it against the replay identity before boot.
Standalone recordings carry their own state when one is needed.

The timing file covers every new input send, including short ticks and
unconfirmed play at shutdown.
No duration threshold selects records. No pad values, names, addresses, room
codes or pairing identifiers are stored. Match the peers by their recordings
and compare frame numbers, because their clock origins are unrelated.

## Match summary

Each peer in an app-launched live match with a recording path writes a
[local summary](../pcsx2/NetplayMetrics.cpp) at the end, including a handled
disconnect or desync. The app can suppress this file with `EnableMetrics=false`
in `[Netplay]`. This leaves the local binary traces unchanged.
A forced exit or failure before play starts can leave no summary.

The app reads the following fields from version 1.

- `host` gives the local role. `delay` and `cap` are the agreed frame counts.
  `duration_ms` runs from the first live input boundary until shutdown starts,
  excluding recorder and graphics drains. `speed_pct` uses completed frames.
- `frames` counts advanced live inputs and `confirmed` the confirmed prefix.
  `checks` counts published sync checks and `matched` those compared and equal.
  `depth_counts` has eight entries for completed corrections of depths 1 to 8.
  `resimulated` counts repeated inputs. Neither includes anchor reconstruction.
- `route` gives the last known direct or relay route, or unknown. Each live
  ping contributes at most one reply to `ping_samples`, `ping_median_ms` and
  `ping_peak_ms`. `jitter_ms` is the mean absolute difference between successive
  round trips in reply order. An unavailable measurement is JSON null.
- A received leave distinguishes a peer departure from a local exit.
  A timeout alone cannot establish why the peer went silent.
- A failed check records both hashes and this peer's cycles and block hashes.
  Compare peers at the same check boundary. The first detected difference
  can occur after the simulation first diverged.
- `renderer` and `resolution_scale` describe the final active graphics
  configuration. Optional `cpu` and `gpu` labels identify the processor and
  active graphics device models. Unrecognized labels are omitted.

## Match folder network trace

Use the [trace layout](../pcsx2/NetplayTrace.cpp) and
[event kinds](../pcsx2/NetplayTrace.h). Sort by tick within one peer's trace.
The clock matches that peer's timing file. Before play the frame is unset
(all bits set). A forced exit can leave a partial row and unfinished drop count.

[Packet events](../pcsx2/Netplay.cpp) distinguish transport arrival from
processing on the emulation thread. Input ranges overlap on retransmission.
Acknowledgements identify the first missing frame. A gap between arrivals
alone cannot distinguish loss, a delayed sender or local scheduling.

Controller activity records timing only, without button or axis information.
Compare notification queue time with backend reload time. An empty
[SDL poll](../pcsx2/Input/SDLInputSource.cpp) can still spend time processing
system events. Reload includes its event pump, and dispatch includes device
opens and closes. Adding these nested costs would count some work twice.

Group [correction costs](../pcsx2/RollbackCore.cpp) by tick, local frame,
first corrected frame and depth. The detail rows explain parts of the two
inclusive durations in microseconds. Reconstruction belongs to restoration.
Time servicing other work between repeated frames belongs to the rerun.
Skip incomplete groups when comparing phases across depths.

Memory samples use KiB in the trace and bytes in the summary. Process memory is sampled
resident size. Graphics memory tracks texture allocations observed at VSync,
excluding driver overhead. Peaks can miss allocations between samples.

## Reading version 1

All quantities are unsigned little-endian integers. In the formats below
`I` is 32 bits and `Q` is 64 bits. All times are local monotonic CPU ticks.
Divide differences or durations by `frequency` for seconds. A missing
timestamp is zero.

The first 96 bytes are uncompressed (`<8s6I8Q`).

- Eight ASCII bytes `NA228TIM`.
- Six I fields in order — version (1), header bytes (96), CPU row bytes (208),
  graphics row bytes (112), input delay, and prediction cap with bit 31 set
  on the host. Clear that bit before reading the cap.
- Eight Q fields — frequency, start, end, CPU rows written, graphics rows
  written, CPU rows lost, graphics rows lost, errors.

The rest is a concatenation of independent Zstandard frames. Decompress all
of them. Each contains whole rows. Read the leading I of each row for its
type. Order is preserved within each producer only. Reject unknown versions,
sizes or row types. Check row counts, gaps, losses, errors and a nonzero end
before treating a recording as complete. A stopped process can leave a zero
end, unreported counts and an incomplete last compressed frame. Earlier
complete frames can still be analyzed. The closing log reports write errors
if even the final header could not be saved.

The producers never wait for disk space in their queues. A background thread
compresses and flushes batches. A full ring drops new rows from that producer.
The final short intervals described below are expected even in a clean file.

## Emulation thread (type 1, `<8I22Q`)

The eight I fields are type, frame, flags, remote_until, confirmed,
corrections, max_depth, repeated. Frame is the zero-based send ordinal.
The input targets frame + delay. The two exclusive input prefixes at the
send are the first missing remote frame and first unconfirmed frame.
Successful corrections, maximum depth and total repeated inputs belong to
the interval where each correction finished. Reconstructing an extra anchor
frame costs time but does not increase the correction depth.

Flags are bit values 1 for the last partial interval, 2 for idle scheduling,
4 for already correcting at begin, 8 for still correcting at end.

The first nine Q fields are begin, end, sample, deadline, wait_begin, wait_end,
exec_begin, exec_end, rollback_inclusive.

- Begin is just before sending this tick's newly sampled input. End is the
  next such send, or shutdown for the partial row. Resends do not split a row.
  Sample and limiter deadline describe the send at begin. Sampling follows
  controller polling, which normally falls in the preceding interval.
- The wait span is the entire prediction-cap stop, including message handling,
  resends and input events inside it. Subtract that span from end minus begin
  to compare against gaps excluding cap waits. An open wait ends at shutdown.
- The normal execution span starts after the pads and snapshot are ready,
  ending at the normal VSync before throttling and queueing the picture.
- Rollback inclusive is a duration. When a deadline causes a send mid-rerun,
  each interval receives only the part inside it. Sum across consecutive
  continuation flags to include all pieces. Multiple corrections can share
  an interval. These inclusive values overlap the categories below.

The last thirteen Q fields partition end minus begin. Each tick of wall time
is charged to the innermost active category, in this storage order.

1. Other — remaining control flow, checks and unattributed time.
2. Execute — normal emulation.
3. Limiter — throttle or spare time in the idle scheduler.
4. Host — outer Qt event processing and CPU message pumps.
5. Poll — host-event drain and polling input sources.
6. Rollback — correction, restore, reconstruction and rerun work.
7. GS wait — waits for GS drain, ring space or the VSync queue.
8. GS queue — VSync packet construction and submission.
9. Audio — output chunk writes, excluding per-sample emulation.
10. Record — copying confirmed inputs and checks into the replay queue.
    The final partial interval also covers draining and closing the recorder.
    Background disk writes are outside the emulation thread's time budget.
11. Remote — timed inbox sleeps while blocked at the cap.
12. Network — processing received packets and sending inputs including resends.
13. Capture — CPU rollback snapshot work, including queueing its graphics marker.

## Graphics thread (type 2, `<8I10Q`)

The eight I fields are type, ordinal (from one), tick, frame, flags, presents,
shaders, pipelines. Tick identifies the CPU send interval at enqueue. Frame is
the actual emulated input, including a repeated or reconstructed one.
Flags are bit values 1 for registers written, 2 for silent work, 4 for
deferred presentation, 8 for refreshing the staged picture, 16 for the first
interval, 32 for the partial tail, 64 for a skipped or failed presentation
attempt. Presents counts completed presentation calls. The tail has no VSync
and uses 0xffffffff for tick and frame.

The ten Q fields are queued, start, vsync, end, present_begin, present_end,
idle, present, shader, pipeline. Queued marks CPU publication of the VSync
packet. Vsync is graphics-thread entry. Start is the previous graphics end,
or the first VSync entry at startup. End follows graphics processing for this
VSync. A trailing row includes any deferred presentation before final drain.
The first present start and last present end can cover different attempts.
A staged picture may have been produced during an earlier interval.

The last four durations are exclusive. Idle includes waiting for commands,
a staged deadline or MTVU. Present includes skipped attempts. Shader and
pipeline measure instrumented compilation and creation calls on the GS thread,
including Vulkan, D3D and Metal paths. OpenGL program compilation and linking
share the shader category. Subtract these four durations from end minus start
to get remaining GS work. This is thread wall time, including preemption.
It does not measure asynchronous GPU execution, display scanout or audible
output. Compare graphics intervals to CPU waits using timestamp overlap.
Never add their durations to the CPU totals.
