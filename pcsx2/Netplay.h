// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"
#include "pcsx2/NA228Detection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

struct Pcsx2Config;
class SettingsInterface;

// Two PCs connect through ICE and agree on the emulator, game, BIOS and starting state.
// A live match sends each input a fixed number of frames ahead. It predicts missing
// remote input up to a limit and corrects earlier frames before showing the next.
// Only confirmed inputs and their memory checks reach the recording or the peer's
// sync comparison. A replay uses the same host and guest pad order as the match.
namespace Netplay
{
	// The matchmaking server.
	inline constexpr const char* MATCHMAKING_URL = "https://matchmaking.na228.com";
	// Peer-to-peer wire protocol version.
	inline constexpr u8 PROTOCOL_VERSION = 9;

	/// Whether an intentional local end code should notify the peer with Leave packets.
	constexpr bool ShouldSendLeaveOnEnd(std::string_view code)
	{
		return code == "stopped";
	}

	/// Whether EndSession should transmit a Leave burst (independent of s_ended, which is already set).
	constexpr bool ShouldSendLeaveBurst(std::string_view code, bool is_live_match_session, bool connected)
	{
		return ShouldSendLeaveOnEnd(code) && is_live_match_session && connected;
	}

	/// Whether this is a room code the matchmaking server can give: six of its letters and digits, in capitals.
	bool IsRoomCode(std::string_view code);

	// Both players agree on these frame counts before boot. The cap bounds
	// unconfirmed inputs even when all predictions turn out to be correct.
	struct LiveTiming
	{
		static constexpr u32 MAX_DELAY = 8;
		// Before agreement, delay is the room minimum. Afterward it is the fixed
		// input delay for the entire match. Development overrides bypass adaptation.
		u32 delay = 0;
		u32 cap = 5;
		bool fixed = false;
		static constexpr LiveTiming Development() { return {.delay = 2, .fixed = true}; }
		u64 SelectStart(u32 ping_ms);
		static std::optional<LiveTiming> ParseRoomTiming(std::string_view value);
	};

	struct PreMatchPingEstimator
	{
		static constexpr u32 WARMUP_PROBES = 3;
		static constexpr u32 SAMPLE_COUNT = 20;

		struct Summary
		{
			double median_ms = 0.0;
			double p90_ms = 0.0;
			u32 ping_ms = 0;
		};

		u32 sent_count = 0;
		std::unordered_set<u64> pending_probes;
		std::vector<double> samples;

		void Reset();
		void RecordSent(u64 probe_id);
		bool RecordPong(u64 probe_id, double round_trip_ms);
		bool Complete() const { return samples.size() >= SAMPLE_COUNT; }
		Summary Summarize() const;
	};

	struct LocalSlowdownTracker
	{
		static constexpr float SPEED_THRESHOLD_PERCENT = 95.0f;
		static constexpr float MAX_REMOTE_WAIT_MS = 2.0f;
		static constexpr u32 REQUIRED_SECONDS = 3;

		u32 consecutive_slow_seconds = 0;
		bool active = false;

		void Reset()
		{
			consecutive_slow_seconds = 0;
			active = false;
		}

		bool Update(float speed_percent, float avg_wait_ms)
		{
			if (speed_percent < SPEED_THRESHOLD_PERCENT && avg_wait_ms < MAX_REMOTE_WAIT_MS)
			{
				if (consecutive_slow_seconds < REQUIRED_SECONDS)
					++consecutive_slow_seconds;
				active = (consecutive_slow_seconds >= REQUIRED_SECONDS);
			}
			else
			{
				consecutive_slow_seconds = 0;
				active = false;
			}
			return active;
		}
	};

	struct AutoScaleTracker
	{
		static constexpr u32 STARTUP_GRACE_FRAMES = 180;
		static constexpr float SPEED_THRESHOLD_PERCENT = LocalSlowdownTracker::SPEED_THRESHOLD_PERCENT;
		static constexpr float MAX_REMOTE_WAIT_MS = LocalSlowdownTracker::MAX_REMOTE_WAIT_MS;
		static constexpr double MIN_GRAPHICS_WAIT_MS_PER_SECOND = 30.0;
		static constexpr u32 REQUIRED_SECONDS = LocalSlowdownTracker::REQUIRED_SECONDS;
		static constexpr double COOLDOWN_MS = 5000.0;

		u32 consecutive_slow_seconds = 0;
		double cooldown_until_ms = 0.0;
		bool pending = false;

		static float NextScale(float current_scale)
		{
			if (!std::isfinite(current_scale) || current_scale <= 1.0f)
				return current_scale;
			return std::max(1.0f, std::ceil(current_scale) - 1.0f);
		}

		void Reset()
		{
			consecutive_slow_seconds = 0;
			cooldown_until_ms = 0.0;
			pending = false;
		}

		std::optional<float> Update(bool is_hardware_renderer, float current_scale, u32 frame, double elapsed_ms,
			float speed_percent, float avg_wait_ms, double graphics_ms_per_second)
		{
			if (!is_hardware_renderer || !std::isfinite(current_scale) || current_scale <= 1.0f || pending ||
				frame < STARTUP_GRACE_FRAMES || elapsed_ms < cooldown_until_ms)
			{
				consecutive_slow_seconds = 0;
				return std::nullopt;
			}

			if (speed_percent < SPEED_THRESHOLD_PERCENT && avg_wait_ms < MAX_REMOTE_WAIT_MS &&
				graphics_ms_per_second >= MIN_GRAPHICS_WAIT_MS_PER_SECOND)
			{
				if (++consecutive_slow_seconds >= REQUIRED_SECONDS)
				{
					consecutive_slow_seconds = 0;
					cooldown_until_ms = elapsed_ms + COOLDOWN_MS;
					pending = true;
					return NextScale(current_scale);
				}
				return std::nullopt;
			}

			consecutive_slow_seconds = 0;
			return std::nullopt;
		}
	};

	struct ReadyBarrier
	{
		bool local_ready = false;
		bool peer_ready = false;
		bool peer_acked_local = false;

		void Reset()
		{
			local_ready = false;
			peer_ready = false;
			peer_acked_local = false;
		}

		void MarkLocalReady()
		{
			local_ready = true;
		}

		// Returns true when this peer should immediately send Ready(ack=1) back.
		bool OnPeerReady(bool peer_saw_us)
		{
			peer_ready = true;
			if (peer_saw_us)
				peer_acked_local = true;
			return local_ready && !peer_saw_us;
		}

		void OnPeerInput()
		{
			peer_ready = true;
			peer_acked_local = true;
		}

		bool Cleared() const
		{
			return local_ready && peer_ready;
		}
	};

	std::string FormatMatchStartOSDMessage(bool chat_enabled, std::string_view chat_shortcut);
	std::string FormatAutoScaleOSDMessage(float new_scale);

	struct ReplayVideo
	{
		std::string path;
		int width = 0;
		int height = 0;
		int fps = 0;
		int kbps = 0;
		std::string encoder;
		std::string codec = "h264";

		static constexpr std::array<std::string_view, 3> CODECS = {"h264", "hevc", "av1"};
		static constexpr bool IsCodec(std::string_view name)
		{
			for (const auto candidate : CODECS)
			{
				if (candidate == name)
					return true;
			}
			return false;
		}

		bool Valid() const
		{
			return ((width == 1280 && height == 720) || (width == 1920 && height == 1080) ||
					(width == 2560 && height == 1440) || (width == 3840 && height == 2160)) &&
				   (fps == 30 || fps == 60) && kbps > 0 && kbps <= std::numeric_limits<s32>::max() / 1000 &&
				   (encoder == "auto" || encoder == "gpu" || encoder == "cpu") && IsCodec(codec);
		}

		bool TryHardware() const { return encoder == "auto" || encoder == "gpu"; }
		bool AllowSoftware() const { return encoder == "auto" || encoder == "cpu"; }
		bool TakePicture(u32 input) const { return fps == 60 || input % 2 == 0; }
		s64 Pictures(u32 inputs) const { return fps == 30 ? (static_cast<s64>(inputs) + 1) / 2 : inputs; }
	};

	struct SessionConfig
	{
		bool host = false;
		// The room: the one the guest joins, or the one the host takes when the NA2.28 app opened it before
		// starting PCSX2. A host without one opens a room on the server.
		std::string room_code;
		// The disc image this PC boots for the match.
		std::string game_path;
		LiveTiming timing;
		// For tests: every packet from the other PC is held this long, plus up to `jitter_ms` more at random, as a
		// slower or less steady connection would deliver it.
		double lag_ms = 0.0;
		double jitter_ms = 0.0;
		// For tests: this PC's answers to its relay-login request and to its connection details come no sooner than
		// this long after it first asked for each, as when request after request stalls on the way back; each
		// attempt's time limit still cuts an answer held past it.
		double stall_ms = 0.0;
		// For tests: the two PCs connect through the relay, as when their routers block a direct connection: this
		// PC's direct attempt offers and takes no route, and its relayed one offers and takes only relays. Both PCs
		// need it.
		bool relay_only = false;
		// For tests: pad 1 holds this state, a pad's 18 bytes as PINE's 0x81 takes them, when the match's console
		// starts, as a controller the player touched while the match connected leaves it.
		std::vector<u8> held_pad;
		// Where this PC records the match, when given: both players' inputs, frame by frame, as a PCSX2 input
		// recording. MatchFiles locates the sync checks and diagnostics.
		std::string record_path;
		// A recorded match to play back instead of connecting, when given: on the same build, game and BIOS, its
		// inputs go into the pads frame by frame as they went in the match, and each sync check must come out as
		// it did, or the replay ends there. The app supplies the original state from its shared pool.
		std::string replay_path;
		std::optional<ReplayVideo> video;
		// The savestate the match starts from, when given, in place of booting from power-on: both PCs load the same
		// file, which they compare before connecting, right after the VM starts and before the match's first frame.
		std::string state_path;
		// For making such a state instead of playing, when given: the console a match boots, alone, plays player 1's
		// input from `make_state_script` and saves itself to `make_state_path` at the frame the script says, then quits.
		// Each line of the script is `<frame> <18 bytes in hex>`, player 1 holding that pad state from that game frame
		// on (as PINE's 0x81 takes it), `<frame> -` to release the pad, or `save <frame>`.
		std::string make_state_script;
		std::string make_state_path;
		// The two players' names, player 1's first, given to the host: the game draws them in place of the HUD's
		// character names. The host sends their bytes to the guest with the match's start, both PCs write them into
		// 228.BIN's header, and the recording keeps them for its replay.
		std::array<std::string, 2> player_names;
		// This PC's in-game control scheme (-na228-controls): P1 for the host, P2 for the guest. Exchanged in
		// Start / StartAck so both PCs write the exact same 24-byte control pair into 228.BIN's header.
		std::optional<NA228Detection::ControlScheme> local_controls;
		// For the rollback proof, with a replay: at every frame boundary this file gets a line, the frame that starts
		// there and a hash of each part of the console's state (StateDigest).
		std::string digest_path;
		// With digest_path, at this frame `<digest_path>.<frame>.blocks` also gets a hash of each 64 KB block of EE and
		// IOP RAM.
		std::optional<u32> digest_detail_frame;
		// In the restore proof, save and restore the whole console before each pair of replay inputs.
		bool test_restore = false;
		// In a rollback replay, depth sweeps up to this limit and the seed varies both pads.
		u32 rollback_cap = 0;
		u64 rollback_seed = 0;
		// For the rollback proof, with a replay: at the frame boundaries this seed picks, one in test_caches_odds,
		// recompiler caches are cleared, as a state load clears them. test_caches_parts names which, a letter each:
		// e the EE's with its page tracking, b the EE's blocks alone, as a restore of some pages would leave the
		// tracking, i the IOP's, v the VUs' and the VIF unpacker's. A capital E, I or V instead has that recompiler
		// empty its cache as it does when its code buffer is full, in the middle of a frame: the EE and the IOP at one
		// compile in test_caches_odds, microVU at one program's end in test_caches_odds.
		std::optional<u64> test_caches_seed;
		u32 test_caches_odds = 60;
		std::string test_caches_parts = "eiv";
		// Schedule rollback corrections in frame idle time by default for live netplay (opt out via PCSX2_NETPLAY_IDLE_SCHEDULE=0).
		bool idle_schedule = true;
		// Enable deterministic MTVU inside netplay sessions (opt out via PCSX2_NETPLAY_MTVU=0; make_state always keeps vuThread=false).
		bool mtvu = true;
	};

	/// Opens or joins a room and connects to the other PC, before anything runs. Once both PCs are ready, the room
	/// state says so, and the caller boots `game_path` with the session in place.
	void Configure(SessionConfig config);

	/// Where a session stands, which PINE reports to the NA2.28 app.
	enum class Stage : u8
	{
		// The two PCs pass each other their connection details through the room.
		Matching,
		Connecting,
		// The host measures the ping before both PCs start.
		Measuring,
		// Both PCs are ready, and the game boots.
		Starting,
		// The match runs, from its first VSync.
		Playing,
		Ended,
	};

	struct RoomState
	{
		// The host's room code, once the server has given one.
		std::string code;
		// What the session is doing, for the room window.
		std::string status;
		Stage stage = Stage::Matching;
		// The host's measured round trip and the live room's timing, once known.
		u32 ping_ms = 0;
		u32 input_delay = 0;
		u32 rollback_cap = 0; // Zero until this peer reports the live timing.
		// Once the two PCs reach each other: whether they talk through the relay rather than directly.
		bool connected = false;
		bool relayed = false;
		// Both PCs are ready: the game boots now.
		bool ready = false;
		// Why the session ended, once it has: a word for the NA2.28 app, such as "different_bios", which it words
		// in its own languages, and what PCSX2 shows and logs.
		std::string end_code;
		std::string end_reason;
	};

	/// The session's room, for the UI; safe from any thread.
	RoomState GetRoomState();

	/// The session's status, for PINE: key=value lines giving the stage, ping, input delay, rollback limit, route, once
	/// the session has ended why, and during a match the frame it plays, the last second's speed, the time it waited
	/// for the other PC, how often frames waited noticeably or ran late on this one, and the longest of each. A status
	/// that says why counts as reporting it. In a game outside netplay, it gives the frame agents' input counts by.
	/// Safe from any thread.
	std::string ReportStatus();

	/// An agent's input, through PINE: from game frame `frame` on, counted from power-on as the match counts them, this
	/// PC's player plays `state`, in the input recording's 18-byte DualShock 2 layout, instead of its pad, until a later
	/// entry; an entry without a state hands the player back to the pad. Because the match takes each frame's input at
	/// that frame, whatever the input delay, a script lands on the same frames every run. In a game outside netplay, it
	/// drives pad 1 alike, by frames counted from the console's start, which the status gives. Safe from any thread.
	bool ScheduleAgentInput(u32 frame, const std::optional<std::array<u8, 18>>& state);

	/// Change the simulated delay of incoming packets during live play. Safe from any thread.
	bool SetSimulatedLag(u16 lag_ms, u16 jitter_ms);

	/// Whether PINE has reported why the session ended; a hidden PCSX2 waits for it before quitting.
	bool IsEndReported();

	struct ConnectionStats
	{
		// The latest round trip to the other PC.
		float ping_ms = 0.0f;
		u32 input_delay = 0;
		// Deepest completed correction in the last full second, in frames. Absent during replay.
		std::optional<u32> rollback_depth;
		// Whether the two PCs talk through Cloudflare's relay rather than directly.
		bool relayed = false;
		// How long a VSync waits for the other player's input, averaged over about a second.
		float wait_ms = 0.0f;
		// Over the whole match: the VSyncs that waited noticeably for the other player's input, the longest wait and
		// all the waiting, and the VSyncs this PC itself ran late and the latest one.
		u32 waits = 0;
		float longest_wait_ms = 0.0f;
		float total_wait_ms = 0.0f;
		u32 late_frames = 0;
		float longest_late_ms = 0.0f;
		// The last full second's speed, as a share of full speed: both PCs run at the slower one's.
		float speed_percent = 100.0f;
		// True once this PC has run below 95% for several consecutive seconds while waiting minimally on the peer.
		bool local_slowdown = false;
	};

	/// The connection while a match plays, for the connection overlay; nothing otherwise. Safe from any thread.
	std::optional<ConnectionStats> GetConnectionStats();

	/// Whether the connection overlay shows during matches; safe from any thread.
	bool IsOverlayShown();
	void SetOverlayShown(bool shown);

	/// Whether the latest session played back a recorded match, whether or not the replay is over: its window and pause
	/// menu keep to what a viewer uses. Safe from any thread.
	bool IsReplaySession();

	// Surfaceless replay export. SPU2 supplies stereo samples before host volume and playback processing.
	bool IsVideoSession();
	const ReplayVideo* GetHardwareVideo();
	void CollectVideoAudioSample(const float* sample);

	/// Whether a configured session has not ended. The PS2 clock is fixed while one is, and savestates are refused.
	bool IsActive();

	/// After the console of a replay, ended or not, is back where the replay started, from its state or power-on: the
	/// replay plays again from its first frame.
	void RestartReplay();

	/// While a session is set up, puts every setting that changes how the game runs back to PCSX2's defaults, so
	/// two PCs with different settings run the same game: CPU, speed hacks and game fixes (the game database's own
	/// still apply), cheats and patches, GS readbacks, the emulated frame rates, the network adapter and USB devices,
	/// fast boot, both pads connected without multitaps, and no memory cards. Runs each time the core settings load.
	/// Patch files never load in a session (Patch.cpp): it runs only the game database's patches.
	void LockSettings(Pcsx2Config& config, const SettingsInterface& si);

	/// Stops the live frame's execution timer before throttling and waiting for input.
	void OnNormalFrameEmulated();

	/// Puts this PC's own player's input back into pad 1, which holds a player's input from the last VSync, so this
	/// VSync's input changes apply to what the player holds. Runs on the CPU thread once per VSync, before input is read.
	void BeforeInputPoll();

	/// Selects both players' inputs for the next boundary, after exchanging them in a live match.
	/// Runs on the CPU thread once per VSync, after local input has been read.
	void OnVSync();

	/// Ends the session, giving the reason in the log and on screen and its code to PINE. Pads go back to local
	/// control.
	void End(std::string_view code, std::string_view reason);

	/// The savestate the session's VM loads right after it starts, in place of running from power-on, or empty.
	const std::string& GetStartState();

	/// Writes the session modes and controls on state load (including replay restart) and at every emulated VSync.
	void WriteMatchSettings(std::span<u8> ram);

	/// Runs once the session's VM has started, and loaded the match's state if it starts from one, before it runs.
	void OnVMStarted();

	/// Runs on the CPU thread each time the VM starts running. Until the match's first frame, it releases both pads.
	void BeforeExecute();

	/// Runs on the CPU thread when a session's console reads GS memory back, which a session gives as zeros: logs it,
	/// at most once a frame.
	void OnGSDownload(u32 bytes);

	/// Runs on the CPU thread at each frame boundary of a session: the CPU loop left as the event test that held a VSync
	/// returned. The snapshot precedes both pad writes. The CPU then goes on exactly where it left.
	/// Returns true if the session has already run or finished the frame.
	bool AtFrameBoundary();

	/// CPU-thread frame executed internally by the rollback core, with no host side effects.
	bool IsSilentFrame();
	void OnSilentVSync();

	/// Whether idle-time correction scheduling is active for the current live match (enabled by default; opt out via PCSX2_NETPLAY_IDLE_SCHEDULE=0).
	bool UseIdleSchedule();

	/// Whether the current silent frame is the final repeated frame of a correction under idle scheduling,
	/// so GS should refresh any still-pending staged frame with the corrected picture.
	bool ShouldRefreshStagedFrame();

	/// Deterministic pre-INTC VSync work (player names and periodic live check) when idle scheduling defers the rest.
	void OnDeferredVSync(bool defer_present);

	/// On macOS, temporarily opts the calling thread into THREAD_TIME_CONSTRAINT_POLICY (0/1/2 ms) around a
	/// live-netplay sleep/wait so background sleeps wake within 1 ms, restoring THREAD_STANDARD_POLICY on exit.
	class ScopedRealtimeSleep
	{
	public:
		explicit ScopedRealtimeSleep(bool active);
		~ScopedRealtimeSleep();
		ScopedRealtimeSleep(const ScopedRealtimeSleep&) = delete;
		ScopedRealtimeSleep& operator=(const ScopedRealtimeSleep&) = delete;

	private:
		bool m_applied = false;
	};

	/// Determinism guards for online-only MTVU: record/log unexpected MTVU interrupts, deferred/unconsumed fakePackets, or PATH1 on EE.
	void OnMTVUInterrupt(u32 flag);
	void OnMTVUFakePackets(u32 count);
	void OnMTVUDeferredFakePacket(u32 count);
	void OnMTVUPath1OnEE();

	/// For the rollback proof's cache test: whether the recompiler asking, 'E', 'I' or 'V', is to empty its cache now
	/// as it does when its code buffer is full. Each asks where it checks its buffer.
	extern bool g_test_cache_full;
	bool TestCacheFullPicked(char recompiler, u32 slot = 0);
	inline bool TestCacheFull(char recompiler, u32 slot = 0)
	{
		return g_test_cache_full && TestCacheFullPicked(recompiler, slot);
	}

	/// Whether the session makes a state rather than playing a match: it may pause and save.
	bool IsMakingState();

	/// Whether this session was configured to make a state, even after it ends.
	bool IsMakingStateSession();

	/// Whether a match is played live: a session that neither plays a recorded match back nor makes a state.
	bool IsLiveMatch();

	/// Whether this session was configured as a live match, even after it ends.
	bool IsLiveMatchSession();

	/// Whether this PC is the host (P1) in the configured netplay session.
	bool IsHost();

	/// Whether the game may pause: outside a session, in a replay, or while a state is made. A live match never
	/// pauses, since the other PC would wait, and end the match after 10 seconds; nor does a game that closes for the
	/// match its waiting room's guest joined.
	bool CanPause();
} // namespace Netplay
