// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Netplay.h"
#include "NetplayChat.h"
#include "NetplayFiles.h"
#include "NetplayMetrics.h"
#include "NetplayTiming.h"
#include "NetplayTrace.h"
#include "BuildVersion.h"
#include "CDVD/CDVD.h"
#include "CDVD/CDVDcommon.h"
#include "CDVD/IsoReader.h"
#include "Config.h"
#include "Counters.h"
#include "Host.h"
#include "GS/GS.h"
#include "GS/GSCapture.h"
#include "Input/InputManager.h"
#include "MemoryTypes.h"
#include "MTGS.h"
#include "MTVU.h"
#include "NA228Detection.h"
#include "R3000A.h"
#include "R5900.h"
#include "RollbackCore.h"
#include "RollbackRAM.h"
#include "StateDigest.h"
#include "Vif_Dynarec.h"
#include "VUmicro.h"
#include "vtlb.h"
#include "PerformanceMetrics.h"
#include "VMManager.h"
#include "WaitingRoom.h"
#include "Recording/InputRecordingFile.h"
#include "Recording/NetplayRecording.h"
#include "Recording/PadData.h"
#include "SIO/Pad/PadTypes.h"

#include "common/Console.h"
#include "common/Error.h"
#include "common/FileSystem.h"
#include "common/HTTPDownloader.h"
#include "common/HostSys.h"
#include "common/ScopedGuard.h"
#include "common/SettingsInterface.h"
#include "common/StringUtil.h"
#include "common/Timer.h"

#include "fmt/format.h"

// PCSX2 builds xxHash into each user, as GS/GSXXH.h does.
#define XXH_STATIC_LINKING_ONLY 1
#define XXH_INLINE_ALL 1
#include <xxhash.h>

#ifndef JUICE_STATIC
#define JUICE_STATIC
#endif
#include <juice/juice.h>

#include <algorithm>
#include <iterator>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <random>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "common/RedtapeWindows.h"
// libjuice draws its random numbers from Windows' cryptography API.
#pragma comment(lib, "bcrypt.lib")
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#endif

#ifdef _M_X86
// How much of a recompiler's code buffer is in use, and its size: the EE's, the IOP's and each microVU's.
extern void recCodeUsage(size_t& used, size_t& size);
extern void iopRecCodeUsage(size_t& used, size_t& size);
extern void mVUCodeUsage(int vu, size_t& used, size_t& size, int& programs, int& blocks);
#endif

namespace Netplay
{
	bool g_test_cache_full = false;


	// One pad's state, in the 18-byte layout input recordings use (InputRecordingFile::writePadData).
	using Input = RollbackCore::Input;
	using Inputs = RollbackCore::Inputs;
	using RunMode = RollbackCore::RunMode;

	static_assert(LiveTiming{}.delay <= LiveTiming::MAX_DELAY);
	static_assert(LiveTiming{}.cap > 0 && LiveTiming{}.cap <= RollbackCore::CAPACITY);

	// Every packet starts with magic, version, delay, input count and type.
	// Start and StartAck carry app mode in the count byte.
	static constexpr u32 MAGIC = 0x4e32414e; // "NA2N"
	static constexpr u8 VERSION = PROTOCOL_VERSION;
	static constexpr size_t COMMON_SIZE = 8;
	// A Start: the common part, the match timing and ping, the players' names, and the host's P1 control slot.
	static constexpr size_t START_SIZE =
		COMMON_SIZE + 8 + NA228Detection::PLAYER_NAMES_SIZE + NA228Detection::CONTROL_SLOT_SIZE;
	// A StartAck: the common part, the echoed match timing and ping, and the guest's P2 control slot.
	static constexpr size_t START_ACK_SIZE = COMMON_SIZE + 8 + NA228Detection::CONTROL_SLOT_SIZE;

	enum class PacketType : u8
	{
		// The first local frame the sender lacks from us (its acknowledgement), the first frame of the inputs that
		// follow, the sender's newest memory checksum (its frame plus one, 0 for none, then the checksum), how many of
		// the sender's VSyncs waited for us in its last full second and the longest of those waits in milliseconds
		// (16 bits each), the frame the sender was playing when it sent the packet, which tells a newer packet from an
		// older one that arrived late, then `count` inputs.
		Input = 0,
		// Times the round trip, before booting and once a second during a match: a Ping carries its sender's timer
		// value, which the Pong echoes with how many microseconds the Ping waited before being answered.
		Ping = 1,
		Pong = 2,
		// The host's delay and rollback limit, with the ping it measured in the upper 32 bits.
		// The guest echoes its own timing in StartAck.
		Start = 3,
		StartAck = 4,
		// A connection-local ID followed by UTF-8 (Chat) or just the ID (ChatAck).
		Chat = 5,
		ChatAck = 6,
		// Sent in a short burst only on intentional local departure (End("stopped", ...)).
		Leave = 7,
		// Post-boot synchronization before frame 0; byte 6 is 1 once the sender has seen the peer's Ready.
		Ready = 8,
	};

	static constexpr size_t INPUT_HEADER_SIZE = 36;
	static constexpr u32 MAX_INPUTS_PER_PACKET = 64;
	static constexpr size_t MAX_PACKET_SIZE = INPUT_HEADER_SIZE + MAX_INPUTS_PER_PACKET * sizeof(Input);

	// Keep both peers' packets, including delayed inputs and the entire predicted tail.
	static constexpr u32 RING_SIZE = 256;
	static_assert(LiveTiming::MAX_DELAY + RollbackCore::CAPACITY < RING_SIZE);
	static constexpr double RESEND_MS = 5.0;
	static constexpr double FIRST_CONTACT_TIMEOUT_MS = 60000.0;
	// A match in play hears from the other PC every frame, so this long without a word means it has gone.
	static constexpr double PEER_TIMEOUT_MS = 10000.0;
	// From the two PCs connecting until the match's first frame, the other PC has longer: it may still be waiting
	// on a stalled request to the matchmaking server, which costs it up to MATCHMAKING_TIMEOUT_S each of
	// MATCHMAKING_ATTEMPTS tries, and loading the match's state takes some PCs seconds longer than others.
	static constexpr double PREMATCH_TIMEOUT_MS = 60000.0;

	// The matchmaking server forgets a room ten minutes after it opens; the host stops waiting a little before.
	static constexpr double ROOM_WAIT_MS = 9.5 * 60.0 * 1000.0;
	static const std::string EMPTY_POST;
	// The server stores a description once and answers 204, No Content.
	static constexpr s32 STORED = 204;
	// A request to the server answers within about a second and a half; on some networks one now and then never
	// does, so one that hasn't answered in this long is tried again.
	static constexpr float MATCHMAKING_TIMEOUT_S = 4.0f;
	static constexpr u32 MATCHMAKING_ATTEMPTS = 5;
	// How long the host's direct attempt has, from when it has the guest's description, before both bring in the
	// relay. Two PCs that can reach each other directly do within about three seconds.
	static constexpr double DIRECT_CONNECT_MS = 10000.0;
	// How often the guest's direct attempt checks the room for the host's relayed description.
	static constexpr double RELAY_CHECK_MS = 1000.0;
	static constexpr const char* STUN_HOST = "stun.cloudflare.com";
	static constexpr u16 STUN_PORT = 3478;

	// Each PC's description starts with a line saying what it plays with, since two PCs stay in sync only with the
	// same emulator build, game and BIOS. Each compares the other's before connecting.
	static constexpr const char* IDENTITY_TAG = "NA228N2";
	// The files of an NA228 ISO that tell its build apart: the manifest of every file the build changed, and the
	// payload.
	static constexpr std::array<const char*, 2> BUILD_FILES = {"228/MANIFEST.TSV", "228/228.BIN"};
	// The game list may hold the disc reader while it scans.
	static constexpr double DISC_LOCK_WAIT_MS = 60000.0;

	// The host discards warmup probes and reports the median of the subsequent initial round trips.
	static constexpr double PING_MS = 50.0;
	static constexpr double START_RESEND_MS = 100.0;
	static constexpr double READY_RESEND_MS = 50.0;
	static constexpr double READY_OSD_REFRESH_MS = 2000.0;
	static constexpr u32 LEAVE_BURST_COUNT = 3;
	static constexpr double LEAVE_BURST_INTERVAL_MS = 5.0;
	static constexpr double LIVE_PING_MS = 1000.0;
	// How often a replay reports the speed it runs at, about a second.
	static constexpr u32 REPLAY_SPEED_FRAMES = 60;
	// How much each VSync's wait for the other player moves the overlay's average, about a second's worth.
	static constexpr float WAIT_AVERAGE_WEIGHT = 1.0f / 60.0f;
	static constexpr double VSYNC_MS = 1000.0 / 59.94;
	// A VSync waited for the other player when its input took longer than this to arrive, enough to show as a
	// stutter; this PC ran a VSync late when it took this long besides waiting.
	static constexpr float NOTICEABLE_WAIT_MS = 3.0f;
	static constexpr float LATE_VSYNC_MS = static_cast<float>(VSYNC_MS * 1.5);
	// A PC ahead by more than this over a second settles later, bounded per window to avoid pacing jumps.
	static constexpr double SETTLE_LEAD_FRAMES = 0.15;
	static constexpr double MAX_SETTLE_FRAMES = 1.5;
	// Once a second, the waits, late VSyncs and speed are summed, and logged when the second had noticeable waits or
	// late VSyncs, waited this long in all, or ran below this share of full speed: a PC that runs a little slow all
	// the time makes the other wait a little every VSync, never noticeably once.
	static constexpr double STATS_WINDOW_MS = 1000.0;
	static constexpr float LOGGED_WAIT_MS = 10.0f;
	static constexpr float LOGGED_SPEED_PERCENT = 98.0f;
	static constexpr double CONNECT_TIMEOUT_MS = 30000.0;
	// How long this PC's routes, its own addresses and those the STUN and relay servers give, have to answer.
	static constexpr double GATHER_WAIT_MS = 5000.0;

	// Every 2 seconds at 60 VSyncs a second, both PCs checksum EE and IOP RAM at the start of the same VSync: a hash
	// of each 64 KB block, then a hash of those. Identical games give identical checksums; the first difference ends
	// the match, and each PC logs its block hashes for that check, so the two logs show which blocks differed.
	static constexpr u32 CHECK_INTERVAL = 120;
	static constexpr u32 CHECK_RING_SIZE = 16;
	static constexpr u32 CHECK_BLOCK_SIZE = 0x10000;
	static constexpr u32 EE_BLOCKS = Ps2MemSize::MainRam / CHECK_BLOCK_SIZE;
	static constexpr u32 IOP_BLOCKS = Ps2MemSize::IopRam / CHECK_BLOCK_SIZE;
	static constexpr u32 BLOCKS_PER_LOG_LINE = 32;
	// How many matching checks between log lines, about a minute's worth.
	static constexpr u32 CHECKS_PER_LOG = 30;

	// The rollback proof's digest hashes each 64 KB block of EE and IOP RAM at its detail frame. Its cache test logs
	// each clear unless it clears more often than one frame boundary in this many.
	static constexpr u32 DIGEST_BLOCK_SIZE = 0x10000;
	static constexpr u32 CACHE_CLEAR_LOGGED_ODDS = 10;

	enum class Phase
	{
		// The session thread opens or joins the room, connects and agrees the delay; nothing runs yet.
		Lobby,
		// The game boots and both run every VSync on both players' inputs.
		Playing,
	};

	struct Slot
	{
		// The slot's frame plus one; 0 while empty.
		u32 tag = 0;
		Input input{};
	};

	struct Check
	{
		// The checked frame plus one; 0 while empty.
		u32 tag = 0;
		u64 checksum = 0;
	};

	// EE RAM's blocks, then IOP RAM's.
	using BlockHashes = std::array<u64, EE_BLOCKS + IOP_BLOCKS>;

	static SessionConfig s_config;

	// The players' names the game draws, as 228.BIN's header holds them: the host's from its session, the guest's
	// from the host's Start packet, a replay's from its recording; zero for none.
	static NA228Detection::PlayerNames s_player_names{};
	static NA228Detection::ControlPair s_match_controls{};
	// Both PCs must write the same header even if only one was launched by the app.
	static bool s_app_mode = false;
	static std::atomic<bool> s_configured{false};
	static std::atomic<bool> s_ended{false};
	// The latest session plays back a recorded match, which it stays once the replay is over.
	static std::atomic<bool> s_replay_session{false};
	static Phase s_phase = Phase::Lobby;
	// The BIOS this PC boots, for the identity.
	static std::string s_bios_path;
	// The connection, libjuice's agent. Its callbacks run on libjuice's thread and hand packets over through the inbox.
	static juice_agent_t* s_agent = nullptr;
	static std::atomic<bool> s_connected{false};
	static std::atomic<bool> s_connection_failed{false};
	static std::mutex s_inbox_mutex;
	static std::condition_variable s_inbox_changed;
	// A packet, and when it arrived, so a Pong can say how long its Ping waited.
	struct Received
	{
		Common::Timer::Value arrived;
		std::vector<u8> data;
	};
	static std::deque<Received> s_inbox;
	static bool s_gathered = false;
	// For a test's stalled answers: when this side first asked for its relay logins and posted its connection details.
	static Common::Timer::Value s_relay_first_asked = 0;
	static Common::Timer::Value s_details_first_asked = 0;
	// The session thread runs everything before the boot; once the room is ready it ends, and the CPU thread plays.
	static std::thread s_session;
	static std::atomic<bool> s_stop_session{false};
	// What the room window shows, written by whichever thread runs the session.
	static std::mutex s_room_mutex;
	static RoomState s_room;
	static std::string s_session_error_code;
	static std::string s_session_error;
	// PINE has reported why the session ended.
	static std::atomic<bool> s_end_reported{false};
	// This PC's identity line, set before matchmaking starts.
	static std::string s_identity;
	static PreMatchPingEstimator s_prematch_ping;
	static std::optional<u32> s_previous_rtt_us;
	static LocalSlowdownTracker s_local_slowdown;
	struct PendingAutoScale
	{
		float old_scale = 1.0f;
		float new_scale = 1.0f;
		float speed_percent = 0.0f;
		float avg_wait_ms = 0.0f;
		double graphics_ms = 0.0;
	};
	static AutoScaleTracker s_auto_scale;
	static std::optional<PendingAutoScale> s_pending_auto_scale;
	static u64 s_window_graphics_ticks = 0;
	// A zero Start value is valid (zero ping, zero delay and the default cap).
	static std::optional<u64> s_start_value;
	static bool s_start_acknowledged = false;
	static bool s_heard_from_peer = false;
	static bool s_peer_left = false;
	static ReadyBarrier s_ready_barrier;
	// The VSync about to run, counted from power-on, and its copy for PINE.
	static u32 s_frame = 0;
	static std::atomic<u32> s_playing_frame{0};
	// Every remote input before this frame has arrived.
	static u32 s_remote_until = 0;
	// The other PC has every local input before this frame.
	static u32 s_peer_until = 0;
	static std::array<Slot, RING_SIZE> s_local;
	static std::array<Slot, RING_SIZE> s_remote;
	static std::array<Check, CHECK_RING_SIZE> s_local_checks;
	static std::array<Check, CHECK_RING_SIZE> s_remote_checks;
	// The block hashes behind each local check, and the EE and IOP cycles it was taken at.
	static std::array<BlockHashes, CHECK_RING_SIZE> s_local_blocks;
	static std::array<std::array<u64, 2>, CHECK_RING_SIZE> s_check_cycles;
	// What this PC's own player holds, as pad 1 had it before netplay wrote either player's input into the pads.
	// PCSX2's input sources only report changes, so each VSync starts pad 1 from this before they apply.
	static Input s_own_input = {};
	// The newest local check, sent with every input packet; its tag is 0 before the first.
	static Check s_newest_check;
	// Every check before this frame has been compared.
	static u32 s_compared_until = 0;
	static u32 s_matching_checks = 0;
	// The connection overlay's figures, written by the CPU thread and drawn by the GS thread.
	static std::mutex s_stats_mutex;
	static ConnectionStats s_stats;
	static bool s_stats_live = false;
	static std::atomic<bool> s_overlay_shown{true};
	static Common::Timer::Value s_last_live_ping = 0;
	// The route the log last gave, so it logs again only when the route changes.
	static std::string s_logged_route;
	// Every local input below this frame has been sampled once and is immutable.
	static u32 s_local_until = 0;
	// This second's first VSync, how long each of its VSyncs waited for the other PC and the late ones; at its end, the
	// VSyncs that waited noticeably beyond what every VSync waited, which the input packets report for the last full
	// second.
	static Common::Timer::Value s_window_start = 0;
	static u32 s_window_first_frame = 0;
	static std::vector<float> s_window_waits_ms;
	static u32 s_window_waits = 0;
	static float s_window_longest_wait_ms = 0.0f;
	static u32 s_window_late = 0;
	static float s_window_longest_late_ms = 0.0f;
	static u16 s_reported_waits = 0;
	static u16 s_reported_longest_wait = 0;
	// The frame the other PC played when it sent its newest input packet, when that packet arrived, and its last full
	// second as that packet reports it.
	static u32 s_peer_frame = 0;
	static Common::Timer::Value s_peer_frame_arrived = 0;
	static u32 s_peer_waits = 0;
	static u32 s_peer_longest_wait = 0;
	// The latest round trip during a match, for the CPU thread.
	static double s_live_ping_ms = 0.0;
	// How many frames this PC ran ahead of the other this second, summed over its VSyncs.
	static double s_window_lead_frames = 0.0;
	// When the last VSync started and how long it waited, which tell a late VSync.
	static Common::Timer::Value s_last_vsync = 0;
	static float s_last_wait_ms = 0.0f;
	// The match this PC records, with its sync checks beside it.
	static std::unique_ptr<NetplayRecording> s_recording;
	// The recorded match being played back, its frame count and its sync checks by frame.
	static std::unique_ptr<InputRecordingFile> s_replay;
	static u32 s_replay_frames = 0;
	static bool s_video_started = false;
	static std::vector<float> s_video_audio;
	// Making a state: whether the session does, and the frame its script saves at.
	static bool s_making_state = false;
	static u32 s_make_state_frame = 0;
	static std::map<u32, u64> s_replay_checks;
	// The rollback proof's digest of each frame, while a replay writes one.
	static std::FILE* s_digest_file = nullptr;
	static std::FILE* s_end_digest_file = nullptr;
	static bool s_terminal_pending = false;
	static std::unique_ptr<StateDigest> s_state_digest;
	static std::unique_ptr<RollbackSnapshots> s_snapshots;
	static u32 s_replay_checks_matched = 0;
	static void CheckReplayVSync(u32 frame, u64 checksum);
	static bool ExecuteSilentFrame(u32 frame, const Inputs& inputs, RunMode mode, std::optional<u64>& check);

	struct RollbackReplay
	{
		RollbackCore core{ExecuteSilentFrame, CheckReplayVSync};
		u32 trials = 0;
		u32 full = 0;
		u32 changed = 0;
		u64 wrong = 0;
		u64 corrected = 0;
		bool rejected = false;
	};
	static std::unique_ptr<RollbackReplay> s_rollback;

	// At most one periodic check can be speculative at a time. Never use a
	// confirmed block-history slot as scratch during a normal or repeated frame.
	static_assert(RollbackCore::CAPACITY < CHECK_INTERVAL);
	struct LiveCheck
	{
		Check sample;
		BlockHashes blocks;
		std::array<u64, 2> cycles;
		u64 first = 0;
		u32 repeats = 0;
		bool predicted = false;
	};

	static void QueueLiveCheck(u32 boundary, u64 checksum);

	struct LiveMatch
	{
		explicit LiveMatch(u32 cap) : core(ExecuteSilentFrame, QueueLiveCheck, cap) {}

		RollbackCore core;
		LiveCheck candidate{};
		Check ready;
		u32 confirmed = 0;
		std::array<Slot, RollbackCore::CAPACITY> guesses{};
		u32 predicted = 0;
		u32 resolved = 0;
		u32 wrong = 0;
		u32 corrected = 0;
		u32 propagated = 0;
		std::optional<u32> first_correction;
		u32 max_unconfirmed = 0;
		u32 max_depth = 0;
		u32 window_max_depth = 0;
		u32 checks = 0;
		u32 pending_checks = 0;
		u32 repeated_checks = 0;
		u32 changed_checks = 0;
		u32 cap_waits = 0;
		Common::Timer::Value waiting_since = 0;
		double cap_wait_ms = 0;
		double max_cap_wait_ms = 0;
		u32 settles = 0;
		double settled_ms = 0;
		double lead_frames = 0;
		std::optional<float> auto_scale_ceiling;
		Common::Timer::Value started = 0;
		Common::Timer::Value exec_start = 0;
		Common::Timer::Value exec_ticks = 0;
		std::optional<MatchMetrics> metrics;
	};
	static std::unique_ptr<LiveMatch> s_live;

	struct SilentFrame
	{
		u32 frame;
		RunMode mode;
		std::optional<u64>& check;
		u32 vsyncs = 0;
	};
	static thread_local SilentFrame* s_internal = nullptr;
	// Whether a replay that writes a digest has logged a sync check that came out differently.
	static bool s_replay_check_differed = false;
	// How often each recompiler has asked TestCacheFull this session: the cache test's seed picks by it.
	// Slot 0 = EE, 1 = IOP, 2 = VU0, 3 = VU1 (atomic so EE VU0 and MTVU VU1 never race).
	static std::array<std::atomic<u64>, 4> s_test_cache_full_asked = {};
	static std::atomic<u64> s_mtvu_interrupts{0};
	static std::atomic<u32> s_mtvu_interrupt_logged{0};
	static std::atomic<u64> s_mtvu_fake_packets{0};
	static std::atomic<bool> s_mtvu_fake_packets_logged{false};
	static std::atomic<u64> s_mtvu_deferred_fake_packets{0};
	static std::atomic<bool> s_mtvu_deferred_fake_packets_logged{false};
	static std::atomic<u64> s_mtvu_path1_on_ee{0};
	static std::atomic<bool> s_mtvu_path1_on_ee_logged{false};

	static void ResetMTVUGuards()
	{
		s_mtvu_interrupts.store(0, std::memory_order_relaxed);
		s_mtvu_interrupt_logged.store(0, std::memory_order_relaxed);
		s_mtvu_fake_packets.store(0, std::memory_order_relaxed);
		s_mtvu_fake_packets_logged.store(false, std::memory_order_relaxed);
		s_mtvu_deferred_fake_packets.store(0, std::memory_order_relaxed);
		s_mtvu_deferred_fake_packets_logged.store(false, std::memory_order_relaxed);
		s_mtvu_path1_on_ee.store(0, std::memory_order_relaxed);
		s_mtvu_path1_on_ee_logged.store(false, std::memory_order_relaxed);
	}

	static void ReportMTVUGuards()
	{
		Console.WriteLnFmt("Netplay MTVU: mtvu_interrupts={} mtvu_fake_packets={} mtvu_deferred_fake_packets={} mtvu_path1_on_ee={}",
			s_mtvu_interrupts.load(std::memory_order_acquire),
			s_mtvu_fake_packets.load(std::memory_order_acquire),
			s_mtvu_deferred_fake_packets.load(std::memory_order_acquire),
			s_mtvu_path1_on_ee.load(std::memory_order_acquire));
	}
	// The VSync count of the latest GS download logged, so a frame logs one at most.
	static std::optional<u32> s_gs_download_logged;
	// An agent's input from PINE, by the frame each entry starts at; an entry without input hands back to the pad.
	static std::mutex s_agent_mutex;
	static std::map<u32, std::optional<Input>> s_agent_inputs;
	// In a game outside netplay: the VSyncs since its console started, by which an agent's input is scheduled there.
	static std::atomic<u32> s_offline_frame{0};
	// The random part of a simulated lag.
	static std::mt19937 s_jitter_random{std::random_device{}()};

	// Every button released (a set flag bit means released), both sticks centred, no pressure.
	static constexpr Input NEUTRAL_INPUT = {0xff, 0xff, PadData::ANALOG_VECTOR_NEUTRAL, PadData::ANALOG_VECTOR_NEUTRAL,
		PadData::ANALOG_VECTOR_NEUTRAL, PadData::ANALOG_VECTOR_NEUTRAL};
	static std::array<Input, 2> s_applied_inputs;
	static std::array<Input, 2> s_pending_inputs;

	static Input ToInput(const PadData& pad)
	{
		return {pad.m_compactPressFlagsGroupOne, pad.m_compactPressFlagsGroupTwo,
			std::get<0>(pad.m_rightAnalog), std::get<1>(pad.m_rightAnalog),
			std::get<0>(pad.m_leftAnalog), std::get<1>(pad.m_leftAnalog),
			std::get<1>(pad.m_right), std::get<1>(pad.m_left), std::get<1>(pad.m_up), std::get<1>(pad.m_down),
			std::get<1>(pad.m_triangle), std::get<1>(pad.m_circle), std::get<1>(pad.m_cross), std::get<1>(pad.m_square),
			std::get<1>(pad.m_l1), std::get<1>(pad.m_r1), std::get<1>(pad.m_l2), std::get<1>(pad.m_r2)};
	}

	static void Write32(u8* out, u32 value)
	{
		out[0] = static_cast<u8>(value);
		out[1] = static_cast<u8>(value >> 8);
		out[2] = static_cast<u8>(value >> 16);
		out[3] = static_cast<u8>(value >> 24);
	}

	static u32 Read32(const u8* in)
	{
		return u32(in[0]) | (u32(in[1]) << 8) | (u32(in[2]) << 16) | (u32(in[3]) << 24);
	}

	static void Write64(u8* out, u64 value)
	{
		Write32(out, static_cast<u32>(value));
		Write32(out + 4, static_cast<u32>(value >> 32));
	}

	static u64 Read64(const u8* in)
	{
		return u64(Read32(in)) | (u64(Read32(in + 4)) << 32);
	}

	static u64 MemoryChecksum(BlockHashes& blocks)
	{
		for (u32 block = 0; block < EE_BLOCKS; block++)
			blocks[block] = XXH3_64bits(eeMem->Main + block * CHECK_BLOCK_SIZE, CHECK_BLOCK_SIZE);
		for (u32 block = 0; block < IOP_BLOCKS; block++)
			blocks[EE_BLOCKS + block] = XXH3_64bits(iopMem->Main + block * CHECK_BLOCK_SIZE, CHECK_BLOCK_SIZE);
		return XXH3_64bits(blocks.data(), sizeof(blocks));
	}

	// Logs this PC's block hashes from one moment, a line per 2 MB, each line headed by the RAM and address it starts at.
	static void LogBlocks(std::string_view moment, const BlockHashes& blocks)
	{
		Console.WriteLnFmt("Netplay: this PC's hash of each 64 KB block of RAM {}:", moment);
		for (u32 first = 0; first < blocks.size(); first += BLOCKS_PER_LOG_LINE)
		{
			const bool ee = first < EE_BLOCKS;
			std::string line = fmt::format("Netplay:   {} {:08x}:", ee ? "EE " : "IOP", (ee ? first : first - EE_BLOCKS) * CHECK_BLOCK_SIZE);
			for (u32 block = first; block < first + BLOCKS_PER_LOG_LINE; block++)
				line += fmt::format(" {:016x}", blocks[block]);
			Console.WriteLn(line);
		}
	}

	static void SetBothPads(const Input& pad1, const Input& pad2)
	{
		PadData(0, 0, pad1).OverrideActualController();
		PadData(1, 0, pad2).OverrideActualController();
	}

	static void SetStatus(Stage stage, std::string status)
	{
		std::lock_guard lock(s_room_mutex);
		s_room.stage = stage;
		s_room.status = std::move(status);
	}

	// Ends the session from the session thread, which can't end it itself: the reason and its code go to the room,
	// and whoever watches the room ends the session with them.
	static void SetSessionError(std::string_view code, std::string error)
	{
		std::lock_guard lock(s_room_mutex);
		if (s_session_error.empty())
		{
			s_session_error_code = code;
			s_session_error = std::move(error);
		}
	}

	// Ends the session for a reason that may be translated: the log and the room keep it in English, and the player
	// reads on_screen.
	static void EndSession(std::string_view code, std::string_view reason, std::string_view on_screen);

	// Ends the session for a reason that names the VSync it happened at, in English and in PCSX2's language.
	static void EndAtVSync(std::string_view code, const char* reason, u32 vsync)
	{
		EndSession(code, fmt::format(fmt::runtime(reason), vsync), fmt::format(TRANSLATE_FS("Netplay", reason), vsync));
	}

	static bool Stopping()
	{
		return s_stop_session.load(std::memory_order_acquire);
	}

	static double MillisecondsSince(Common::Timer::Value start)
	{
		return Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - start);
	}

	// Compares the two PCs' checksums of one frame once both have arrived.
	static void Compare(u32 frame)
	{
		const Check& local = s_local_checks[(frame / CHECK_INTERVAL) % CHECK_RING_SIZE];
		const Check& remote = s_remote_checks[(frame / CHECK_INTERVAL) % CHECK_RING_SIZE];
		if (frame < s_compared_until || local.tag != frame + 1 || remote.tag != frame + 1)
			return;

		s_compared_until = frame + 1;
		if (local.checksum != remote.checksum)
		{
			// Where this PC stood at the check, which the two PCs' logs compare.
			const std::array<u64, 2>& cycles = s_check_cycles[(frame / CHECK_INTERVAL) % CHECK_RING_SIZE];
			if (s_live && s_live->metrics && !s_live->metrics->first_failed_check)
			{
				const auto& blocks = s_local_blocks[(frame / CHECK_INTERVAL) % CHECK_RING_SIZE];
				s_live->metrics->first_failed_check = FailedCheck{frame, local.checksum, remote.checksum,
					cycles, {blocks.begin(), blocks.end()}};
			}
			Console.WriteLnFmt("Netplay: VSync {} began at EE cycle {}, IOP cycle {}.", frame, cycles[0], cycles[1]);
			LogBlocks(fmt::format("at VSync {}", frame), s_local_blocks[(frame / CHECK_INTERVAL) % CHECK_RING_SIZE]);
			EndAtVSync("out_of_sync", TRANSLATE_NOOP("Netplay", "the two games went out of sync by VSync {}"), frame);
			return;
		}

		if (s_live && s_live->metrics)
			s_live->metrics->last_matched_frame = frame;
		s_matching_checks++;
		if (s_matching_checks == 1 || s_matching_checks % CHECKS_PER_LOG == 0)
			Console.WriteLn(fmt::format("Netplay: both games identical at VSync {} ({} checks so far).", frame, s_matching_checks));
	}

	// libjuice's callbacks run on its own thread; they record the connection's state and hand packets over.
	static void OnJuiceStateChanged(juice_agent_t*, juice_state_t state, void*)
	{
		Trace::Event(Trace::Kind::Ice, static_cast<u32>(state));
		s_connected.store(state == JUICE_STATE_CONNECTED || state == JUICE_STATE_COMPLETED, std::memory_order_release);
		if (state == JUICE_STATE_FAILED)
			s_connection_failed.store(true, std::memory_order_release);
		s_inbox_changed.notify_all();
	}

	static void OnJuiceLog(juice_log_level_t level, const char* message)
	{
		if (level >= JUICE_LOG_LEVEL_WARN)
			Console.WarningFmt("libjuice: {}", message);
		else
			Console.WriteLnFmt("libjuice: {}", message);
	}

	static void OnJuiceGatheringDone(juice_agent_t*, void*)
	{
		{
			std::lock_guard lock(s_inbox_mutex);
			s_gathered = true;
		}
		s_inbox_changed.notify_all();
	}

	// Keep the trace to the fixed, public fields of known packet headers. Arrival
	// is measured on the transport thread before any simulated lag or inbox wait.
	static void TracePacket(const u8* packet, size_t size, Trace::Kind input, Trace::Kind control)
	{
		if (size < COMMON_SIZE || Read32(packet) != MAGIC || packet[4] != VERSION)
			return;
		switch (static_cast<PacketType>(packet[7]))
		{
			case PacketType::Input:
				if (size >= INPUT_HEADER_SIZE && packet[6] <= MAX_INPUTS_PER_PACKET &&
					size == INPUT_HEADER_SIZE + packet[6] * sizeof(Input))
					Trace::Event(input, Read32(packet + 32), Read32(packet + 12), packet[6], Read32(packet + 8));
				break;
			case PacketType::Ping:
			case PacketType::Pong:
			case PacketType::Start:
			case PacketType::StartAck:
			case PacketType::Leave:
			case PacketType::Ready:
				Trace::Event(control, packet[7]);
				break;
			default:
				break;
		}
	}

	static void OnJuiceReceived(juice_agent_t*, const char* data, size_t size, void*)
	{
		// Keep chat out of gameplay's queue, RNG, wakeups and peer progress accounting.
		const auto* packet = reinterpret_cast<const u8*>(data);
		if (size >= COMMON_SIZE && (packet[7] == static_cast<u8>(PacketType::Chat) ||
				packet[7] == static_cast<u8>(PacketType::ChatAck)))
		{
			const bool ack = packet[7] == static_cast<u8>(PacketType::ChatAck);
			constexpr size_t header = COMMON_SIZE + 4;
			if (Read32(packet) == MAGIC && packet[4] == VERSION && packet[6] == 0 &&
				(ack ? size == header : (size > header && size <= header + NetplayChat::MAX_BYTES)))
				NetplayChat::Enqueue(Read32(packet + COMMON_SIZE), {data + header, size - header});
			return;
		}
		TracePacket(packet, size, Trace::Kind::InputReceived, Trace::Kind::Received);
		{
			std::lock_guard lock(s_inbox_mutex);
			// A simulated lag holds the packet, as if it arrived later: it counts from then for everything, the ping too.
			double held_ms = s_config.lag_ms;
			if (s_config.jitter_ms > 0.0)
				held_ms += std::uniform_real_distribution<double>(0.0, s_config.jitter_ms)(s_jitter_random);
			s_inbox.push_back({Common::Timer::GetCurrentValue() + Common::Timer::ConvertMillisecondsToValue(held_ms),
				std::vector<u8>(reinterpret_cast<const u8*>(data), reinterpret_cast<const u8*>(data) + size)});
		}
		s_inbox_changed.notify_all();
	}

	// One request to the matchmaking server: a GET, or a POST of `post`. Returns the HTTP status, or a negative
	// HTTPDownloader error, and fills `body`. Each request opens its own connection: a connection kept open across
	// requests can stall for good on some networks, which then cuts it after half a minute.
	static s32 AskMatchmaking(const std::string& path, const std::string* post, std::string* body)
	{
		const std::unique_ptr<HTTPDownloader> http = HTTPDownloader::Create();
		if (!http)
			return HTTPDownloader::HTTP_STATUS_ERROR;
		http->SetTimeout(MATCHMAKING_TIMEOUT_S);
		s32 status = HTTPDownloader::HTTP_STATUS_ERROR;
		const auto done = [&status, body](s32 code, const std::string&, HTTPDownloader::Request::Data data) {
			status = code;
			if (body)
				body->assign(data.begin(), data.end());
		};
		const std::string url = std::string(MATCHMAKING_URL) + path;
		const Common::Timer::Value asked = Common::Timer::GetCurrentValue();
		if (post)
			http->CreatePostRequest(url, *post, done);
		else
			http->CreateRequest(url, done);
		http->WaitForAllRequests();

		// A test's stalled answers: the server handled the request, but this side's answers to its relay-login
		// request and to its connection details come no sooner than the test says after it first asked for each,
		// as when request after request stalls; each attempt's time limit still cuts an answer held past it.
		const bool relay = path.find("/relay/") != std::string::npos;
		if (post && s_config.stall_ms > 0.0 && status >= 0 && (relay || path.rfind("/rooms/", 0) == 0))
		{
			Common::Timer::Value& first = relay ? s_relay_first_asked : s_details_first_asked;
			if (first == 0)
			{
				first = asked;
				Console.WriteLnFmt("Netplay: for this test, the answers to {} come {:.1f} s after the first request.", path,
					s_config.stall_ms / 1000.0);
			}
			const double hold_ms = s_config.stall_ms - Common::Timer::ConvertValueToMilliseconds(asked - first);
			const double limit_ms = MATCHMAKING_TIMEOUT_S * 1000.0;
			while (!Stopping() && MillisecondsSince(asked) < std::min(hold_ms, limit_ms))
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			if (hold_ms > limit_ms)
			{
				Console.ErrorFmt("Request for '{}' timed out", url);
				status = HTTPDownloader::HTTP_STATUS_TIMEOUT;
			}
		}
		return status;
	}

	// Posts to the matchmaking server, trying again while the request fails on the way. A description is stored
	// once, so a refusal after a failed try means that try got through.
	static s32 PostToMatchmaking(const std::string& path, const std::string& post, std::string* body)
	{
		s32 status = HTTPDownloader::HTTP_STATUS_ERROR;
		for (u32 attempt = 0; attempt < MATCHMAKING_ATTEMPTS && !Stopping(); attempt++)
		{
			status = AskMatchmaking(path, &post, body);
			if (status >= 0)
				return (status == 409 && attempt > 0) ? STORED : status;
		}
		return status;
	}

	// Asks for the other side's description every half second until it arrives. Returns false once the session
	// stops, the room is gone, or `timeout_ms` passes.
	static bool AwaitDescription(const std::string& path, double timeout_ms, std::string* description)
	{
		const Common::Timer::Value start = Common::Timer::GetCurrentValue();
		while (!Stopping())
		{
			const s32 status = AskMatchmaking(path, nullptr, description);
			if (status == HTTPDownloader::HTTP_STATUS_OK && !description->empty())
				return true;
			if (status == 404)
			{
				SetSessionError("room_missing", "there is no room with that code");
				return false;
			}
			if (MillisecondsSince(start) >= timeout_ms)
			{
				SetSessionError("never_connected", "the other player never connected");
				return false;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
		}
		return false;
	}

	// For a test that makes the two PCs connect through the relay: a description without the routes an attempt
	// mustn't take, all of them on the direct attempt and all but the relays on the relayed one.
	static std::string ForRelayOnlyTest(const std::string& description, bool relayed)
	{
		if (!s_config.relay_only)
			return description;
		std::string kept;
		for (const std::string_view line : StringUtil::SplitString(description, '\n', false))
		{
			if (line.starts_with("a=candidate:") && !(relayed && line.find(" typ relay") != std::string_view::npos))
				continue;
			kept.append(line);
			kept.push_back('\n');
		}
		return kept;
	}

	static bool UseRemoteDescription(const std::string& received, bool relayed)
	{
		const std::string description = ForRelayOnlyTest(received, relayed);
		if (juice_set_remote_description(s_agent, description.c_str()) != JUICE_ERR_SUCCESS)
		{
			SetSessionError("setup_failed", "the other player's connection details are damaged");
			return false;
		}
		juice_set_remote_gathering_done(s_agent);
		return true;
	}

	struct Relay
	{
		std::string host;
		u16 port = 0;
		std::string username;
		std::string password;
	};

	// Logins for Cloudflare's TURN relays, which the room gives its host and its guest once each, a line each: host,
	// port, username, password. Without any, a match can only connect directly.
	static std::vector<Relay> FetchRelays(const std::string& code)
	{
		std::vector<Relay> relays;
		std::string list;
		const s32 status = PostToMatchmaking(fmt::format("/rooms/{}/relay/{}", code, s_config.host ? "host" : "guest"),
			EMPTY_POST, &list);
		for (size_t start = 0; status == HTTPDownloader::HTTP_STATUS_OK && start < list.size();)
		{
			const size_t end = std::min(list.find('\n', start), list.size());
			std::array<std::string_view, 4> fields;
			std::string_view line = std::string_view(list).substr(start, end - start);
			size_t count = 0;
			for (; count < fields.size() && !line.empty(); count++)
			{
				const size_t space = line.find(' ');
				fields[count] = line.substr(0, space);
				line = space == std::string_view::npos ? std::string_view() : line.substr(space + 1);
			}
			u16 port = 0;
			if (count == fields.size() && line.empty() &&
				std::from_chars(fields[1].data(), fields[1].data() + fields[1].size(), port).ec == std::errc())
			{
				relays.push_back({std::string(fields[0]), port, std::string(fields[2]), std::string(fields[3])});
			}
			start = end + 1;
		}
		if (relays.empty())
			Console.Warning("Netplay: no relay is available, so the two PCs can only connect directly.");
		else
			Console.WriteLnFmt("Netplay: {} relays are available if the two PCs can't connect directly.", relays.size());
		return relays;
	}

	// The relay logins, which a thread of their own fetches from the session's start, so connecting never waits on
	// them: set, empty when no relay is available, once that thread has its answer. Under s_inbox_mutex.
	static std::thread s_relay_fetch;
	static std::optional<std::vector<Relay>> s_relays;

	static void StartFetchingRelays(const std::string& code)
	{
		s_relay_fetch = std::thread([code]() {
			std::vector<Relay> relays = FetchRelays(code);
			{
				std::lock_guard lock(s_inbox_mutex);
				s_relays = std::move(relays);
			}
			s_inbox_changed.notify_all();
		});
	}

	// The relay logins, once they arrived; none once the session stops.
	static std::vector<Relay> AwaitRelays()
	{
		std::unique_lock lock(s_inbox_mutex);
		s_inbox_changed.wait(lock, [] { return s_relays.has_value() || Stopping(); });
		return s_relays.value_or(std::vector<Relay>());
	}

	// The guest's description, which a thread of its own posts until the room has it, so the session goes on once the
	// two PCs connected although the server's answer stalls; the guest may connect before the host has it, as the
	// host answers its checks: the server's status, once that thread has it. Under s_inbox_mutex.
	static std::thread s_description_post;
	static std::optional<s32> s_description_status;

	static void StartPostingDescription(std::string path, std::string posted)
	{
		if (s_description_post.joinable())
			s_description_post.join();
		{
			std::lock_guard lock(s_inbox_mutex);
			s_description_status.reset();
		}
		s_description_post = std::thread([path = std::move(path), posted = std::move(posted)]() {
			const s32 status = PostToMatchmaking(path, posted, nullptr);
			{
				std::lock_guard lock(s_inbox_mutex);
				s_description_status = status;
			}
			s_inbox_changed.notify_all();
		});
	}

	// Whether the server refused the guest's description: its status then, else nothing.
	static std::optional<s32> DescriptionRefused()
	{
		// A post whose every try went unanswered may have got through all the same, as the two PCs connecting shows.
		std::lock_guard lock(s_inbox_mutex);
		if (s_description_status.has_value() && *s_description_status >= 0 && *s_description_status != STORED)
			return s_description_status;
		return std::nullopt;
	}

	// The game a disc image holds: its serial and boot ELF's CRC and, on an NA228 ISO, its build files. Read the way
	// the game list scans images, since nothing runs yet. Returns false when the image can't be read.
	static bool GameIdentity(const std::string& path, u64* identity)
	{
		Error error;
		const Common::Timer::Value start = Common::Timer::GetCurrentValue();
		while (!cdvdLock(&error))
		{
			if (Stopping() || MillisecondsSince(start) >= DISC_LOCK_WAIT_MS)
				return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		const ScopedGuard unlock(&cdvdUnlock);

		CDVD = &CDVDapi_Iso;
		if (!CDVD->open(path, &error))
		{
			Console.ErrorFmt("Netplay: {} could not be read: {}", path, error.GetDescription());
			return false;
		}
		DoCDVDdetectDiskType();
		std::string serial;
		u32 crc = 0;
		cdvdGetDiscInfo(&serial, nullptr, nullptr, &crc, nullptr);
		*identity = XXH3_64bits_withSeed(serial.data(), serial.size(), crc);

		IsoReader iso;
		std::vector<u8> data;
		if (iso.Open())
		{
			for (const char* file : BUILD_FILES)
			{
				if (iso.ReadFile(file, &data))
					*identity = XXH3_64bits_withSeed(data.data(), data.size(), *identity);
			}
		}
		DoCDVDclose();
		return true;
	}

	// What this PC plays with: the emulator build, the game, the BIOS file, and the state the match starts from, or
	// "-" when it starts from power-on. Empty when the game, BIOS or state can't be read.
	static std::string Identity()
	{
		std::string state = "-";
		if (!s_config.state_path.empty())
		{
			const std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(s_config.state_path.c_str());
			if (!data.has_value())
			{
				SetSessionError("state_unreadable", "this PC's starting state could not be read");
				return {};
			}
			state = fmt::format("{:016x}", XXH3_64bits(data->data(), data->size()));
		}

		u64 game = 0;
		if (!GameIdentity(s_config.game_path, &game))
		{
			SetSessionError("game_unreadable", "this PC's game could not be read");
			return {};
		}
		const std::optional<std::vector<u8>> bios = FileSystem::ReadBinaryFile(s_bios_path.c_str());
		if (!bios.has_value())
		{
			SetSessionError("bios_unreadable", "this PC's BIOS could not be read");
			return {};
		}
		const std::string_view build = *BuildVersion::GitHash ? BuildVersion::GitHash : "-";
		return fmt::format("{} {} {:016x} {:016x} {}", IDENTITY_TAG, build, game, XXH3_64bits(bios->data(), bios->size()),
			state);
	}

	static std::vector<std::string_view> SplitWords(std::string_view text)
	{
		std::vector<std::string_view> words;
		while (!text.empty())
		{
			const size_t space = text.find(' ');
			words.push_back(text.substr(0, space));
			text = space == std::string_view::npos ? std::string_view() : text.substr(space + 1);
		}
		return words;
	}

	// Why a session ends: the code PINE gives the NA2.28 app, and what PCSX2 shows and logs.
	struct Ending
	{
		std::string_view code;
		std::string_view reason;
	};

	// Why the other PC can't play with this one, or nothing when it can.
	static std::optional<Ending> IdentityDifference(std::string_view theirs)
	{
		const std::vector<std::string_view> ours = SplitWords(s_identity), other = SplitWords(theirs);
		if (other.size() != ours.size() || other[0] != ours[0] || other[1] != ours[1])
			return Ending{"different_build", "the other player has a different PCSX2-NA228 build"};
		if (other[2] != ours[2])
			return Ending{"different_game", "the other player has a different game or NA228 ISO"};
		if (other[3] != ours[3])
			return Ending{"different_bios", "the other player has a different BIOS"};
		// A match that starts from a state starts from the same one on both PCs, and from power-on on neither.
		if (other[4] != ours[4])
			return Ending{"different_state", "the other player starts from a different state"};
		return std::nullopt;
	}

	// A description posted to the server is the identity line, then libjuice's description.
	static std::string_view IdentityLine(const std::string& posted)
	{
		return std::string_view(posted).substr(0, posted.find('\n'));
	}

	static std::string ConnectionDetails(const std::string& posted)
	{
		const size_t newline = posted.find('\n');
		return newline == std::string::npos ? std::string() : posted.substr(newline + 1);
	}

	// Creates the agent and gathers this PC's candidates, from its own addresses, Cloudflare's STUN and, on the
	// relayed attempt, its relays, then returns the description that carries them. The guest gives the host's
	// description first: an agent that gathers before it has the other's takes the controlling role, and one of the two
	// must be controlled.
	static bool GatherDescription(const std::string* remote, const std::vector<Relay>* relays, std::string* description)
	{
		juice_set_log_handler(OnJuiceLog);
		juice_set_log_level(JUICE_LOG_LEVEL_INFO);
		const bool relayed = relays != nullptr;
		std::vector<juice_turn_server_t> servers;
		// The servers point into the relays, which outlive the agent's creation.
		for (size_t i = 0; relayed && i < relays->size(); i++)
		{
			const Relay& relay = (*relays)[i];
			servers.push_back({relay.host.c_str(), relay.username.c_str(), relay.password.c_str(), relay.port});
		}
		juice_config_t config = {};
		config.turn_servers = servers.data();
		config.turn_servers_count = static_cast<int>(servers.size());
		config.concurrency_mode = JUICE_CONCURRENCY_MODE_THREAD;
		config.stun_server_host = STUN_HOST;
		config.stun_server_port = STUN_PORT;
		config.cb_state_changed = OnJuiceStateChanged;
		config.cb_gathering_done = OnJuiceGatheringDone;
		config.cb_recv = OnJuiceReceived;
		config.cb_consent = [](juice_consent_event_t event) { Trace::Event(Trace::Kind::Consent, event); };
		s_agent = juice_create(&config);
		if (!s_agent)
		{
			SetSessionError("setup_failed", "the connection could not be set up");
			return false;
		}
		if (remote && !UseRemoteDescription(*remote, relayed))
			return false;
		if (juice_gather_candidates(s_agent) != JUICE_ERR_SUCCESS)
		{
			SetSessionError("setup_failed", "the connection could not be set up");
			return false;
		}

		// A relay or STUN server some networks block never answers, so the description goes out with the routes
		// that answered in time.
		std::unique_lock lock(s_inbox_mutex);
		s_inbox_changed.wait_for(lock, std::chrono::duration<double, std::milli>(GATHER_WAIT_MS),
			[] { return s_gathered || Stopping(); });
		const bool gathered = s_gathered;
		lock.unlock();
		if (Stopping())
			return false;
		if (!gathered)
			Console.Warning("Netplay: some of this PC's routes didn't answer in time; going ahead with the others.");

		std::array<char, JUICE_MAX_SDP_STRING_LEN> buffer = {};
		if (juice_get_local_description(s_agent, buffer.data(), buffer.size()) != JUICE_ERR_SUCCESS)
		{
			SetSessionError("setup_failed", "this PC's connection details could not be read");
			return false;
		}
		*description = ForRelayOnlyTest(buffer.data(), relayed);
		return true;
	}

	// The room's slot for a side's description on the direct attempt or the relayed one.
	static std::string DescriptionPath(const std::string& code, std::string_view side, bool relayed)
	{
		return fmt::format("/rooms/{}/{}{}", code, side, relayed ? "-relayed" : "");
	}

	// The host's part of an attempt: gathers, with its relays on the relayed attempt, posts its description, and
	// waits up to `wait_ms` for the guest's.
	static bool ExchangeAsHost(const std::string& code, const std::vector<Relay>* relays, double wait_ms)
	{
		const bool relayed = relays != nullptr;
		std::string description, guest;
		if (!GatherDescription(nullptr, relays, &description))
			return false;
		// A post whose every try went unanswered may have got through all the same, as the guest's description then
		// shows; only the server's refusal ends the session here.
		const s32 status = PostToMatchmaking(DescriptionPath(code, "host", relayed), s_identity + "\n" + description, nullptr);
		if (status >= 0 && status != STORED)
		{
			SetSessionError("server_refused", "the matchmaking server refused this game's connection details");
			return false;
		}
		if (!AwaitDescription(DescriptionPath(code, "guest", relayed), wait_ms, &guest))
			return false;
		if (const std::optional<Ending> difference = IdentityDifference(IdentityLine(guest)))
		{
			SetSessionError(difference->code, std::string(difference->reason));
			return false;
		}
		return UseRemoteDescription(ConnectionDetails(guest), relayed);
	}

	// The guest's part of an attempt, with the host's description: gathers with it, with its relays on the relayed
	// attempt, and posts its own on a thread of its own, so connecting goes on while the server answers.
	static bool ExchangeAsGuest(const std::string& code, const std::string& host, const std::vector<Relay>* relays)
	{
		const bool relayed = relays != nullptr;
		const std::string connection = ConnectionDetails(host);
		std::string description;
		if (!GatherDescription(&connection, relays, &description))
			return false;
		StartPostingDescription(DescriptionPath(code, "guest", relayed), s_identity + "\n" + description);
		return true;
	}

	// Drops the direct attempt's connection, once the relay comes in.
	static void DropDirectAttempt()
	{
		if (s_description_post.joinable())
			s_description_post.join();
		if (s_agent)
		{
			juice_destroy(s_agent);
			s_agent = nullptr;
		}
		s_connected.store(false, std::memory_order_release);
		s_connection_failed.store(false, std::memory_order_release);
		std::lock_guard lock(s_inbox_mutex);
		s_gathered = false;
		s_inbox.clear();
		s_description_status.reset();
	}

#ifdef _WIN32
	struct PowerThrottlingStateCompat
	{
		ULONG Version;
		ULONG ControlMask;
		ULONG StateMask;
	};
	static constexpr ULONG POWER_THROTTLING_IGNORE_TIMER_RESOLUTION = 0x4;
	static bool s_power_throttling_applied = false;
	static bool s_prev_power_throttling_valid = false;
	static PowerThrottlingStateCompat s_prev_power_throttling = {};

	static void EnableNetplayTimerResolution()
	{
		if (s_power_throttling_applied)
			return;
		HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
		if (!kernel32)
			return;
		using SetProcInfoFn = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
		using GetProcInfoFn = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
		const auto set_fn = reinterpret_cast<SetProcInfoFn>(GetProcAddress(kernel32, "SetProcessInformation"));
		if (!set_fn)
			return;
		const auto get_fn = reinterpret_cast<GetProcInfoFn>(GetProcAddress(kernel32, "GetProcessInformation"));
		s_prev_power_throttling = {};
		s_prev_power_throttling.Version = 1;
		s_prev_power_throttling_valid =
			get_fn && get_fn(GetCurrentProcess(), ProcessPowerThrottling, &s_prev_power_throttling, sizeof(s_prev_power_throttling));

		PowerThrottlingStateCompat state = {};
		state.Version = 1;
		state.ControlMask = POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
		state.StateMask = 0;
		if (set_fn(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state)))
			s_power_throttling_applied = true;
	}

	static void RestoreNetplayTimerResolution()
	{
		if (!s_power_throttling_applied)
			return;
		s_power_throttling_applied = false;
		HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
		if (!kernel32)
			return;
		using SetProcInfoFn = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
		const auto set_fn = reinterpret_cast<SetProcInfoFn>(GetProcAddress(kernel32, "SetProcessInformation"));
		if (!set_fn)
			return;
		PowerThrottlingStateCompat state = {};
		if (s_prev_power_throttling_valid)
		{
			state = s_prev_power_throttling;
		}
		else
		{
			state.Version = 1;
			state.ControlMask = 0;
			state.StateMask = 0;
		}
		set_fn(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
		s_prev_power_throttling_valid = false;
	}
#endif

	static bool s_staged_present_pending = false;

	static void JoinSessionThread()
	{
		s_stop_session.store(true, std::memory_order_release);
		s_inbox_changed.notify_all();
		if (s_session.joinable())
			s_session.join();
	}

	static void CloseConnection()
	{
		NetplayChat::Stop();
		s_staged_present_pending = false;
		JoinSessionThread();
		// The relay logins and the guest's description may still be on their way; each stops at its next try.
		if (s_relay_fetch.joinable())
			s_relay_fetch.join();
		if (s_description_post.joinable())
			s_description_post.join();
		if (s_agent)
		{
			juice_destroy(s_agent);
			s_agent = nullptr;
		}
		Trace::Stop();
		s_connected.store(false, std::memory_order_release);
#ifdef _WIN32
		RestoreNetplayTimerResolution();
#endif
		std::lock_guard lock(s_inbox_mutex);
		s_inbox.clear();
		s_relays.reset();
		s_description_status.reset();
	}

	static void SendPacket(const u8* packet, size_t size)
	{
		const bool sent = s_connected.load(std::memory_order_acquire) &&
			juice_send(s_agent, reinterpret_cast<const char*>(packet), size) == JUICE_ERR_SUCCESS;
		TracePacket(packet, size, sent ? Trace::Kind::InputSent : Trace::Kind::InputFailed,
			sent ? Trace::Kind::Sent : Trace::Kind::Failed);
	}

	static void WriteCommon(u8* packet, PacketType type, u32 count = 0)
	{
		Write32(&packet[0], MAGIC);
		packet[4] = VERSION;
		packet[5] = static_cast<u8>(s_config.timing.delay);
		packet[6] = static_cast<u8>((type == PacketType::Start || type == PacketType::StartAck) ? s_app_mode : count);
		packet[7] = static_cast<u8>(type);
	}

	static void ServiceChat()
	{
		const NetplayTiming::Scope timing(NetplayTiming::CPU::Network);
		NetplayChat::Service([](u32 id, std::string_view text) {
			std::array<u8, COMMON_SIZE + 4 + NetplayChat::MAX_BYTES> packet;
			WriteCommon(packet.data(), text.empty() ? PacketType::ChatAck : PacketType::Chat);
			Write32(packet.data() + COMMON_SIZE, id);
			if (!text.empty())
				std::memcpy(packet.data() + COMMON_SIZE + 4, text.data(), text.size());
			SendPacket(packet.data(), COMMON_SIZE + 4 + text.size());
		});
	}

	static void SendInputs()
	{
		const NetplayTiming::Scope timing(NetplayTiming::CPU::Network);
		const u32 until = s_local_until;
		const u32 first = std::max(s_peer_until, until > MAX_INPUTS_PER_PACKET ? until - MAX_INPUTS_PER_PACKET : 0);
		const u32 count = first < until ? until - first : 0;

		std::array<u8, MAX_PACKET_SIZE> packet = {};
		WriteCommon(packet.data(), PacketType::Input, count);
		Write32(&packet[8], s_remote_until);
		Write32(&packet[12], first);
		Write32(&packet[16], s_newest_check.tag);
		Write64(&packet[20], s_newest_check.checksum);
		packet[28] = static_cast<u8>(s_reported_waits);
		packet[29] = static_cast<u8>(s_reported_waits >> 8);
		packet[30] = static_cast<u8>(s_reported_longest_wait);
		packet[31] = static_cast<u8>(s_reported_longest_wait >> 8);
		Write32(&packet[32], s_frame);
		for (u32 i = 0; i < count; i++)
			std::memcpy(&packet[INPUT_HEADER_SIZE + i * sizeof(Input)], s_local[(first + i) % RING_SIZE].input.data(), sizeof(Input));
		SendPacket(packet.data(), INPUT_HEADER_SIZE + count * sizeof(Input));
	}

	// A packet of the lobby: its type and one 64-bit value, a timer or the match timing and ping.
	static void SendLobbyPacket(PacketType type, u64 value)
	{
		std::array<u8, COMMON_SIZE + 8> packet = {};
		if (type == PacketType::Ping && s_live && s_live->metrics)
			s_live->metrics->Ping(value);
		WriteCommon(packet.data(), type);
		Write64(&packet[COMMON_SIZE], value);
		SendPacket(packet.data(), packet.size());
	}

	void PreMatchPingEstimator::Reset()
	{
		sent_count = 0;
		pending_probes.clear();
		samples.clear();
	}

	void PreMatchPingEstimator::RecordSent(u64 probe_id)
	{
		if (sent_count >= WARMUP_PROBES)
			pending_probes.insert(probe_id);
		++sent_count;
	}

	bool PreMatchPingEstimator::RecordPong(u64 probe_id, double round_trip_ms)
	{
		if (samples.size() >= SAMPLE_COUNT)
			return false;
		if (pending_probes.erase(probe_id) == 0)
			return false;
		samples.push_back(round_trip_ms);
		return true;
	}

	PreMatchPingEstimator::Summary PreMatchPingEstimator::Summarize() const
	{
		if (samples.empty())
			return {};
		std::vector<double> sorted = samples;
		std::sort(sorted.begin(), sorted.end());
		const size_t n = sorted.size();
		const double median = (n % 2 == 0) ? 0.5 * (sorted[n / 2 - 1] + sorted[n / 2]) : sorted[n / 2];
		const size_t p90_idx = (n * 9 / 10 > 0) ? (n * 9 / 10 - 1) : 0;
		const double p90 = sorted[p90_idx];
		return {median, p90, static_cast<u32>(std::lround(median))};
	}

	std::string FormatMatchStartOSDMessage(bool chat_enabled, std::string_view chat_shortcut)
	{
		if (chat_enabled && !chat_shortcut.empty())
			return fmt::format(TRANSLATE_FS("Netplay", "Netplay: the match starts. Press {} to chat."), chat_shortcut);
		return TRANSLATE_STR("Netplay", "Netplay: the match starts.");
	}

	std::string FormatAutoScaleOSDMessage(float new_scale)
	{
		const u32 scale = static_cast<u32>(std::lround(std::max(1.0f, new_scale)));
		if (scale <= 1)
			return TRANSLATE_STR("Netplay", "Resolution lowered to 1× (Native) to keep full speed");
		return fmt::format(TRANSLATE_FS("Netplay", "Resolution lowered to {}× to keep full speed"), scale);
	}

	static bool IsHardwareRenderer(GSRendererType renderer)
	{
		return renderer == GSRendererType::DX11 || renderer == GSRendererType::DX12 ||
			   renderer == GSRendererType::OGL || renderer == GSRendererType::VK ||
			   renderer == GSRendererType::Metal;
	}

	static void MaybeApplyAutoScale()
	{
		if (!s_pending_auto_scale)
			return;
		const PendingAutoScale step = *std::exchange(s_pending_auto_scale, std::nullopt);
		s_auto_scale.pending = false;
		if (!s_live || !IsLiveMatch() || !MTGS::IsOpen() || !IsHardwareRenderer(GSGetCurrentRenderer()))
			return;
		const float current_scale = EmuConfig.GS.UpscaleMultiplier;
		if (!std::isfinite(current_scale) || current_scale <= 1.0f || step.new_scale >= current_scale)
			return;

		// In-memory only: never write PCSX2.ini so saved offline resolution stays unchanged.
		EmuConfig.GS.UpscaleMultiplier = step.new_scale;
		MTGS::ApplySettings();
		s_live->auto_scale_ceiling = step.new_scale;
		Console.WriteLnFmt(
			"Netplay: lowered resolution scale from {:.3g}x to {:.0f}x (speed {:.0f}%, avg wait {:.2f} ms/frame, graphics {:.1f} ms).",
			step.old_scale, step.new_scale, step.speed_percent, step.avg_wait_ms, step.graphics_ms);
		Host::AddKeyedOSDMessage("NetplayAutoScale", FormatAutoScaleOSDMessage(step.new_scale), Host::OSD_INFO_DURATION);
	}

	u64 LiveTiming::SelectStart(u32 ping_ms)
	{
		if (!fixed)
		{
			// Round the one-way trip up at exactly 59.94 Hz. Leave one frame
			// of headroom in the rollback window and delay only the excess.
			constexpr u64 divisor = 2000 * 100;
			const u32 travel = static_cast<u32>((u64(ping_ms) * 5994 + divisor - 1) / divisor);
			if (travel >= cap)
				delay = std::clamp(travel - (cap - 1), delay, MAX_DELAY);
		}

		// Both peers pack the host's integer ping, effective delay and nondefault cap.
		return (u64(ping_ms) << 32) | (cap == LiveTiming{}.cap ? 0u : cap << 8) | delay;
	}

	// The host's Start: the match timing and ping, the players' names as the game's bytes, and the host's P1 control slot.
	static void SendStart(u64 value)
	{
		std::array<u8, START_SIZE> packet = {};
		WriteCommon(packet.data(), PacketType::Start);
		Write64(&packet[COMMON_SIZE], value);
		std::memcpy(&packet[COMMON_SIZE + 8], s_player_names.data(), s_player_names.size());
		std::memcpy(&packet[COMMON_SIZE + 8 + s_player_names.size()], s_match_controls.data(),
			NA228Detection::CONTROL_SLOT_SIZE);
		SendPacket(packet.data(), packet.size());
	}

	// The guest's StartAck: the echoed delay and ping, and the guest's P2 control slot.
	static void SendStartAck(u64 value)
	{
		std::array<u8, START_ACK_SIZE> packet = {};
		WriteCommon(packet.data(), PacketType::StartAck);
		Write64(&packet[COMMON_SIZE], value);
		std::memcpy(&packet[COMMON_SIZE + 8], s_match_controls.data() + NA228Detection::CONTROL_SLOT_SIZE,
			NA228Detection::CONTROL_SLOT_SIZE);
		SendPacket(packet.data(), packet.size());
	}

	// Sends a short burst of Leave packets on intentional local departure so the peer ends promptly.
	static void SendLeaveBurst(std::string_view code)
	{
		if (!ShouldSendLeaveBurst(code, IsLiveMatchSession(), s_agent != nullptr && s_connected.load(std::memory_order_acquire)))
			return;
		std::array<u8, COMMON_SIZE> packet = {};
		WriteCommon(packet.data(), PacketType::Leave);
		for (u32 i = 0; i < LEAVE_BURST_COUNT; ++i)
		{
			SendPacket(packet.data(), packet.size());
			if (i + 1 < LEAVE_BURST_COUNT)
				std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(LEAVE_BURST_INTERVAL_MS)));
		}
	}

	static void SendReady(bool peer_seen)
	{
		std::array<u8, COMMON_SIZE> packet = {};
		WriteCommon(packet.data(), PacketType::Ready, peer_seen ? 1u : 0u);
		SendPacket(packet.data(), packet.size());
	}

	// Answers a Ping with its timer value and how long it waited here, which the round trip leaves out.
	static void SendPong(u64 sent, Common::Timer::Value arrived)
	{
		std::array<u8, COMMON_SIZE + 12> packet = {};
		WriteCommon(packet.data(), PacketType::Pong);
		Write64(&packet[COMMON_SIZE], sent);
		const double waited_ms = Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - arrived);
		Write32(&packet[COMMON_SIZE + 8], static_cast<u32>(std::max(0.0, waited_ms) * 1000.0));
		SendPacket(packet.data(), packet.size());
	}

	// One end of a route, from its candidate line ("a=candidate:<foundation> <component> UDP <priority> <address>
	// <port> typ <type> ..."): its type and address, such as "srflx 203.0.113.5:40000".
	static std::string RouteEnd(std::string_view candidate)
	{
		const std::vector<std::string_view> words = SplitWords(candidate);
		return words.size() >= 8 ? fmt::format("{} {}:{}", words[7], words[4], words[5]) : std::string(candidate);
	}

	// Logs, once the two PCs reach each other and whenever it changes, whether they talk directly or through the
	// relay, and the pair of addresses they use, and tells the room and the overlay which.
	static void UpdateRoute()
	{
		std::array<char, JUICE_MAX_CANDIDATE_SDP_STRING_LEN> local = {}, remote = {};
		if (!s_agent || juice_get_selected_candidates(s_agent, local.data(), local.size(), remote.data(), remote.size()) != JUICE_ERR_SUCCESS)
			return;
		const bool relayed = std::strstr(local.data(), "typ relay") || std::strstr(remote.data(), "typ relay");
		const std::string route = fmt::format("{}, from this PC's {} to the other's {}",
			relayed ? "through the relay" : "directly", RouteEnd(local.data()), RouteEnd(remote.data()));
		if (route != s_logged_route)
		{
			Trace::Event(Trace::Kind::Route, relayed ? 2 : 1);
			s_logged_route = route;
			Console.WriteLnFmt("Netplay: the two PCs talk {}.", route);
		}
		{
			std::lock_guard lock(s_room_mutex);
			s_room.connected = true;
			s_room.relayed = relayed;
		}
		std::lock_guard lock(s_stats_mutex);
		s_stats.relayed = relayed;
	}

	static void HandleInputs(const u8* packet, size_t size, Common::Timer::Value arrived)
	{
		const u32 count = packet[6];
		if (size < INPUT_HEADER_SIZE || count > MAX_INPUTS_PER_PACKET || size < INPUT_HEADER_SIZE + count * sizeof(Input))
			return;

		const u32 ack = Read32(&packet[8]);
		if (ack > s_peer_until && ack <= s_local_until)
			s_peer_until = ack;
		// Late packets cannot move the peer's clock backwards.
		const u32 sender_frame = Read32(&packet[32]);
		if (sender_frame >= s_peer_frame)
		{
			s_peer_frame = sender_frame;
			s_peer_frame_arrived = arrived;
			s_peer_waits = u32(packet[28]) | (u32(packet[29]) << 8);
			s_peer_longest_wait = u32(packet[30]) | (u32(packet[31]) << 8);
		}

		u32 added = 0;
		const u32 first = Read32(&packet[12]);
		for (u32 i = 0; i < count; i++)
		{
			const u32 frame = first + i;
			if (frame < s_remote_until)
				continue;
			if (frame >= s_frame && frame - s_frame >= RING_SIZE - s_config.timing.cap - 1)
				break;
			Slot& slot = s_remote[frame % RING_SIZE];
			if (slot.tag == frame + 1)
				continue;
			++added;
			slot.tag = frame + 1;
			std::memcpy(slot.input.data(), &packet[INPUT_HEADER_SIZE + i * sizeof(Input)], sizeof(Input));
		}
		while (s_remote[s_remote_until % RING_SIZE].tag == s_remote_until + 1)
			s_remote_until++;

		Trace::Event(Trace::Kind::Processed, s_remote_until, s_peer_until, s_local_until, added);
		const u32 check_tag = Read32(&packet[16]);
		if (check_tag != 0 && check_tag - 1 >= s_compared_until)
		{
			const u32 frame = check_tag - 1;
			s_remote_checks[(frame / CHECK_INTERVAL) % CHECK_RING_SIZE] = {check_tag, Read64(&packet[20])};
			Compare(frame);
		}
	}

	static void HandlePacket(const u8* packet, size_t size, Common::Timer::Value arrived)
	{
		if (size < COMMON_SIZE || Read32(packet) != MAGIC || packet[4] != VERSION)
			return;

		if (!s_heard_from_peer)
		{
			s_heard_from_peer = true;
			Console.WriteLn("Netplay: connected.");
		}

		const PacketType type = static_cast<PacketType>(packet[7]);
		const u64 value = size >= COMMON_SIZE + 8 ? Read64(&packet[COMMON_SIZE]) : 0;
		switch (type)
		{
			case PacketType::Chat:
			case PacketType::ChatAck:
				return; // Diverted before entering the game inbox.
			case PacketType::Input:
				if (s_phase != Phase::Playing)
					break;
				s_ready_barrier.OnPeerInput();
				HandleInputs(packet, size, arrived);
				break;
			case PacketType::Leave:
				if (s_peer_left || !IsActive())
					break;
				s_peer_left = true;
				if (s_phase == Phase::Lobby)
				{
					SetSessionError("left", "the other player left");
					s_stop_session.store(true, std::memory_order_release);
				}
				else
				{
					EndSession("left", "the other player left", TRANSLATE_SV("Netplay", "The other player left."));
				}
				break;
			case PacketType::Ready:
				if (s_ready_barrier.OnPeerReady(packet[6] != 0))
					SendReady(true);
				break;
			case PacketType::Ping:
				SendPong(value, arrived);
				break;
			case PacketType::Pong:
				if (value != 0 && size >= COMMON_SIZE + 12)
				{
					const double round_trip = std::max(0.0,
						Common::Timer::ConvertValueToMilliseconds(arrived - value) - Read32(&packet[COMMON_SIZE + 8]) / 1000.0);
					if (arrived >= value)
					{
						const u32 us = static_cast<u32>(std::min(round_trip * 1000.0 + 0.5, double(UINT32_MAX)));
						const u32 previous = s_previous_rtt_us.value_or(us);
						Trace::Event(Trace::Kind::Ping, us, std::max(us, previous) - std::min(us, previous), s_phase == Phase::Lobby);
						s_previous_rtt_us = us;
					}
					if (s_phase == Phase::Lobby)
					{
						if (s_config.host && arrived >= value)
							s_prematch_ping.RecordPong(value, round_trip);
					}
					else
					{
						if (s_live && s_live->metrics && arrived >= value)
							s_live->metrics->Pong(value, round_trip);
						s_live_ping_ms = round_trip;
						{
							std::lock_guard lock(s_stats_mutex);
							s_stats.ping_ms = static_cast<float>(round_trip);
						}
						UpdateRoute();
					}
				}
				break;
			case PacketType::Start:
			case PacketType::StartAck:
			{
				const bool start = type == PacketType::Start;
				if (start == s_config.host || size < (start ? START_SIZE : START_ACK_SIZE))
					break;

				if (Stopping() || packet[5] != static_cast<u8>(value))
					break;
				if (start && s_start_value)
				{
					// The first ACK may have been lost. Only acknowledge the original
					// agreement, even when a duplicate arrives in the same inbox batch.
					if (value == *s_start_value)
						SendStartAck(*s_start_value);
					break;
				}
				if (s_phase != Phase::Lobby || (!start && (!s_start_value || s_start_acknowledged)))
					break;

				// The guest computes the delay independently from the host's ping.
				// The host checks the entire echo, including that exact ping.
				const u64 expected = start ? s_config.timing.SelectStart(static_cast<u32>(value >> 32)) : *s_start_value;
				if (value != expected)
				{
					if (start)
						SendStartAck(expected);
					SetSessionError("setup_failed", "the players chose different input delays or rollback limits");
					s_stop_session.store(true, std::memory_order_release);
					break;
				}
				if (start)
				{
					s_start_value = expected;
					// The host's names, whatever this PC was given, so both write the same bytes.
					std::memcpy(s_player_names.data(), &packet[COMMON_SIZE + 8], s_player_names.size());
					const NA228Detection::ControlSlot p1 = NA228Detection::SanitizeControlSlot(
						std::span<const u8>(&packet[COMMON_SIZE + 8 + s_player_names.size()],
							NA228Detection::CONTROL_SLOT_SIZE));
					std::memcpy(s_match_controls.data(), p1.data(), p1.size());
					// The guest acknowledges the combined mode, including its own launch.
					s_app_mode = s_app_mode || packet[6] != 0;
					SendStartAck(*s_start_value);
				}
				else
				{
					const NA228Detection::ControlSlot p2 = NA228Detection::SanitizeControlSlot(
						std::span<const u8>(&packet[COMMON_SIZE + 8], NA228Detection::CONTROL_SLOT_SIZE));
					std::memcpy(s_match_controls.data() + NA228Detection::CONTROL_SLOT_SIZE, p2.data(), p2.size());
					s_app_mode = s_app_mode || packet[6] != 0;
					s_start_acknowledged = true;
				}
				break;
			}
		}
	}

	// Handles every packet that has arrived, waiting up to `timeout_ms` for the first one. A packet a simulated lag
	// holds arrives once its time comes.
	static void Receive(double timeout_ms)
	{
		const NetplayTiming::Scope timing(NetplayTiming::CPU::Network);
		std::deque<Received> packets;
		{
			std::unique_lock lock(s_inbox_mutex);
			const Common::Timer::Value deadline = Common::Timer::GetCurrentValue() + Common::Timer::ConvertMillisecondsToValue(timeout_ms);
			for (;;)
			{
				const Common::Timer::Value now = Common::Timer::GetCurrentValue();
				Common::Timer::Value next = deadline;
				for (auto it = s_inbox.begin(); it != s_inbox.end();)
				{
					if (it->arrived <= now)
					{
						packets.push_back(std::move(*it));
						it = s_inbox.erase(it);
					}
					else
					{
						next = std::min(next, it->arrived);
						++it;
					}
				}
				if (!packets.empty() || now >= deadline)
					break;
				{
					const NetplayTiming::Scope wait(NetplayTiming::CPU::Remote);
					ScopedRealtimeSleep rt_sleep(IsLiveMatch());
					s_inbox_changed.wait_for(lock, std::chrono::duration<double, std::milli>(
						Common::Timer::ConvertValueToMilliseconds(next - now)));
				}
			}
		}
		for (const Received& packet : packets)
		{
			if (s_ended.load(std::memory_order_acquire))
				return;
			HandlePacket(packet.data.data(), packet.data.size(), packet.arrived);
		}
	}

	// How an attempt to connect ended.
	enum class Attempt
	{
		Connected,
		// The time ran out, or libjuice gave up.
		NotConnected,
		// On the guest's direct attempt: the host brought in the relay.
		Relay,
		Ended,
	};

	// The session thread, once matchmaking passed both descriptions: waits up to `limit_ms` for the two PCs to reach
	// each other. The guest's description goes to the room on its own thread meanwhile, and a refusal ends the wait.
	// With `host_relayed`, the guest also checks the room every second for the host's relayed description, which the
	// host posts when its direct attempt runs out, and returns Relay with it.
	static Attempt AwaitConnection(double limit_ms, const std::string& code = {}, std::string* host_relayed = nullptr)
	{
		SetStatus(Stage::Connecting, "Connecting to the other player...");
		const Common::Timer::Value start = Common::Timer::GetCurrentValue();
		Common::Timer::Value checked = 0;
		while (!s_connected.load(std::memory_order_acquire))
		{
			if (Stopping())
				return Attempt::Ended;
			if (const std::optional<s32> refused = DescriptionRefused())
			{
				if (*refused == 409)
					SetSessionError("room_taken", "someone else already joined that room");
				else
					SetSessionError("server_refused", "the matchmaking server refused this game's connection details");
				return Attempt::Ended;
			}
			if (host_relayed && (checked == 0 || MillisecondsSince(checked) >= RELAY_CHECK_MS))
			{
				checked = Common::Timer::GetCurrentValue();
				const s32 status = AskMatchmaking(DescriptionPath(code, "host", true), nullptr, host_relayed);
				if (status == HTTPDownloader::HTTP_STATUS_OK && !host_relayed->empty())
					return Attempt::Relay;
				if (status == 404)
				{
					SetSessionError("room_missing", "there is no room with that code");
					return Attempt::Ended;
				}
				continue;
			}
			// The guest waits for the host, which decides when the direct attempt has run out.
			if ((!host_relayed && s_connection_failed.load(std::memory_order_acquire)) || MillisecondsSince(start) >= limit_ms)
				return Attempt::NotConnected;
			std::unique_lock lock(s_inbox_mutex);
			s_inbox_changed.wait_for(lock, std::chrono::milliseconds(50));
		}
		UpdateRoute();
		return Attempt::Connected;
	}

	static bool NoRoute()
	{
		SetSessionError("no_route", "the two PCs could not connect through their routers");
		return false;
	}

	// The relay logins for the relayed attempt, which may still be on their way. False when there are none.
	static bool AwaitRelaysFor(std::vector<Relay>* relays)
	{
		*relays = AwaitRelays();
		if (Stopping())
			return false;
		return !relays->empty() || NoRoute();
	}

	// The host: opens a room, or takes the one the NA2.28 app opened, and connects with the guest that joins it,
	// directly first. When that hasn't held within DIRECT_CONNECT_MS, it brings in the relay, with logins fetched in
	// the meantime, and the guest follows once it sees the host's relayed description.
	static bool MatchAsHost()
	{
		std::string code = s_config.room_code;
		const bool opened_here = code.empty();
		if (opened_here)
		{
			std::string reply;
			if (PostToMatchmaking("/rooms", EMPTY_POST, &reply) != HTTPDownloader::HTTP_STATUS_OK)
			{
				SetSessionError("server_unreachable", "the matchmaking server could not be reached");
				return false;
			}
			const size_t start = reply.find("\"code\":\"");
			const size_t end = start == std::string::npos ? std::string::npos : reply.find('"', start + 8);
			if (end == std::string::npos)
			{
				SetSessionError("server_refused", "the matchmaking server gave no room code");
				return false;
			}
			code = reply.substr(start + 8, end - start - 8);
		}
		{
			std::lock_guard lock(s_room_mutex);
			s_room.code = code;
			s_room.status = "Waiting for the other player...";
		}
		Console.WriteLnFmt("Netplay: room code {}. Waiting for the other player.", code);
		StartFetchingRelays(code);

		// A room opened here lives ten minutes, and a guest has until shortly before then to join. The app starts
		// the host once a guest has joined the room it opened, so that guest's details come soon.
		if (!ExchangeAsHost(code, nullptr, opened_here ? ROOM_WAIT_MS : FIRST_CONTACT_TIMEOUT_MS))
			return false;
		const Attempt direct = AwaitConnection(DIRECT_CONNECT_MS);
		if (direct != Attempt::NotConnected)
			return direct == Attempt::Connected;

		Console.WriteLnFmt("Netplay: the two PCs didn't reach each other directly within {:.0f} s; bringing in the relay.",
			DIRECT_CONNECT_MS / 1000.0);
		std::vector<Relay> relays;
		if (!AwaitRelaysFor(&relays))
			return false;
		DropDirectAttempt();
		if (!ExchangeAsHost(code, &relays, FIRST_CONTACT_TIMEOUT_MS))
			return false;
		const Attempt relayed = AwaitConnection(CONNECT_TIMEOUT_MS);
		return relayed == Attempt::Connected || (relayed == Attempt::NotConnected && NoRoute());
	}

	// The guest: waits for the host's description in the room and connects with it, directly first, posting its own
	// on the way; once the host brings in the relay, it does too. A guest that can't play with the host posts only
	// its identity, so the host can tell why too.
	static bool MatchAsGuest()
	{
		const std::string& code = s_config.room_code;
		StartFetchingRelays(code);
		std::string host;
		if (!AwaitDescription(DescriptionPath(code, "host", false), FIRST_CONTACT_TIMEOUT_MS, &host))
			return false;
		if (const std::optional<Ending> difference = IdentityDifference(IdentityLine(host)))
		{
			PostToMatchmaking(DescriptionPath(code, "guest", false), s_identity + "\n", nullptr);
			SetSessionError(difference->code, std::string(difference->reason));
			return false;
		}

		if (!ExchangeAsGuest(code, host, nullptr))
			return false;
		std::string host_relayed;
		const Attempt direct = AwaitConnection(FIRST_CONTACT_TIMEOUT_MS, code, &host_relayed);
		if (direct != Attempt::Relay)
			return direct == Attempt::Connected || (direct == Attempt::NotConnected && NoRoute());

		Console.WriteLn("Netplay: the two PCs didn't reach each other directly; the other PC brings in the relay, and so does this one.");
		std::vector<Relay> relays;
		if (!AwaitRelaysFor(&relays))
			return false;
		DropDirectAttempt();
		if (!ExchangeAsGuest(code, host_relayed, &relays))
			return false;
		const Attempt relayed = AwaitConnection(CONNECT_TIMEOUT_MS);
		return relayed == Attempt::Connected || (relayed == Attempt::NotConnected && NoRoute());
	}

	// Publish only the selected delay, never the minimum. The same timing
	// drives the packet header, pad schedule, overlay and match reports.
	static void PublishStartTiming()
	{
		std::lock_guard lock(s_room_mutex);
		s_room.ping_ms = static_cast<u32>(*s_start_value >> 32);
		s_room.input_delay = s_config.timing.delay;
		s_room.rollback_cap = s_config.timing.cap;
		s_room.stage = Stage::Starting;
		s_room.status = "Starting the game...";
	}

	// Select the timing once from the host's pre-match round trips.
	static bool AgreeAsHost()
	{
		SetStatus(Stage::Measuring, "Measuring the ping...");
		s_prematch_ping.Reset();
		Common::Timer::Value start = Common::Timer::GetCurrentValue();
		Common::Timer::Value last_ping = 0;
		while (!s_prematch_ping.Complete())
		{
			if (Stopping())
				return false;
			if (MillisecondsSince(start) >= PREMATCH_TIMEOUT_MS)
			{
				SetSessionError("stopped_responding", "the other player stopped responding");
				return false;
			}
			if (last_ping == 0 || MillisecondsSince(last_ping) >= PING_MS)
			{
				last_ping = Common::Timer::GetCurrentValue();
				s_prematch_ping.RecordSent(last_ping);
				SendLobbyPacket(PacketType::Ping, last_ping);
			}
			Receive(5.0);
		}

		const PreMatchPingEstimator::Summary summary = s_prematch_ping.Summarize();
		Console.WriteLnFmt("Netplay: pre-match ping median {:.1f} ms, p90 {:.1f} ms ({} samples, {} warmup discarded).",
			summary.median_ms, summary.p90_ms, s_prematch_ping.samples.size(), PreMatchPingEstimator::WARMUP_PROBES);
		s_start_value = s_config.timing.SelectStart(summary.ping_ms);
		PublishStartTiming();

		start = Common::Timer::GetCurrentValue();
		Common::Timer::Value last_start = 0;
		while (!s_start_acknowledged)
		{
			if (Stopping())
				return false;
			if (MillisecondsSince(start) >= PREMATCH_TIMEOUT_MS)
			{
				SetSessionError("stopped_responding", "the other player stopped responding");
				return false;
			}
			if (last_start == 0 || MillisecondsSince(last_start) >= START_RESEND_MS)
			{
				last_start = Common::Timer::GetCurrentValue();
				SendStart(*s_start_value);
			}
			Receive(5.0);
		}
		return true;
	}

	// The session thread, guest: answers the host's pings until it sends the match timing.
	static bool AgreeAsGuest()
	{
		SetStatus(Stage::Measuring, "Measuring the ping...");
		const Common::Timer::Value start = Common::Timer::GetCurrentValue();
		while (!s_start_value)
		{
			if (Stopping())
				return false;
			if (MillisecondsSince(start) >= PREMATCH_TIMEOUT_MS)
			{
				SetSessionError("stopped_responding", "the other player stopped responding");
				return false;
			}
			Receive(5.0);
		}
		PublishStartTiming();
		return true;
	}

	// Everything before the boot, on its own thread: the identity, matchmaking, the connection and the delay. Once
	// both PCs agree, the room says the game can boot, and the CPU thread takes the session over from its first VSync.
	static void StartRecording();

	static void RunSession()
	{
		s_identity = Identity();
		if (s_identity.empty())
			return;
		Console.WriteLnFmt("Netplay: this PC plays with {}.", s_identity);

		if (!(s_config.host ? MatchAsHost() : MatchAsGuest()) || !(s_config.host ? AgreeAsHost() : AgreeAsGuest()) || Stopping())
		{
			return;
		}

		Console.WriteLnFmt("Netplay: ping {} ms, input delay {}; starting the game.",
			static_cast<u32>(*s_start_value >> 32), s_config.timing.delay);
		// Frames before the delay have no input from either player: both run them with released pads.
		for (u32 frame = 0; frame < s_config.timing.delay; frame++)
		{
			s_local[frame] = {frame + 1, NEUTRAL_INPUT};
			s_remote[frame] = {frame + 1, NEUTRAL_INPUT};
		}
		s_remote_until = s_config.timing.delay;
		s_peer_until = s_config.timing.delay;
		s_local_until = s_config.timing.delay;
		s_own_input = NEUTRAL_INPUT;
		StartRecording();
#ifdef _WIN32
		EnableNetplayTimerResolution();
#endif
		s_previous_rtt_us.reset();
		s_phase = Phase::Playing;

		std::lock_guard lock(s_room_mutex);
		s_room.ready = true;
	}

	// While waiting on the other PC: keeps the window responsive, holds the wait while paused, and ends the session
	// when emulation stops or the other PC goes quiet for too long. Returns false once the session ended.
	static bool KeepWaiting(Common::Timer::Value now, Common::Timer::Value& waiting_since, double timeout_ms)
	{
		Host::PumpMessagesOnCPUThread();
		if (!IsActive())
			return false;

		const VMState state = VMManager::GetState();
		if (state == VMState::Paused)
		{
			waiting_since = now;
			return true;
		}
		if (state != VMState::Running)
		{
			End("stopped", TRANSLATE_NOOP("Netplay", "emulation stopped"));
			return false;
		}
		if (s_connection_failed.load(std::memory_order_acquire))
		{
			End("connection_broke", TRANSLATE_NOOP("Netplay", "the connection to the other player broke"));
			return false;
		}
		if (Common::Timer::ConvertValueToMilliseconds(now - waiting_since) >= timeout_ms)
		{
			End("stopped_responding", TRANSLATE_NOOP("Netplay", "the other player stopped responding"));
			return false;
		}
		return true;
	}

	static double FinishCapWait()
	{
		LiveMatch& live = *s_live;
		if (!live.waiting_since)
			return 0.0;
		NetplayTiming::WaitEnd();
		Trace::Event(Trace::Kind::WaitEnd, s_remote_until);
		const double elapsed = MillisecondsSince(live.waiting_since);
		live.waiting_since = 0;
		live.cap_waits++;
		live.cap_wait_ms += elapsed;
		live.max_cap_wait_ms = std::max(live.max_cap_wait_ms, elapsed);
		return elapsed;
	}

	static void ReportLive(bool final, double elapsed, std::string_view code = {})
	{
		LiveMatch& live = *s_live;
		const double speed = elapsed > 0.0 ? live.core.Frame() * VSYNC_MS * 100.0 / elapsed : 0.0;
		Console.WriteLnFmt("Netplay rollback: {} delay={} cap={} frames={} completed={} confirmed={} remote_until={} "
						   "predicted={} resolved={} wrong={} corrected={} propagated={} first_correction={} "
						   "restored={} resimulated={} max_depth={} max_unconfirmed={} cap_waits={} cap_wait_ms={:.3f} "
						   "max_cap_wait_ms={:.3f} checks={} last_check={} matched={} last_matched={} "
						   "pending_checks={} repeated_checks={} changed_checks={} ping_ms={:.2f} speed_pct={:.2f} "
						   "lead_frames={:.2f} settles={} settled_ms={:.2f} peer_waits={} peer_longest_ms={}",
			final ? "final" : "progress", s_config.timing.delay, s_config.timing.cap, s_frame, live.core.Frame(),
			live.confirmed, s_remote_until,
			live.predicted, live.resolved, live.wrong, live.corrected, live.propagated,
			live.first_correction ? static_cast<s64>(*live.first_correction) : -1,
			live.core.Restored(), live.core.Repeated(), live.max_depth, live.max_unconfirmed,
			live.cap_waits, live.cap_wait_ms, live.max_cap_wait_ms,
			live.checks, static_cast<s64>(s_newest_check.tag) - 1,
			s_matching_checks, static_cast<s64>(s_compared_until) - 1, live.pending_checks, live.repeated_checks,
			live.changed_checks, s_live_ping_ms, speed, live.lead_frames, live.settles, live.settled_ms, s_peer_waits,
			s_peer_longest_wait);
		if (!final)
			return;

		for (u32 depth = 1; depth <= s_config.timing.cap; depth++)
		{
			const auto& counts = live.core.AtDepth(depth);
			Console.WriteLnFmt("Netplay rollback: depth={} restored={} resimulated={}", depth, counts.restored, counts.repeated);
		}
		live.core.ReportMetrics();
		ReportMTVUGuards();

		if (live.started && live.metrics)
		{
			MatchMetrics& metrics = *live.metrics;
			metrics.host = s_config.host;
			metrics.timing = s_config.timing;
			metrics.duration_ms = static_cast<u64>(std::llround(elapsed));
			metrics.frames = s_frame;
			metrics.confirmed = live.confirmed;
			metrics.checks = live.checks;
			metrics.matched = s_matching_checks;
			metrics.peer_left = s_peer_left;
			metrics.remote_until = s_remote_until;
			metrics.peer_ack_until = s_peer_until;
			metrics.local_until = s_local_until;
			metrics.predicted = live.predicted;
			metrics.resolved = live.resolved;
			metrics.wrong = live.wrong;
			metrics.corrected = live.corrected;
			metrics.propagated = live.propagated;
			metrics.cap_waits = live.cap_waits;
			metrics.cap_wait_ms = live.cap_wait_ms;
			metrics.max_cap_wait_ms = live.max_cap_wait_ms;
			metrics.speed_pct = speed;
			metrics.resimulated = live.core.Repeated();
			// Timing is recorded only after the entire correction completed.
			for (u32 depth = 1; depth <= s_config.timing.cap; ++depth)
				metrics.depth_counts[depth - 1] = live.core.AtDepth(depth).timing.count;
			{
				std::lock_guard lock(s_room_mutex);
				if (s_room.connected)
					metrics.relayed = s_room.relayed;
			}
			metrics.cpu = GetCPUInfo().name;
			if (!metrics.Write(s_config.record_path, code))
				Console.Warning("Netplay: could not save match metrics.");
		}
	}

	static void BeginStatsWindow(Common::Timer::Value now, u32 frame)
	{
		s_window_start = now;
		s_window_first_frame = frame;
		s_window_graphics_ticks = NetplayTiming::GetGraphicsWaitTicks();
	}

	// Settle a sustained lead through the frame limiter, leaving input timing fixed.
	static void EndStatsWindow(Common::Timer::Value now)
	{
		const double elapsed_ms = Common::Timer::ConvertValueToMilliseconds(now - s_window_start);
		const u32 frames = static_cast<u32>(s_window_waits_ms.size());
		const float speed = static_cast<float>(frames * VSYNC_MS / elapsed_ms * 100.0);

		// A PC running ahead of the other waits for its input, and its speed limiter, which keeps a fixed schedule,
		// rushes it ahead again after each wait, so it waits on and off for good. A PC ahead by more than
		// SETTLE_LEAD_FRAMES over a second moves its schedule later by half its lead, which settles it in step with the
		// other within a few seconds; a hiccup on either PC moves neither for long.
		const double lead_frames = frames != 0 ? s_window_lead_frames / frames : 0.0;
		const double settled_ms = lead_frames > SETTLE_LEAD_FRAMES ? std::min(lead_frames * 0.5, MAX_SETTLE_FRAMES) * VSYNC_MS : 0.0;
		s_live->lead_frames = lead_frames;
		if (settled_ms > 0.0)
		{
			VMManager::DelayFrameLimiter(settled_ms);
			s_live->settles++;
			s_live->settled_ms += settled_ms;
		}
		float total_wait_ms = 0.0f;
		for (const float waited_ms : s_window_waits_ms)
		{
			total_wait_ms += waited_ms;
			s_window_longest_wait_ms = std::max(s_window_longest_wait_ms, waited_ms);
			if (waited_ms >= NOTICEABLE_WAIT_MS)
				s_window_waits++;
		}

		const float avg_wait_ms = frames != 0 ? (total_wait_ms / static_cast<float>(frames)) : 0.0f;
		const bool local_slowdown = s_local_slowdown.Update(speed, avg_wait_ms);
		const u64 graphics_ticks = NetplayTiming::GetGraphicsWaitTicks();
		const double graphics_ms = graphics_ticks >= s_window_graphics_ticks
			? static_cast<double>(graphics_ticks - s_window_graphics_ticks) * 1000.0 / static_cast<double>(GetTickFrequency())
			: 0.0;
		if (IsLiveMatch() && s_live && s_live->started)
		{
			const double graphics_ms_per_second = graphics_ms * 1000.0 / elapsed_ms;
			const double elapsed_since_start_ms = Common::Timer::ConvertValueToMilliseconds(now - s_live->started);
			const float current_scale = EmuConfig.GS.UpscaleMultiplier;
			if (const std::optional<float> new_scale = s_auto_scale.Update(
					IsHardwareRenderer(GSGetCurrentRenderer()), current_scale, s_frame, elapsed_since_start_ms,
					speed, avg_wait_ms, graphics_ms_per_second))
			{
				s_pending_auto_scale = PendingAutoScale{current_scale, *new_scale, speed, avg_wait_ms, graphics_ms};
			}
		}

		float ping_ms;
		{
			std::lock_guard lock(s_stats_mutex);
			s_stats.waits += s_window_waits;
			s_stats.longest_wait_ms = std::max(s_stats.longest_wait_ms, s_window_longest_wait_ms);
			s_stats.total_wait_ms += total_wait_ms;
			s_stats.late_frames += s_window_late;
			s_stats.longest_late_ms = std::max(s_stats.longest_late_ms, s_window_longest_late_ms);
			s_stats.speed_percent = speed;
			s_stats.local_slowdown = local_slowdown;
			s_stats.rollback_depth = std::exchange(s_live->window_max_depth, 0u);
			ping_ms = s_stats.ping_ms;
		}
		if (s_window_waits != 0 || s_window_late != 0 || total_wait_ms >= LOGGED_WAIT_MS || speed < LOGGED_SPEED_PERCENT)
		{
			Console.WriteLnFmt("Netplay: VSyncs {} to {}: {:.0f}% of full speed, {:.1f} ms waiting for the other PC's input in all, "
							   "{} VSyncs waited noticeably, the longest {:.1f} ms, and {} ran late on this PC, the latest by "
							   "{:.1f} ms (ping {:.0f} ms, input delay {}).",
				s_window_first_frame, s_frame, speed, total_wait_ms, s_window_waits, s_window_longest_wait_ms, s_window_late,
				s_window_longest_late_ms, ping_ms, s_config.timing.delay);
		}
		if (settled_ms > 0.0)
		{
			Console.WriteLnFmt("Netplay: this PC ran {:.1f} frames ahead of the other over that second, so it runs {:.1f} ms "
							   "later from now.", lead_frames, settled_ms);
		}
		s_reported_waits = static_cast<u16>(std::min<u32>(s_window_waits, 0xffff));
		s_reported_longest_wait = static_cast<u16>(std::min(s_window_longest_wait_ms, 65535.0f));
		ReportLive(false, MillisecondsSince(s_live->started));

		BeginStatsWindow(now, s_frame);
		s_window_waits_ms.clear();
		s_window_lead_frames = 0.0;
		s_window_waits = 0;
		s_window_longest_wait_ms = 0.0f;
		s_window_late = 0;
		s_window_longest_late_ms = 0.0f;
	}

	// The recording keeps the match's names, controls, and app mode together, independent of the replay's launcher.
	static constexpr std::string_view RECORDING_AUTHOR = "NA2.28";
	static constexpr std::string_view CONTROLS_PREFIX = " c:";
	static constexpr std::string_view APP_MODE_SUFFIX = " app";

	static std::string RecordingAuthor()
	{
		std::string author(RECORDING_AUTHOR);
		if (std::any_of(s_player_names.begin(), s_player_names.end(), [](u8 byte) { return byte != 0; }))
		{
			author += ' ';
			for (const u8 byte : s_player_names)
				fmt::format_to(std::back_inserter(author), "{:02x}", byte);
		}
		if (s_match_controls[0] != 0 || s_match_controls[NA228Detection::CONTROL_SLOT_SIZE] != 0)
		{
			author += CONTROLS_PREFIX;
			for (const u8 byte : s_match_controls)
				fmt::format_to(std::back_inserter(author), "{:02x}", byte);
		}
		if (s_app_mode)
			author += APP_MODE_SUFFIX;
		return author;
	}

	static NA228Detection::ControlPair StripRecordedControls(std::string_view& author)
	{
		NA228Detection::ControlPair controls{};
		const size_t suffix_len = CONTROLS_PREFIX.size() + 2 * controls.size();
		if (author.size() < suffix_len ||
			author.substr(author.size() - suffix_len, CONTROLS_PREFIX.size()) != CONTROLS_PREFIX)
			return controls;

		const std::string_view hex = author.substr(author.size() - 2 * controls.size());
		NA228Detection::ControlPair parsed{};
		for (size_t i = 0; i < parsed.size(); i++)
		{
			const std::optional<u8> byte = StringUtil::FromChars<u8>(hex.substr(2 * i, 2), 16);
			if (!byte.has_value())
				return {};
			parsed[i] = *byte;
		}
		author.remove_suffix(suffix_len);
		const NA228Detection::ControlSlot p1 = NA228Detection::SanitizeControlSlot(
			std::span<const u8>(parsed.data(), NA228Detection::CONTROL_SLOT_SIZE));
		const NA228Detection::ControlSlot p2 = NA228Detection::SanitizeControlSlot(
			std::span<const u8>(parsed.data() + NA228Detection::CONTROL_SLOT_SIZE, NA228Detection::CONTROL_SLOT_SIZE));
		std::memcpy(controls.data(), p1.data(), p1.size());
		std::memcpy(controls.data() + NA228Detection::CONTROL_SLOT_SIZE, p2.data(), p2.size());
		return controls;
	}

	static NA228Detection::PlayerNames RecordedPlayerNames(std::string_view author)
	{
		NA228Detection::PlayerNames names{};
		if (author.size() != RECORDING_AUTHOR.size() + 1 + 2 * names.size() || !author.starts_with(RECORDING_AUTHOR))
			return names;
		for (size_t i = 0; i < names.size(); i++)
		{
			const std::optional<u8> byte = StringUtil::FromChars<u8>(author.substr(RECORDING_AUTHOR.size() + 1 + 2 * i, 2), 16);
			if (!byte.has_value())
				return {};
			names[i] = *byte;
		}
		return names;
	}

	// Starts recording the match, when the session asks for it: a PCSX2 input recording that names this PC's build,
	// game and BIOS, which a replay must match, and the sync checks beside it.
	static void StartRecording()
	{
		if (s_config.record_path.empty())
			return;
		auto recording = std::make_unique<InputRecordingFile>();
		const bool from_state = !s_config.state_path.empty();
		if (!recording->openNew(s_config.record_path, from_state))
		{
			Console.ErrorFmt("Netplay: incomplete recording: could not open {}.", s_config.record_path);
			return;
		}
		const MatchFiles files{s_config.record_path};
		if (from_state && !files.Pooled())
		{
			const std::string carried = files.State();
#ifdef _WIN32
			const auto native = [](const std::string& path) { return std::filesystem::path(StringUtil::UTF8StringToWideString(path)); };
#else
			const auto native = [](const std::string& path) { return std::filesystem::path(path); };
#endif
			std::error_code error;
			if (FileSystem::FileExists(carried.c_str()))
				FileSystem::DeleteFilePath(carried.c_str());
			std::filesystem::create_hard_link(native(s_config.state_path), native(carried), error);
			if (error && !FileSystem::CopyFilePath(s_config.state_path.c_str(), carried.c_str(), true))
			{
				Console.ErrorFmt("Netplay: incomplete recording: could not keep the match's state as {}.", carried);
				return;
			}
		}
		recording->setEmulatorVersion();
		recording->setAuthor(RecordingAuthor());
		recording->setGameName(s_identity);
		auto checks = FileSystem::OpenManagedCFile(files.Checks().c_str(), "wb");
		std::unique_ptr<NetplayRecording> writer(new (std::nothrow) NetplayRecording);
		if (!writer || !writer->Start(std::move(recording), std::move(checks)))
		{
			Console.ErrorFmt("Netplay: incomplete recording: could not start the replay writer for {}.", s_config.record_path);
			return;
		}
		s_recording = std::move(writer);
		Console.WriteLnFmt("Netplay: recording the match to {}.", s_config.record_path);
	}

	static void CloseDigest()
	{
		if (s_digest_file)
		{
			// The graphics thread completes the lines in marker order.
			if (MTGS::IsOpen())
				MTGS::WaitGS(false);
			std::fclose(s_digest_file);
			s_digest_file = nullptr;
		}
		if (s_end_digest_file)
		{
			std::fclose(s_end_digest_file);
			s_end_digest_file = nullptr;
		}
		s_terminal_pending = false;
		s_snapshots.reset();
		s_rollback.reset();
		s_state_digest.reset();
	}

	static void StopRecording()
	{
		if (!s_recording)
			return;

		const NetplayTiming::Scope timing(NetplayTiming::CPU::Record);
		const auto result = s_recording->Stop();
		s_recording.reset();
		const u32 confirmed = s_live ? s_live->confirmed : 0;
		const u32 checks = s_live ? s_live->checks : 0;
		if (result.error || result.overflow || result.frames != confirmed || result.checks != checks)
		{
			Console.ErrorFmt("Netplay: incomplete recording: {} overflow={} frames={}/{} checks={}/{} peak={}.",
				result.error ? result.error : (result.overflow ? "queue full" : "missing data"), result.overflow ? 1 : 0,
				result.frames, confirmed, result.checks, checks, result.peak);
		}
		else
		{
			Console.WriteLnFmt("Netplay: recorded confirmed frames={} checks={} peak={}.", result.frames, result.checks, result.peak);
		}
	}

	// Sets up playing back the recorded match at the session's replay path in place of connecting. The recording must
	// name this PC's game and BIOS, and a match that started from a state starts the replay from the one it carries.
	static void StartReplay()
	{
		auto replay = std::make_unique<InputRecordingFile>();
		if (!replay->openExisting(s_config.replay_path))
		{
			SetSessionError("replay_unreadable", "the replay could not be read");
			return;
		}
		const MatchFiles files{s_config.replay_path};
		if (replay->fromSaveState() && s_config.state_path.empty())
		{
			s_config.state_path = files.State();
			if (s_config.state_path.empty())
			{
				SetSessionError("state_unreadable", "the replay needs its starting state");
				return;
			}
		}
		s_identity = Identity();
		if (s_identity.empty())
			return;
		// Any build may play a recording back: where it runs the game differently, a sync check ends the replay. The
		// game, BIOS and starting state must be the match's.
		const std::string recorded_identity = replay->getGameName();
		const std::vector<std::string_view> ours = SplitWords(s_identity), recorded = SplitWords(recorded_identity);
		if (recorded.size() != ours.size() || recorded[0] != ours[0] || recorded[2] != ours[2] || recorded[3] != ours[3] ||
			recorded[4] != ours[4])
		{
			SetSessionError("replay_different", "the replay was recorded with a different game, BIOS or starting state");
			return;
		}
		if (recorded[1] != ours[1])
			Console.WriteLnFmt("Netplay: the replay was recorded on build {}, this is {}.", recorded[1], ours[1]);
		std::string_view author(replay->getAuthor());
		s_app_mode = author.ends_with(APP_MODE_SUFFIX);
		if (s_app_mode)
			author.remove_suffix(APP_MODE_SUFFIX.size());
		s_match_controls = StripRecordedControls(author);
		s_player_names = RecordedPlayerNames(author);
		s_replay_frames = replay->getTotalFrames();
		if (s_config.video && !s_replay_frames)
		{
			SetSessionError("replay_empty", "the replay has no frames");
			return;
		}
		s_replay_checks.clear();
		s_replay_check_differed = false;
		s_replay_checks_matched = 0;
		if (std::FILE* checks = FileSystem::OpenCFile(files.Checks().c_str(), "rb"))
		{
			unsigned frame = 0;
			unsigned long long checksum = 0;
			while (std::fscanf(checks, "%u %llx", &frame, &checksum) == 2)
				s_replay_checks[frame] = checksum;
			std::fclose(checks);
		}
		if (!s_config.digest_path.empty())
		{
			s_digest_file = FileSystem::OpenSharedCFile(s_config.digest_path.c_str(), "wb", FileSystem::FileShareMode::DenyWrite);
			const bool endpoints = !s_config.test_restore && !s_config.test_caches_seed;
			if (endpoints && s_digest_file)
				s_end_digest_file = FileSystem::OpenSharedCFile((s_config.digest_path + ".ends").c_str(), "wb", FileSystem::FileShareMode::DenyWrite);
			if (!s_digest_file || (endpoints && !s_end_digest_file))
			{
				CloseDigest();
				SetSessionError("digest_unwritable", "the digest could not be written");
				return;
			}
			s_state_digest = std::make_unique<StateDigest>();
			Console.WriteLnFmt("Netplay: writing a digest of every frame to {}.", s_config.digest_path);
		}
		if (s_config.test_caches_seed)
		{
			// Small letters are cleared at frame boundaries, capitals by their recompilers inside frames.
			Console.WriteLnFmt("Netplay test: seed {} picks when the recompiler caches {} are emptied, one time in {}.",
				*s_config.test_caches_seed, s_config.test_caches_parts, s_config.test_caches_odds);
		}
		g_test_cache_full = s_config.test_caches_seed && s_config.test_caches_parts.find_first_of("EIV") != std::string::npos;
		for (auto& counter : s_test_cache_full_asked)
			counter.store(0, std::memory_order_relaxed);
		ResetMTVUGuards();
		s_replay = std::move(replay);
		Console.WriteLnFmt("Netplay: replaying {}: {} frames, {} sync checks.", s_config.replay_path, s_replay_frames,
			s_replay_checks.size());
		s_phase = Phase::Playing;
		std::lock_guard lock(s_room_mutex);
		s_room.stage = Stage::Starting;
		s_room.status = "Starting the replay...";
		s_room.ready = true;
	}

	bool IsVideoSession()
	{
		return IsReplaySession() && s_config.video.has_value();
	}

	const ReplayVideo* GetHardwareVideo()
	{
		return IsVideoSession() && s_config.video->TryHardware() ? &*s_config.video : nullptr;
	}

	void CollectVideoAudioSample(const float* sample)
	{
		if (s_video_started) [[unlikely]]
			s_video_audio.insert(s_video_audio.end(), sample, sample + 2);
	}

	// PollInput follows the GS VSync command. Opening here excludes the boot VSync preceding input zero.
	// Each later call pairs the picture just queued with all SPU2 samples since applying the previous input.
	static bool CaptureReplayBoundary(const ReplayVideo& video)
	{
		if (s_frame == 0)
		{
			MTGS::RunOnGSThread([&video]() { s_video_started = GSCapture::BeginReplayVideo(video); });
			MTGS::WaitGS(false);
			return s_video_started;
		}

		// MTGS bounds queued VSyncs. Only startup and finalization need an explicit drain.
		if (!GSCapture::IsCapturing())
			return false;
		MTGS::RunOnGSThread([frame = s_frame, samples = std::move(s_video_audio)]() mutable {
			GSCapture::QueueReplayAudio(frame, std::move(samples));
		});
		s_video_audio.clear();
		return true;
	}

	static bool StopReplayVideo()
	{
		s_video_started = false;
		s_video_audio.clear();
		bool complete = false;
		MTGS::RunOnGSThread([&complete, expected = s_config.video->Pictures(s_frame)]() {
			const bool all_pictures = GSCapture::GetVideoFrameCount() == expected;
			complete = GSCapture::IsRecordingReplay() && GSCapture::EndCapture() && all_pictures;
		});
		MTGS::WaitGS(false);
		return complete;
	}

	static void CheckReplayVSync(u32 frame, u64 checksum)
	{
		const auto check = s_replay_checks.find(frame);
		if (check == s_replay_checks.end())
			return;
		if (check->second == checksum)
		{
			s_replay_checks_matched++;
			return;
		}
		if (!s_digest_file)
		{
			EndAtVSync("replay_differs", TRANSLATE_NOOP("Netplay", "the replay no longer matches the match at VSync {}"), frame);
			return;
		}
		if (!s_replay_check_differed)
		{
			s_replay_check_differed = true;
			Console.WarningFmt("Netplay: the replay's sync check at VSync {} differs from the match's; it goes on, since it writes a digest.", frame);
		}
	}

	static void FinishReplay()
	{
#ifdef _M_X86
		// For the rollback proof: what the recompilers hold after the whole replay, since blocks that overlap and
		// microVU blocks matched on their whole entry state take more code.
		if (s_digest_file)
		{
			size_t used[4], size[4];
			int programs[2], blocks[2];
			recCodeUsage(used[0], size[0]);
			iopRecCodeUsage(used[1], size[1]);
			mVUCodeUsage(0, used[2], size[2], programs[0], blocks[0]);
			mVUCodeUsage(1, used[3], size[3], programs[1], blocks[1]);
			const auto mb = [](size_t bytes) { return static_cast<double>(bytes) / _1mb; };
			Console.WriteLnFmt("Netplay: recompiled code at the replay's end: EE {:.2f} of {:.0f} MB, IOP {:.2f} of {:.0f} MB, "
							   "VU0 {:.2f} of {:.0f} MB in {} programs and {} blocks, "
							   "VU1 {:.2f} of {:.0f} MB in {} programs and {} blocks.",
				mb(used[0]), mb(size[0]), mb(used[1]), mb(size[1]), mb(used[2]), mb(size[2]), programs[0], blocks[0],
				mb(used[3]), mb(size[3]), programs[1], blocks[1]);
		}
#endif
		if (s_digest_file)
		{
			if (THREAD_VU1 && vu1Thread.IsOpen())
				vu1Thread.WaitVU();
			MTGS::WaitGS(false);
			// The very last endpoint can have a queued capture and no subsequent restore.
			if (s_rollback && (!s_rollback->core.GraphicsCaptured() || (THREAD_VU1 && !s_rollback->core.VU1Captured())))
			{
				End("rollback_failed", TRANSLATE_NOOP("Netplay", "a rollback snapshot did not fit"));
				VMManager::SetPaused(true);
				return;
			}
			Console.WriteLnFmt("Netplay: replay sync checks matched={}", s_replay_checks_matched);
		}
		if (s_snapshots)
			s_snapshots->ReportProof(s_replay_frames);
		if (s_rollback)
		{
			const RollbackReplay& replay = *s_rollback;
			replay.core.ReportMetrics();
			Console.WriteLnFmt("Netplay proof: rollback frames={} trials={} wrong={} corrected={} restored={} resimulated={} full={} rejected={} changed={}",
				s_replay_frames, replay.trials, replay.wrong, replay.corrected, replay.core.Restored(), replay.core.Repeated(),
				replay.full, static_cast<int>(replay.rejected), replay.changed);
		}
		if (s_config.video && !StopReplayVideo())
		{
			End("video_failed", "could not finalize the MP4");
			return;
		}
		ReportMTVUGuards();
		End("replay_over", TRANSLATE_NOOP("Netplay", "the replay is over"));
		if (!s_config.video)
			VMManager::SetPaused(true);
	}

	static bool ReadReplayInputs(u32 frame, Inputs& inputs)
	{
		for (u32 port = 0; port < 2; port++)
		{
			const std::optional<PadData> pad = s_replay->readPadData(frame, port, 0);
			if (!pad && (s_digest_file || s_config.video))
				return false;
			inputs[port] = pad ? pad->ToArray() : PadData(port, 0).ToArray();
		}
		return true;
	}

	// One frame of a replay: the sync check due, then the pair of inputs for the next boundary.
	// A replay that writes a digest goes on past a check that differs, to the recording's end: the rollback
	// proof compares its digest with another replay's on the same build, and a build that times the game otherwise
	// than the recording's would end at its first check.
	static void ReplayFrame()
	{
		// PINE follows a replay as it does a match: it plays from its first frame, at the speed it runs, which turbo
		// and the frame limit change.
		if (s_frame == 0)
		{
			{
				std::lock_guard lock(s_room_mutex);
				s_room.stage = Stage::Playing;
			}
			std::lock_guard lock(s_stats_mutex);
			s_stats = {};
			s_stats_live = true;
		}
		if (s_frame % REPLAY_SPEED_FRAMES == 0)
		{
			std::lock_guard lock(s_stats_mutex);
			s_stats.speed_percent = PerformanceMetrics::GetSpeed();
		}

		// During the exercise, only frame zero arrives here via the ordinary VSync.
		// All later checks are sampled at the corrected VSync and published by Confirm.
		if ((!s_rollback || s_frame == 0) && s_frame % CHECK_INTERVAL == 0)
		{
			CheckReplayVSync(s_frame, MemoryChecksum(s_local_blocks[0]));
			if (!IsActive())
				return;
		}
		if (s_config.video && !CaptureReplayBoundary(*s_config.video))
		{
			End("video_failed", s_frame == 0 ? "could not start video capture" : "could not encode the replay");
			return;
		}
		if (s_frame >= s_replay_frames)
		{
			// A straight digest needs the real post-event boundary for the last input.
			// A correction trial has already reached it in ExecuteRollbackFrame.
			if (s_end_digest_file && !s_rollback)
				s_terminal_pending = true;
			else
				FinishReplay();
			return;
		}
		if (!ReadReplayInputs(s_frame, s_pending_inputs))
		{
			EndAtVSync(s_config.video ? "replay_unreadable" : "replay_incomplete",
				TRANSLATE_NOOP("Netplay", "the replay is missing input at VSync {}"), s_frame);
			return;
		}
		s_frame++;
		s_playing_frame.store(s_frame, std::memory_order_release);
	}

	// Sets up making a state from the script at the session's make_state_script, in place of connecting: the console a
	// match boots, alone, with player 1's input from the script and player 2's released.
	static void StartMakingState()
	{
		s_identity = Identity();
		if (s_identity.empty())
			return;
		const std::optional<std::string> script = FileSystem::ReadFileToString(s_config.make_state_script.c_str());
		if (!script.has_value())
		{
			SetSessionError("script_unreadable", "the state's script could not be read");
			return;
		}
		bool saves = false;
		u32 number = 0;
		for (const std::string_view raw : StringUtil::SplitString(*script, '\n', false))
		{
			number++;
			const std::string_view line = StringUtil::StripWhitespace(raw);
			if (line.empty() || line.front() == '#')
				continue;
			const std::vector<std::string_view> words = StringUtil::SplitString(line, ' ');
			const std::optional<u32> frame = words.size() == 2 ? StringUtil::FromChars<u32>(words[words[0] == "save" ? 1 : 0]) : std::nullopt;
			const std::optional<std::vector<u8>> state = (frame && words[0] != "save" && words[1] != "-") ? StringUtil::DecodeHex(words[1]) : std::nullopt;
			if (frame && words[0] == "save")
			{
				s_make_state_frame = *frame;
				saves = true;
			}
			else if (frame && words[1] == "-")
				s_agent_inputs[*frame] = std::nullopt;
			else if (frame && state && state->size() == std::tuple_size_v<Input>)
			{
				Input input;
				std::copy(state->begin(), state->end(), input.begin());
				s_agent_inputs[*frame] = input;
			}
			else
			{
				SetSessionError("script_invalid", fmt::format("line {} of the state's script can't be read", number));
				return;
			}
		}
		if (!saves)
		{
			SetSessionError("script_invalid", "the state's script says no frame to save at");
			return;
		}
		Console.WriteLnFmt("Netplay: making a state at frame {} from {} on {}.", s_make_state_frame,
			s_config.make_state_script, s_identity);
		s_making_state = true;
		s_phase = Phase::Playing;
		std::lock_guard lock(s_room_mutex);
		s_room.stage = Stage::Playing;
		s_room.ready = true;
	}

	// One frame of making a state: player 1's scripted input and player 2 released. At the script's save frame the VM
	// pauses, which it does as this VSync ends, and saves itself there, outside any VSync, so a state loaded from it
	// runs on as this console would have; then PCSX2 quits.
	static void MakeStateFrame()
	{
		if (s_frame == s_make_state_frame)
		{
			s_phase = Phase::Lobby;
			VMManager::SetPaused(true);
			Host::RunOnCPUThread([]() {
				const std::string& path = s_config.make_state_path;
				bool saved = true;
				VMManager::SaveState(path.c_str(), false, false, [&saved](const std::string& error) {
					Console.ErrorFmt("Netplay: the state could not be saved: {}", error);
					saved = false;
				});
				if (const std::optional<std::vector<u8>> data = saved ? FileSystem::ReadBinaryFile(path.c_str()) : std::nullopt)
				{
					Console.WriteLnFmt("Netplay: saved the state at frame {} to {}, hash {:016x}.", s_make_state_frame, path,
						XXH3_64bits(data->data(), data->size()));
				}
				Host::RequestVMShutdown(false, false, false);
			});
			return;
		}
		Input input = NEUTRAL_INPUT;
		{
			std::lock_guard lock(s_agent_mutex);
			if (auto entry = s_agent_inputs.upper_bound(s_frame); entry != s_agent_inputs.begin() && (--entry)->second)
				input = *entry->second;
		}
		s_pending_inputs = {input, NEUTRAL_INPUT};
		s_frame++;
		s_playing_frame.store(s_frame, std::memory_order_release);
	}

	// Called at the same point in both kinds of VSync, before its interrupt.
	static u64 SampleLiveCheck(u32 boundary, bool repeated)
	{
		LiveCheck& check = s_live->candidate;
		check.cycles = {cpuRegs.cycle, psxRegs.cycle};
		check.sample = {boundary + 1, MemoryChecksum(check.blocks)};
		if (repeated)
			check.repeats++;
		else
		{
			check.first = check.sample.checksum;
			check.repeats = 0;
			check.predicted = s_remote_until < boundary;
		}
		return check.sample.checksum;
	}

	static void QueueLiveCheck(u32 boundary, u64 checksum)
	{
		// Defer comparison until the whole correction succeeds. A desync closes
		// the session, so it must never tear down a core executing its callback.
		s_live->ready = {boundary + 1, checksum};
	}

	static Inputs PlayerInputs(u32 frame, const Input& remote);

	static bool PublishLiveCheck(u32 previous)
	{
		LiveMatch& live = *s_live;
		const Check ready = live.ready;
		const LiveCheck& check = live.candidate;
		std::optional<NetplayRecording::Check> checkpoint;
		if (ready.tag)
		{
			if (ready.tag - 1 > live.confirmed || ready.tag != check.sample.tag || ready.checksum != check.sample.checksum)
				return false;
			checkpoint = NetplayRecording::Check{ready.tag - 1, ready.checksum};
		}

		// Copy only the final prefix after the complete rerun, before Compare can
		// end the session. A recording fault cannot affect simulation or sync checks.
		if (s_recording && (previous < live.confirmed || checkpoint))
		{
			const NetplayTiming::Scope timing(NetplayTiming::CPU::Record);
			std::array<Inputs, RollbackCore::CAPACITY> pairs;
			for (u32 f = previous; f < live.confirmed; f++)
				pairs[f - previous] = PlayerInputs(f, s_remote[f % RING_SIZE].input);
			s_recording->Enqueue(previous, std::span(pairs).first(live.confirmed - previous), checkpoint);
		}
		if (!ready.tag)
			return true;
		const u32 frame = ready.tag - 1;

		const u32 index = (frame / CHECK_INTERVAL) % CHECK_RING_SIZE;
		s_check_cycles[index] = check.cycles;
		s_local_blocks[index] = check.blocks;
		s_local_checks[index] = ready;
		s_newest_check = ready;
		live.ready = {};
		live.checks++;
		live.pending_checks += check.predicted;
		live.repeated_checks += check.repeats != 0;
		live.changed_checks += check.first != ready.checksum;
		if (check.repeats)
		{
			Console.WriteLnFmt("Netplay rollback: check frame={} reruns={} first={:016x} final={:016x} ee_cycle={} iop_cycle={}",
				frame, check.repeats, check.first, ready.checksum, check.cycles[0], check.cycles[1]);
		}
		Compare(frame);
		return IsActive();
	}

	static void BeginLiveMatch(Common::Timer::Value& started)
	{
		started = Common::Timer::GetCurrentValue();
		Console.WriteLnFmt("Netplay rollback: start delay={} cap={} lag_ms={:.2f} jitter_ms={:.2f}",
			s_config.timing.delay, s_config.timing.cap, s_config.lag_ms, s_config.jitter_ms);
		NetplayChat::Start(s_config.host, s_player_names);
		Console.WriteLn("Netplay: the match starts.");
		const bool chat_enabled = NetplayChat::Enabled();
		const std::string chat_shortcut = chat_enabled ? InputManager::GetActiveChatShortcut(false) : std::string();
		Host::AddKeyedOSDMessage("Netplay", FormatMatchStartOSDMessage(chat_enabled, chat_shortcut), Host::OSD_INFO_DURATION);
		{
			std::lock_guard lock(s_room_mutex);
			s_room.stage = Stage::Playing;
		}
		const RoomState room = GetRoomState();
		s_live_ping_ms = room.ping_ms;
		s_local_slowdown.Reset();
		s_auto_scale.Reset();
		s_pending_auto_scale.reset();
		{
			std::lock_guard lock(s_stats_mutex);
			s_stats = {static_cast<float>(room.ping_ms), s_config.timing.delay, 0};
			s_stats_live = true;
		}
		UpdateRoute();
	}

	static void PlayFrame()
	{
		if (s_frame == 0)
			BeginLiveMatch(s_live->started);
		if (s_last_live_ping == 0 || Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - s_last_live_ping) >= LIVE_PING_MS)
		{
			s_last_live_ping = Common::Timer::GetCurrentValue();
			SendLobbyPacket(PacketType::Ping, s_last_live_ping);
		}

		if (s_frame % CHECK_INTERVAL == 0)
			SampleLiveCheck(s_frame, false);

		const Common::Timer::Value vsync_start = Common::Timer::GetCurrentValue();
		if (s_last_vsync != 0)
		{
			// Seconds between VSyncs are a pause, not a late VSync.
			const float late_ms = static_cast<float>(Common::Timer::ConvertValueToMilliseconds(vsync_start - s_last_vsync)) - s_last_wait_ms;
			if (late_ms >= LATE_VSYNC_MS && late_ms < 2000.0f)
			{
				s_window_late++;
				s_window_longest_late_ms = std::max(s_window_longest_late_ms, late_ms);
			}
		}
		s_last_vsync = vsync_start;
		if (s_window_start == 0)
			BeginStatsWindow(vsync_start, s_frame);
		else if (Common::Timer::ConvertValueToMilliseconds(vsync_start - s_window_start) >= STATS_WINDOW_MS)
		{
			EndStatsWindow(vsync_start);
			MaybeApplyAutoScale();
		}

		// Always drain arrived packets, even when we can advance without waiting.
		Receive(0.0);
		if (!IsActive())
			return;

		// Sample the local controller once, for this frame at zero delay. The PINE
		// schedule is keyed by the frame on which that input will be played.
		const u32 target = s_frame + s_config.timing.delay;
		NetplayTiming::Sample();
		Input input = ToInput(PadData(0, 0));
		{
			std::lock_guard lock(s_agent_mutex);
			if (auto entry = s_agent_inputs.upper_bound(target); entry != s_agent_inputs.begin() && (--entry)->second)
				input = *entry->second;
		}
		s_local[target % RING_SIZE] = {target + 1, input};
		s_local_until = target + 1;
		NetplayTiming::Send(s_frame, s_remote_until, s_live->confirmed, false);
		SendInputs();

		// Until the other PC's first input arrives, it may still be booting.
		const double timeout_ms = s_remote_until > s_config.timing.delay ? PEER_TIMEOUT_MS : PREMATCH_TIMEOUT_MS;
		Common::Timer::Value last_send = Common::Timer::GetCurrentValue();
		Common::Timer::Value waiting_since = last_send;
		const auto at_cap = [] { return s_frame >= s_remote_until && s_frame - s_remote_until >= s_config.timing.cap; };
		if (at_cap())
		{
			s_live->waiting_since = last_send;
			NetplayTiming::WaitBegin();
			Trace::Event(Trace::Kind::WaitBegin, s_remote_until);
		}
		while (at_cap())
		{
			Receive(1.0);
			if (!IsActive())
				return;

			const Common::Timer::Value now = Common::Timer::GetCurrentValue();
			if (Common::Timer::ConvertValueToMilliseconds(now - last_send) >= RESEND_MS)
			{
				SendInputs();
				last_send = now;
			}
			if (!KeepWaiting(now, waiting_since, timeout_ms))
				return;
		}

		{
			const float waited_ms = static_cast<float>(FinishCapWait());
			s_last_wait_ms = waited_ms;
			s_window_waits_ms.push_back(waited_ms);
			// How far this PC runs ahead of the other: its frame against the other's newest, moved on by the time since
			// that packet arrived and the half round trip it took to come.
			if (s_peer_frame_arrived != 0)
			{
				const double since_ms = Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - s_peer_frame_arrived);
				s_window_lead_frames += static_cast<double>(s_frame) - (s_peer_frame + (since_ms + s_live_ping_ms / 2.0) / VSYNC_MS);
			}
			std::lock_guard lock(s_stats_mutex);
			s_stats.wait_ms += (waited_ms - s_stats.wait_ms) * WAIT_AVERAGE_WEIGHT;
		}
		ServiceChat();

		s_frame++;
		s_playing_frame.store(s_frame, std::memory_order_release);
	}

	static Inputs PlayerInputs(u32 frame, const Input& remote)
	{
		const Input& local = s_local[frame % RING_SIZE].input;
		return s_config.host ? Inputs{local, remote} : Inputs{remote, local};
	}

	// Rebuild holds in frame order. A changed input can affect later predictions
	// even though no packet for those frames has arrived yet.
	static bool ReconcileLive(u32 frame, Input& held, const RollbackCore::BetweenJobs& between_jobs = {})
	{
		LiveMatch& live = *s_live;
		RollbackCore& core = live.core;
		const u32 until = std::min(frame, s_remote_until);
		if (core.Frame() != frame || core.Confirmed() != live.confirmed || until < live.confirmed ||
			frame - live.confirmed > s_config.timing.cap || frame - until >= s_config.timing.cap)
			return false;

		if (live.confirmed)
		{
			const Slot& previous = s_remote[(live.confirmed - 1) % RING_SIZE];
			if (previous.tag != live.confirmed)
				return false;
			held = previous.input;
		}

		std::optional<u32> earliest;
		for (u32 f = live.confirmed; f < frame; f++)
		{
			const Slot& remote = s_remote[f % RING_SIZE];
			const bool actual = remote.tag == f + 1;
			if (s_local[f % RING_SIZE].tag != f + 1 || (f < until && !actual))
				return false;
			if (actual)
			{
				held = remote.input;
				Slot& guess = live.guesses[f % live.guesses.size()];
				if (guess.tag == f + 1)
				{
					Trace::Event(Trace::Kind::Resolved, f, guess.input != held);
					live.resolved++;
					live.wrong += guess.input != held;
					guess = {};
				}
			}

			const auto result = core.Correct(f, PlayerInputs(f, held));
			if (result == RollbackCore::Correction::Unchanged)
				continue;
			if (result != RollbackCore::Correction::Changed)
				return false;
			if (!earliest)
				earliest = f;
			if (actual)
				live.corrected++;
			else
				live.propagated++;
		}

		const u32 restored = core.Restored();
		const u64 repeated = core.Repeated();
		const u32 host_frame = g_FrameCount;
		bool ok;
		{
			const NetplayTiming::Scope timing(earliest ? NetplayTiming::CPU::Rollback : NetplayTiming::cpu_phase);
			if (earliest)
				NetplayTiming::CorrectionBegin();
			ok = core.Confirm(until) && core.Advance(std::nullopt, between_jobs);
		}
		g_FrameCount = host_frame;
		const u32 depth = earliest ? frame - *earliest : 0;
		const bool completed = ok && core.Frame() == frame && core.Confirmed() == until &&
			core.Restored() - restored == (depth != 0) && core.Repeated() - repeated == depth;
		if (earliest)
			NetplayTiming::CorrectionEnd(completed ? depth : 0);
		if (!completed)
			return false;
		if (earliest)
		{
			if (!live.first_correction)
				live.first_correction = earliest;
			live.max_depth = std::max(live.max_depth, depth);
			live.window_max_depth = std::max(live.window_max_depth, depth);
		}

		const u32 previous = live.confirmed;
		live.confirmed = until;
		return PublishLiveCheck(previous) && live.checks == until / CHECK_INTERVAL + 1;
	}

	static bool BeginLiveFrame(u32 frame)
	{
		LiveMatch& live = *s_live;
		// The wait loop and Qt's outer event loop can deliver key changes after
		// we send our input. Keep them for the next poll before restoring the emulated pads.
		s_own_input = ToInput(PadData(0, 0));
		SetBothPads(s_applied_inputs[0], s_applied_inputs[1]);
		std::optional<u64> check;
		if (frame % CHECK_INTERVAL == 0)
		{
			if (live.candidate.sample.tag != frame + 1)
				return false;
			check = live.candidate.sample.checksum;
		}
		if (frame == 0)
			QueueLiveCheck(0, *check);
		else if (!live.core.FinishFrame(check, live.exec_ticks))
			return false;

		Input held = NEUTRAL_INPUT;
		if (!ReconcileLive(frame, held) || s_local[frame % RING_SIZE].tag != frame + 1)
			return false;
		MaybeApplyAutoScale();
		const Slot& remote = s_remote[frame % RING_SIZE];
		const bool predicted = remote.tag != frame + 1;
		const Inputs inputs = PlayerInputs(frame, predicted ? held : remote.input);
		if (!live.core.BeginFrame(inputs))
			return false;
		if (predicted)
		{
			live.guesses[frame % live.guesses.size()] = {frame + 1, held};
			Trace::Event(Trace::Kind::Prediction, frame, s_remote_until);
			live.predicted++;
		}
		const u32 outstanding = frame + 1 - std::min(frame + 1, s_remote_until);
		live.max_unconfirmed = std::max(live.max_unconfirmed, outstanding);
		SetBothPads(inputs[0], inputs[1]);
		s_applied_inputs = inputs;
		live.exec_ticks = 0;
		NetplayTiming::ExecuteBegin(frame);
		live.exec_start = Common::Timer::GetCurrentValue();
		return true;
	}

	static bool HasDirtyLiveInputs(u32 frame, u32* first_dirty_out = nullptr)
	{
		LiveMatch& live = *s_live;
		const u32 until = std::min(frame, s_remote_until);
		if (frame == 0 || frame - until >= s_config.timing.cap || live.core.Frame() != frame ||
			live.core.Confirmed() != live.confirmed || until < live.confirmed ||
			frame - live.confirmed > s_config.timing.cap)
			return false;

		Input held = NEUTRAL_INPUT;
		if (live.confirmed)
		{
			const Slot& previous = s_remote[(live.confirmed - 1) % RING_SIZE];
			if (previous.tag != live.confirmed)
				return false;
			held = previous.input;
		}
		for (u32 f = live.confirmed; f < frame; f++)
		{
			const Slot& remote = s_remote[f % RING_SIZE];
			const bool actual = remote.tag == f + 1;
			if (s_local[f % RING_SIZE].tag != f + 1 || (f < until && !actual))
				return false;
			if (actual)
				held = remote.input;
			if (live.core.HasChangedInput(f, PlayerInputs(f, held)))
			{
				if (first_dirty_out)
					*first_dirty_out = f;
				return true;
			}
		}
		return false;
	}

	static bool BeginLiveFrameIdle(u32 frame)
	{
		Trace::Frame(frame);
		s_own_input = ToInput(PadData(0, 0));
		SetBothPads(s_applied_inputs[0], s_applied_inputs[1]);
		LiveMatch& live = *s_live;
		std::optional<u64> check;
		if (frame % CHECK_INTERVAL == 0)
		{
			if (live.candidate.sample.tag != frame + 1)
				return false;
			check = live.candidate.sample.checksum;
		}
		if (frame == 0)
		{
			BeginLiveMatch(live.started);
			QueueLiveCheck(0, *check);
		}
		else if (!live.core.FinishFrame(check, live.exec_ticks))
		{
			return false;
		}

		u64 target_t = 0;
		const bool has_deadline = VMManager::Internal::GetNextFrameDeadline(&target_t);
		NetplayTiming::Deadline(target_t);
		if (has_deadline && s_staged_present_pending)
			MTGS::ScheduleStagedPresent(target_t);
		bool deadline_handled = false;
		bool deadline_fired_inside_rerun = false;

		const auto on_deadline_reached = [&](bool inside_rerun) {
			if (deadline_handled)
				return;
			deadline_handled = true;
			if (inside_rerun)
				deadline_fired_inside_rerun = true;

			const u64 now_ticks = GetCPUTicks();
			if (has_deadline)
				VMManager::Internal::CommitFrameDeadline(target_t, now_ticks);

			if (s_staged_present_pending)
			{
				s_staged_present_pending = false;
				MTGS::PresentStagedFrame();
			}

			const Input saved_pad0 = ToInput(PadData(0, 0));
			const Input saved_pad1 = ToInput(PadData(1, 0));
			VMManager::Internal::PollInputForNetplay(!inside_rerun);

			const u32 target_frame = frame + s_config.timing.delay;
			NetplayTiming::Sample();
			Input polled = ToInput(PadData(0, 0));
			s_own_input = polled;
			Input input = polled;
			{
				std::lock_guard lock(s_agent_mutex);
				if (auto entry = s_agent_inputs.upper_bound(target_frame); entry != s_agent_inputs.begin() && (--entry)->second)
					input = *entry->second;
			}
			s_local[target_frame % RING_SIZE] = {target_frame + 1, input};
			s_local_until = target_frame + 1;
			NetplayTiming::Send(frame, s_remote_until, live.confirmed, true);
			SendInputs();
			SetBothPads(saved_pad0, saved_pad1);

			const Common::Timer::Value now = Common::Timer::GetCurrentValue();
			if (s_last_live_ping == 0 || Common::Timer::ConvertValueToMilliseconds(now - s_last_live_ping) >= LIVE_PING_MS)
			{
				s_last_live_ping = now;
				SendLobbyPacket(PacketType::Ping, s_last_live_ping);
			}
			if (s_last_vsync != 0)
			{
				const float late_ms = static_cast<float>(Common::Timer::ConvertValueToMilliseconds(now - s_last_vsync)) - s_last_wait_ms;
				if (late_ms >= LATE_VSYNC_MS && late_ms < 2000.0f)
				{
					s_window_late++;
					s_window_longest_late_ms = std::max(s_window_longest_late_ms, late_ms);
				}
			}
			s_last_vsync = now;
			if (s_window_start == 0)
				BeginStatsWindow(now, frame);
			else if (Common::Timer::ConvertValueToMilliseconds(now - s_window_start) >= STATS_WINDOW_MS)
			{
				EndStatsWindow(now);
			}
		};

		const u64 spin_margin_ticks = static_cast<u64>(1.5 * static_cast<double>(GetTickFrequency()) / 1000.0);
		while (!deadline_handled && has_deadline && GetCPUTicks() < target_t)
		{
			const NetplayTiming::Scope timing(NetplayTiming::CPU::Limiter);
			Receive(0.0);
			if (!IsActive())
				return false;

			u32 first_dirty = 0;
			if (HasDirtyLiveInputs(frame, &first_dirty))
			{
				Input early_held = NEUTRAL_INPUT;
				const bool ok = ReconcileLive(frame, early_held, [&]() {
					if (!deadline_handled && has_deadline && GetCPUTicks() >= target_t)
						on_deadline_reached(true);
				});
				if (deadline_fired_inside_rerun)
				{
					deadline_fired_inside_rerun = false;
					const Input saved_pad0 = ToInput(PadData(0, 0));
					PadData(0, 0, s_own_input).OverrideActualController();
					Host::PumpMessagesOnCPUThread();
					InputManager::DrainHostEvents(false);
					s_own_input = ToInput(PadData(0, 0));
					PadData(0, 0, saved_pad0).OverrideActualController();
					if (!IsActive() || VMManager::GetState() != VMState::Running)
						return false;
				}
				if (!ok)
					return false;
				continue;
			}

			const u64 now_ticks = GetCPUTicks();
			if (now_ticks + spin_margin_ticks >= target_t)
			{
				while (GetCPUTicks() < target_t)
				{
				}
				break;
			}

			const double sleep_limit_ms =
				static_cast<double>(target_t - spin_margin_ticks - now_ticks) * 1000.0 / static_cast<double>(GetTickFrequency());
			std::unique_lock lock(s_inbox_mutex);
			const Common::Timer::Value now_timer = Common::Timer::GetCurrentValue();
			double wait_ms = sleep_limit_ms;
			bool packet_ready = false;
			for (const Received& pkt : s_inbox)
			{
				if (pkt.arrived <= now_timer)
				{
					packet_ready = true;
					break;
				}
				wait_ms = std::min(wait_ms, Common::Timer::ConvertValueToMilliseconds(pkt.arrived - now_timer));
			}
			if (!packet_ready && wait_ms > 0.0 && !Stopping())
			{
				ScopedRealtimeSleep rt_sleep(true);
				s_inbox_changed.wait_for(lock, std::chrono::duration<double, std::milli>(wait_ms));
			}
		}

		if (!deadline_handled)
		{
			on_deadline_reached(false);
			if (!IsActive() || VMManager::GetState() != VMState::Running)
				return false;
		}

		Receive(0.0);
		if (!IsActive())
			return false;

		const double timeout_ms = s_remote_until > s_config.timing.delay ? PEER_TIMEOUT_MS : PREMATCH_TIMEOUT_MS;
		Common::Timer::Value last_send = Common::Timer::GetCurrentValue();
		Common::Timer::Value waiting_since = last_send;
		const auto at_cap = [frame] { return frame >= s_remote_until && frame - s_remote_until >= s_config.timing.cap; };
		if (at_cap())
		{
			live.waiting_since = last_send;
			NetplayTiming::WaitBegin();
			Trace::Event(Trace::Kind::WaitBegin, s_remote_until);
			const Input saved_pad0 = ToInput(PadData(0, 0));
			PadData(0, 0, s_own_input).OverrideActualController();
			while (at_cap())
			{
				Receive(1.0);
				if (!IsActive())
					return false;

				const Common::Timer::Value now = Common::Timer::GetCurrentValue();
				if (Common::Timer::ConvertValueToMilliseconds(now - last_send) >= RESEND_MS)
				{
					SendInputs();
					last_send = now;
				}
				if (!KeepWaiting(now, waiting_since, timeout_ms))
					return false;
				InputManager::DrainHostEvents(false);
			}
			s_own_input = ToInput(PadData(0, 0));
			PadData(0, 0, saved_pad0).OverrideActualController();
		}

		{
			const float waited_ms = static_cast<float>(FinishCapWait());
			s_last_wait_ms = waited_ms;
			s_window_waits_ms.push_back(waited_ms);
			if (s_peer_frame_arrived != 0)
			{
				const double since_ms = Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - s_peer_frame_arrived);
				s_window_lead_frames += static_cast<double>(frame) - (s_peer_frame + (since_ms + s_live_ping_ms / 2.0) / VSYNC_MS);
			}
			std::lock_guard lock(s_stats_mutex);
			s_stats.wait_ms += (waited_ms - s_stats.wait_ms) * WAIT_AVERAGE_WEIGHT;
		}
		ServiceChat();

		Input held = NEUTRAL_INPUT;
		if (!ReconcileLive(frame, held) || s_local[frame % RING_SIZE].tag != frame + 1)
			return false;
		MaybeApplyAutoScale();
		const Slot& remote = s_remote[frame % RING_SIZE];
		const bool predicted = remote.tag != frame + 1;
		const Inputs inputs = PlayerInputs(frame, predicted ? held : remote.input);
		if (!live.core.BeginFrame(inputs))
			return false;
		if (predicted)
		{
			live.guesses[frame % live.guesses.size()] = {frame + 1, held};
			Trace::Event(Trace::Kind::Prediction, frame, s_remote_until);
			live.predicted++;
		}
		const u32 outstanding = frame + 1 - std::min(frame + 1, s_remote_until);
		live.max_unconfirmed = std::max(live.max_unconfirmed, outstanding);
		SetBothPads(inputs[0], inputs[1]);
		s_applied_inputs = inputs;
		s_frame++;
		s_playing_frame.store(s_frame, std::memory_order_release);
		live.exec_ticks = 0;
		NetplayTiming::ExecuteBegin(frame);
		live.exec_start = Common::Timer::GetCurrentValue();
		return true;
	}

	void OnNormalFrameEmulated()
	{
		if (!s_live || !s_live->exec_start)
			return;
		const auto end = Common::Timer::GetCurrentValue();
		const auto start = std::exchange(s_live->exec_start, 0);
		s_live->exec_ticks = end > start ? end - start : 0;
		NetplayTiming::ExecuteEnd();
	}

	std::optional<LiveTiming> LiveTiming::ParseRoomTiming(std::string_view value)
	{
		// The room supplies one complete pair. Do not mix it with process-local overrides.
		if (value.size() != 3 || value[1] != ',' || value[0] < '0' || value[2] < '1' ||
			value[0] > '9' || value[2] > '9')
			return std::nullopt;
		LiveTiming timing{static_cast<u32>(value[0] - '0'), static_cast<u32>(value[2] - '0')};
		if (timing.delay > MAX_DELAY || timing.cap > RollbackCore::CAPACITY)
			return std::nullopt;
		return timing;
	}

	bool IsRoomCode(std::string_view code)
	{
		// The server's codes leave out letters and digits that look alike: 0/O, 1/I.
		static constexpr std::string_view ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
		return code.size() == 6 && std::all_of(code.begin(), code.end(), [](char letter) {
			return ALPHABET.find(letter) != std::string_view::npos;
		});
	}

	void Configure(SessionConfig config)
	{
		CloseConnection();
		StopRecording();
		s_staged_present_pending = false;
		ResetMTVUGuards();
		s_config = std::move(config);
		const char* idle_env = std::getenv("PCSX2_NETPLAY_IDLE_SCHEDULE");
		s_config.idle_schedule = (idle_env == nullptr || std::strcmp(idle_env, "0") != 0);
		if (s_config.idle_schedule && s_config.replay_path.empty() && s_config.make_state_path.empty())
			Console.WriteLn("Netplay: idle-time correction scheduling enabled.");
		const char* mtvu_env = std::getenv("PCSX2_NETPLAY_MTVU");
		s_config.mtvu = (mtvu_env == nullptr || std::strcmp(mtvu_env, "0") != 0);
		if (s_config.mtvu && s_config.make_state_path.empty())
			Console.WriteLn("Netplay: deterministic MTVU enabled.");
		s_app_mode = Host::RunByNA228App();
		s_bios_path = EmuConfig.FullpathToBios();
		s_phase = Phase::Lobby;
		s_connection_failed.store(false);
		s_gathered = false;
		s_relay_first_asked = 0;
		s_details_first_asked = 0;
		{
			std::lock_guard lock(s_room_mutex);
			s_room = {};
			s_room.status = s_config.room_code.empty() ? "Opening a room..." : fmt::format("Joining room {}...", s_config.room_code);
			s_session_error_code = {};
			s_session_error = {};
		}
		s_end_reported.store(false, std::memory_order_release);
		s_identity = {};
		s_prematch_ping.Reset();
		s_previous_rtt_us.reset();
		s_local_slowdown.Reset();
		s_auto_scale.Reset();
		s_pending_auto_scale.reset();
		s_window_graphics_ticks = 0;
		s_start_value.reset();
		s_start_acknowledged = false;
		s_heard_from_peer = false;
		s_peer_left = false;
		s_ready_barrier.Reset();
		s_frame = 0;
		s_playing_frame.store(0, std::memory_order_release);
		s_remote_until = 0;
		s_peer_until = 0;
		s_local = {};
		s_remote = {};
		s_local_checks = {};
		s_remote_checks = {};
		s_local_blocks = {};
		s_check_cycles = {};
		s_newest_check = {};
		s_own_input = NEUTRAL_INPUT;
		s_compared_until = 0;
		s_matching_checks = 0;
		s_last_live_ping = 0;
		s_logged_route = {};
		s_local_until = 0;
		s_window_start = 0;
		s_window_first_frame = 0;
		s_window_waits_ms.clear();
		s_window_waits = 0;
		s_window_longest_wait_ms = 0.0f;
		s_window_late = 0;
		s_window_longest_late_ms = 0.0f;
		s_reported_waits = 0;
		s_reported_longest_wait = 0;
		s_peer_frame = 0;
		s_peer_frame_arrived = 0;
		s_peer_waits = 0;
		s_peer_longest_wait = 0;
		s_live_ping_ms = 0.0;
		s_window_lead_frames = 0.0;
		s_last_vsync = 0;
		s_last_wait_ms = 0.0f;
		{
			std::lock_guard lock(s_agent_mutex);
			s_agent_inputs = {};
		}
		{
			std::lock_guard lock(s_stats_mutex);
			s_stats = {};
			s_stats_live = false;
		}
		s_replay.reset();
		s_replay_frames = 0;
		s_replay_checks.clear();
		s_live.reset();
		CloseDigest();
		s_gs_download_logged.reset();
		// Only the host's names count: the guest takes them from the host's Start, and a replay from its recording.
		s_player_names = (s_config.host && s_config.replay_path.empty() && s_config.make_state_path.empty()) ?
							 NA228Detection::MakePlayerNames(s_config.player_names[0], s_config.player_names[1]) :
							 NA228Detection::PlayerNames{};
		s_match_controls = {};
		if (s_config.replay_path.empty() && s_config.make_state_path.empty())
		{
			const NA228Detection::ControlSlot local = NA228Detection::MakeControlSlot(s_config.local_controls);
			std::memcpy(s_match_controls.data() + (s_config.host ? 0 : NA228Detection::CONTROL_SLOT_SIZE), local.data(),
				local.size());
		}
		s_making_state = false;
		s_make_state_frame = 0;
		s_ended.store(false, std::memory_order_release);
		s_replay_session.store(!s_config.replay_path.empty(), std::memory_order_release);
		s_configured.store(true, std::memory_order_release);

		if (!s_config.replay_path.empty())
		{
			StartReplay();
			return;
		}
		if (!s_config.make_state_path.empty())
		{
			StartMakingState();
			return;
		}
		Console.WriteLn(s_config.room_code.empty() ? std::string("Netplay: opening a room.") :
													fmt::format("Netplay: joining room {}.", s_config.room_code));
		s_stop_session.store(false, std::memory_order_release);
		const MatchFiles files{s_config.record_path};
		if (files.Pooled())
			Trace::Start(files.Diagnostic("network.bin"));
		s_session = std::thread(RunSession);
	}

	RoomState GetRoomState()
	{
		std::lock_guard lock(s_room_mutex);
		RoomState room = s_room;
		if (room.end_reason.empty() && !s_session_error.empty())
		{
			room.stage = Stage::Ended;
			room.end_code = s_session_error_code;
			room.end_reason = s_session_error;
		}
		return room;
	}

	std::string ReportStatus()
	{
		if (!s_configured.load(std::memory_order_acquire))
			return fmt::format("stage=none\nframe={}\n", s_offline_frame.load(std::memory_order_acquire));

		static constexpr std::array<const char*, 6> STAGES = {"matching", "connecting", "measuring", "starting", "playing", "ended"};
		const RoomState room = GetRoomState();
		// During a match, the latest ping; before it, the one the host measured.
		const std::optional<ConnectionStats> stats = GetConnectionStats();
		const long ping_ms = stats ? std::lround(stats->ping_ms) : static_cast<long>(room.ping_ms);
		if (room.stage == Stage::Ended)
			s_end_reported.store(true, std::memory_order_release);
		std::string status = fmt::format("stage={}\nping={}\ndelay={}\nroute={}\nreason={}\n", STAGES[static_cast<size_t>(room.stage)],
			ping_ms, room.input_delay, room.connected ? (room.relayed ? "relay" : "direct") : "", room.end_code);
		if (room.rollback_cap)
			status += fmt::format("cap={}\n", room.rollback_cap);
		if (stats)
		{
			status += fmt::format("frame={}\nspeed={:.0f}\nwaited={:.0f}\nwaits={}\nlongest_wait={:.1f}\nlate={}\nlongest_late={:.1f}\n",
				s_playing_frame.load(std::memory_order_acquire), stats->speed_percent, stats->total_wait_ms, stats->waits,
				stats->longest_wait_ms, stats->late_frames, stats->longest_late_ms);
		}
		return status;
	}

	bool ScheduleAgentInput(u32 frame, const std::optional<std::array<u8, 18>>& state)
	{
		std::lock_guard lock(s_agent_mutex);
		s_agent_inputs[frame] = state;
		return true;
	}

	bool SetSimulatedLag(u16 lag_ms, u16 jitter_ms)
	{
		// OnJuiceReceived assigns each packet its arrival time under the inbox lock.
		// Packets already in the queue keep their times when the delay changes.
		std::scoped_lock lock(s_room_mutex, s_inbox_mutex);
		if (!IsActive() || s_room.stage != Stage::Playing || !s_connected.load(std::memory_order_acquire))
			return false;

		s_config.lag_ms = lag_ms;
		s_config.jitter_ms = jitter_ms;
		return true;
	}

	bool IsEndReported()
	{
		return s_end_reported.load(std::memory_order_acquire);
	}

	std::optional<ConnectionStats> GetConnectionStats()
	{
		std::lock_guard lock(s_stats_mutex);
		return s_stats_live ? std::optional<ConnectionStats>(s_stats) : std::nullopt;
	}

	bool IsOverlayShown()
	{
		return s_overlay_shown.load(std::memory_order_acquire);
	}

	void SetOverlayShown(bool shown)
	{
		s_overlay_shown.store(shown, std::memory_order_release);
	}

	bool IsReplaySession()
	{
		return s_replay_session.load(std::memory_order_acquire);
	}

	bool IsActive()
	{
		return s_configured.load(std::memory_order_acquire) && !s_ended.load(std::memory_order_acquire);
	}

	void RestartReplay()
	{
		if (!IsReplaySession() || !s_replay)
			return;
		ResetMTVUGuards();
		s_frame = 0;
		s_playing_frame.store(0, std::memory_order_release);
		{
			std::lock_guard lock(s_room_mutex);
			s_room.stage = Stage::Playing;
			s_room.end_code.clear();
			s_room.end_reason.clear();
		}
		{
			std::lock_guard lock(s_stats_mutex);
			s_stats = {};
			s_stats_live = true;
		}
		s_ended.store(false, std::memory_order_release);
		Host::RemoveKeyedOSDMessage("Netplay");
		Console.WriteLn("Netplay: the replay starts again.");
	}

	void LockSettings(Pcsx2Config& config, const SettingsInterface& si)
	{
		if (!IsActive())
			return;

		// Keeping a GS dump costs time at every VSync. Only development matches can opt in.
		// Starting states must be identical on both PCs, and replays keep their normal setting.
		if (s_config.replay_path.empty())
		{
			config.SaveStateGSDump = s_config.make_state_path.empty() && si.GetBoolValue("NA228", "Development", false) &&
				si.GetBoolValue("NA228", "LiveSaveStateGSDump", false);
		}

		const Pcsx2Config defaults;
		config.Cpu = defaults.Cpu;
		// A change to it resets the recompilers, at a moment the host chose.
		config.Profiler = defaults.Profiler;
		config.Speedhacks = defaults.Speedhacks;
		if (s_config.make_state_path.empty())
			config.Speedhacks.vuThread = s_config.mtvu;
		config.Gamefixes = defaults.Gamefixes;
		config.EnableGameFixes = defaults.EnableGameFixes;
		config.EnablePatches = defaults.EnablePatches;
		config.EnableCheats = false;
		config.EnableWideScreenPatches = false;
		config.EnableNoInterlacingPatches = false;
		config.EnableFastBoot = true;
		config.HostFs = false;
		config.GS.HWDownloadMode = defaults.GS.HWDownloadMode;
		// A settings reload (including the FPS toggle) must not undo this match's reductions.
		if (s_live && s_live->auto_scale_ceiling)
			config.GS.UpscaleMultiplier = std::min(*s_live->auto_scale_ceiling, config.GS.UpscaleMultiplier);
		// They set how many EE cycles a VSync lasts.
		config.GS.FramerateNTSC = defaults.GS.FramerateNTSC;
		config.GS.FrameratePAL = defaults.GS.FrameratePAL;
		config.DEV9 = defaults.DEV9;
		config.USB = defaults.USB;
		config.Pad.MultitapPort0_Enabled = false;
		config.Pad.MultitapPort1_Enabled = false;
		for (u32 port = 0; port < config.Pad.Ports.size(); port++)
			config.Pad.Ports[port].Type = port < 2 ? Pad::ControllerType::DualShock2 : Pad::ControllerType::NotConnected;
		// A card whose file changes is ejected for a moment, which the console sees even with the card out: every card
		// keeps its default file.
		for (size_t card = 0; card < std::size(config.Mcd); card++)
		{
			config.Mcd[card] = defaults.Mcd[card];
			config.Mcd[card].Enabled = false;
		}

		// A state comes out the same on any PC: the GS draws nothing, so its memory holds no pixels a GPU drew, and
		// the state is compressed the one way.
		if (!s_config.make_state_path.empty())
		{
			config.GS.Renderer = GSRendererType::Null;
			config.Savestate = defaults.Savestate;
		}
	}

	void End(std::string_view code, std::string_view reason)
	{
		EndSession(code, reason, TRANSLATE_SV("Netplay", reason));
	}

	static void EndSession(std::string_view code, std::string_view reason, std::string_view on_screen)
	{
		if (!IsActive())
			return;

		// Stop the live clock before draining the recorder and the graphics queue.
		const double played_ms = s_live && s_live->started ? MillisecondsSince(s_live->started) : 0.0;
		s_ended.store(true, std::memory_order_release);
		if (s_config.video)
		{
			if (s_video_started)
				StopReplayVideo();
			if (code == "replay_over")
				Console.WriteLn("Netplay video: complete");
			else
				Console.Error(fmt::format("Netplay video: failed: {}", reason));
		}
		if (s_live)
			FinishCapWait();
		// A cancellation can race the session thread opening the recording before boot.
		if (!s_live && s_session.joinable())
			JoinSessionThread();
		Trace::Event(Trace::Kind::Exit, MatchMetrics::ExitCode(code), s_peer_left);
		// Notify the peer immediately before draining local recording, VU1, or GS queues.
		SendLeaveBurst(code);
		StopRecording();
		if (s_live)
		{
			if (THREAD_VU1 && vu1Thread.IsOpen())
				vu1Thread.WaitVU();
			if (MTGS::IsOpen())
			{
				if (s_live->started && s_live->metrics)
					MTGS::RunOnGSThread([metrics = &*s_live->metrics]() { metrics->ReadGraphics(); });
				MTGS::WaitGS(false);
			}
			NetplayTiming::Stop();
			Trace::Stop(s_live->metrics ? &*s_live->metrics : nullptr);
			ReportLive(true, played_ms, code);
			if (!s_live->core.GraphicsCaptured())
				Console.Error("Netplay: a live rollback graphics snapshot did not fit.");
			if (THREAD_VU1 && !s_live->core.VU1Captured())
				Console.Error("Netplay: a live rollback VU1 snapshot did not fit.");
			s_live.reset();
		}
		CloseDigest();
		// A replay keeps its recording, so it can start again.
		if (!s_replay_session.load(std::memory_order_acquire))
			s_replay.reset();
		{
			std::lock_guard lock(s_room_mutex);
			s_room.stage = Stage::Ended;
			s_room.end_code = code;
			s_room.end_reason = reason;
		}
		{
			std::lock_guard lock(s_stats_mutex);
			s_stats_live = false;
		}
		CloseConnection();

		// The log keeps the reason in English, as na app pcsx2 reads it; the player reads it in PCSX2's language.
		Console.Error(fmt::format("Netplay ended: {}.", reason));
		const std::string osd = (code == "left") ?
			std::string(on_screen) :
			fmt::format(TRANSLATE_FS("Netplay", "Netplay ended: {}."), on_screen);
		Host::AddKeyedOSDMessage("Netplay", osd, Host::OSD_ERROR_DURATION);
	}

	void BeforeInputPoll()
	{
		if (IsActive() && s_phase == Phase::Playing && !s_replay && !s_making_state)
		{
			Trace::Frame(s_frame);
			PadData(0, 0, s_own_input).OverrideActualController();
		}
	}

	// Each VSync of a game outside netplay: pad 1 plays the agent's input scheduled for this frame, counted from the
	// console's start, until a later entry; without one, or after one without a state, it plays the controller's.
	static void OfflineFrame()
	{
		const u32 frame = s_offline_frame.load(std::memory_order_relaxed);
		std::optional<Input> input;
		{
			std::lock_guard lock(s_agent_mutex);
			if (auto entry = s_agent_inputs.upper_bound(frame); entry != s_agent_inputs.begin())
				input = (--entry)->second;
		}
		if (input)
			PadData(0, 0, *input).OverrideActualController();
		s_offline_frame.store(frame + 1, std::memory_order_release);
	}

	bool IsSilentFrame()
	{
		return s_internal != nullptr;
	}

	void WriteMatchSettings(std::span<u8> ram)
	{
		if (const u8* field = NA228Detection::WriteAppMode(ram, s_app_mode))
			RollbackRAM::Mark(field, 4);
		// Making the starting state still needs the offline player-mode dialog.
		if (const u8* field = NA228Detection::WriteOnlineMode(ram, !s_making_state))
			RollbackRAM::Mark(field, 4);
		if (const u8* field = NA228Detection::WriteLaunchControls(ram, s_match_controls))
			RollbackRAM::Mark(field, s_match_controls.size());
	}

	static void WriteHeaderFields()
	{
		const std::span<u8> ram(eeMem->Main, Ps2MemSize::MainRam);
		WriteMatchSettings(ram);
		if (const u8* field = NA228Detection::WritePlayerNames(ram, s_player_names))
			RollbackRAM::Mark(field, s_player_names.size());
	}

	bool UseIdleSchedule()
	{
		return IsLiveMatch() && s_phase == Phase::Playing && s_config.idle_schedule;
	}

	bool ShouldRefreshStagedFrame()
	{
		return s_staged_present_pending && s_internal != nullptr && s_internal->mode == RunMode::Repeated &&
		       UseIdleSchedule() && s_live && s_internal->frame + 1 == s_live->core.CorrectionEnd();
	}

	ScopedRealtimeSleep::ScopedRealtimeSleep(bool active)
	{
#ifdef __APPLE__
		if (!active)
			return;
		mach_timebase_info_data_t tb{};
		if (mach_timebase_info(&tb) == KERN_SUCCESS && tb.numer != 0)
		{
			const auto ms_to_abs = [&](u32 ms) -> uint32_t {
				return static_cast<uint32_t>((static_cast<uint64_t>(ms) * 1000000ull * tb.denom) / tb.numer);
			};
			thread_time_constraint_policy_data_t policy{};
			policy.period = 0;
			policy.computation = ms_to_abs(1);
			policy.constraint = ms_to_abs(2);
			policy.preemptible = 1;
			if (thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
					reinterpret_cast<thread_policy_t>(&policy), THREAD_TIME_CONSTRAINT_POLICY_COUNT) == KERN_SUCCESS)
			{
				m_applied = true;
			}
		}
#else
		(void)active;
#endif
	}

	ScopedRealtimeSleep::~ScopedRealtimeSleep()
	{
#ifdef __APPLE__
		if (m_applied)
		{
			thread_standard_policy_data_t standard{};
			thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_STANDARD_POLICY,
				reinterpret_cast<thread_policy_t>(&standard), THREAD_STANDARD_POLICY_COUNT);
		}
#endif
	}

	void OnDeferredVSync(bool defer_present)
	{
		if (!IsActive() || s_phase != Phase::Playing)
			return;
		s_staged_present_pending = defer_present;
		WriteHeaderFields();
		if (s_frame % CHECK_INTERVAL == 0)
			SampleLiveCheck(s_frame, false);
		PadData(0, 0, s_own_input).OverrideActualController();
	}

	void OnSilentVSync()
	{
		// The match sampled its check here, before the VBlank interrupt and the
		// remainder of the event test. Store a candidate with this execution only.
		WriteHeaderFields();
		s_internal->vsyncs++;
		const u32 boundary = s_internal->frame + 1;
		// Reconstruction reuses the unchanged input's existing check and live candidate.
		if (s_internal->mode != RunMode::Reconstruct && boundary % CHECK_INTERVAL == 0)
			s_internal->check = s_live ? SampleLiveCheck(boundary, true) : MemoryChecksum(s_local_blocks[0]);
	}

	static bool ExecuteSilentFrame(u32 frame, const Inputs& inputs, RunMode mode, std::optional<u64>& check)
	{
		SetBothPads(inputs[0], inputs[1]);
		for (u32 port = 0; port < inputs.size(); port++)
		{
			// Read back the live pads. A different pair in the log alone proves nothing.
			if (PadData(port, 0).ToArray() != inputs[port])
			{
				const char* label = mode == RunMode::Reconstruct ? "reconstructed" : (mode == RunMode::Repeated ? "corrected" : "wrong");
				Console.ErrorFmt("Netplay: {} pad {} did not apply at frame {}.", label, port, frame);
				return false;
			}
		}
		SilentFrame current{frame, mode, check};
		s_internal = &current;
		NetplayTiming::SilentFrame(frame);
		const bool reached = VMManager::Internal::ExecuteRollbackFrame();
		s_internal = nullptr;
		if (!reached || current.vsyncs != 1)
		{
			Console.ErrorFmt("Netplay: internal frame {} reached={} vsyncs={}.", frame, reached, current.vsyncs);
			return false;
		}
		return true;
	}

	void OnVSync()
	{
		if (!IsActive())
		{
			OfflineFrame();
			return;
		}
		if (IsActive() && s_phase == Phase::Playing)
		{
			// Both peers must refresh the session settings and names at the same VSync when 228.BIN reloads.
			WriteHeaderFields();
			if (s_replay)
			{
				ReplayFrame();
				if (s_config.video && !IsActive())
					Host::RequestVMShutdown(false, false, false);
			}
			else if (s_making_state)
				MakeStateFrame();
			else
				PlayFrame();
		}
	}

	const std::string& GetStartState()
	{
		return s_config.state_path;
	}

	void OnVMStarted()
	{
		s_offline_frame.store(0, std::memory_order_release);
		if (IsLiveMatch() && s_phase == Phase::Playing && !s_live)
		{
			s_live = std::make_unique<LiveMatch>(s_config.timing.cap);
			// Use this launch's mode, not the combined flag negotiated with the peer.
			if (Host::RunByNA228App() && !s_config.record_path.empty() &&
				Host::GetBaseBoolSettingValue("Netplay", "EnableMetrics", true))
				s_live->metrics.emplace();
		}
		if (IsActive() && s_config.test_restore && s_digest_file)
			s_snapshots = std::make_unique<RollbackSnapshots>();
		if (IsActive() && s_config.rollback_cap && s_digest_file)
			s_rollback = std::make_unique<RollbackReplay>();
		if (!IsActive() || s_config.held_pad.size() != std::tuple_size_v<Input>)
			return;
		// For a test: what a controller the player touched while the match connected leaves in pad 1.
		Input held;
		std::copy(s_config.held_pad.begin(), s_config.held_pad.end(), held.begin());
		PadData(0, 0, held).OverrideActualController();
		Console.WriteLn("Netplay: for this test, pad 1 holds a controller's input as the console starts.");
	}

	static void WaitForPeerReady()
	{
		s_ready_barrier.MarkLocalReady();
		// Drain any Ready packet that arrived while this PC finished loading.
		Receive(0.0);
		if (!IsActive())
			return;

		const Common::Timer::Value barrier_start = Common::Timer::GetCurrentValue();
		Common::Timer::Value waiting_since = barrier_start;
		Common::Timer::Value last_send = 0;
		Common::Timer::Value last_osd = 0;

		if (!s_ready_barrier.Cleared())
		{
			{
				std::lock_guard lock(s_room_mutex);
				s_room.status = "Waiting for the other player to finish loading...";
			}
			Host::AddKeyedOSDMessage("Netplay", TRANSLATE_STR("Netplay", "Waiting for the other player to finish loading…"),
				Host::OSD_INFO_DURATION);
			last_osd = barrier_start;
		}

		while (IsActive() && !s_ready_barrier.Cleared())
		{
			const Common::Timer::Value now = Common::Timer::GetCurrentValue();
			if (last_send == 0 || MillisecondsSince(last_send) >= READY_RESEND_MS)
			{
				SendReady(false);
				last_send = now;
			}
			if (last_osd != 0 && MillisecondsSince(last_osd) >= READY_OSD_REFRESH_MS)
			{
				Host::AddKeyedOSDMessage("Netplay", TRANSLATE_STR("Netplay", "Waiting for the other player to finish loading…"),
					Host::OSD_INFO_DURATION);
				last_osd = now;
			}
			Receive(5.0);
			if (!IsActive() || s_ready_barrier.Cleared())
				break;
			if (!KeepWaiting(Common::Timer::GetCurrentValue(), waiting_since, PREMATCH_TIMEOUT_MS))
				return;
		}

		if (!IsActive())
			return;

		if (!s_ready_barrier.peer_acked_local)
			SendReady(true);

		Console.WriteLnFmt("Netplay: both players ready (waited {:.0f} ms).", MillisecondsSince(barrier_start));
		VMManager::ResetFrameLimiter();
		if (s_recording)
			NetplayTiming::Start(s_config.record_path, s_config.host, s_config.timing.delay, s_config.timing.cap);
	}

	void BeforeExecute()
	{
		// A pad keeps whatever the player's controller gave it while no game ran, as PCSX2 reads controllers then too,
		// and a state holds no button or stick. The game reads the pads in the frame before the first VSync, which is
		// before the session first writes them, so both start released, or the two PCs part right there.
		if (IsActive() && s_frame == 0)
		{
			s_applied_inputs = {NEUTRAL_INPUT, NEUTRAL_INPUT};
			SetBothPads(NEUTRAL_INPUT, NEUTRAL_INPUT);
			if (IsLiveMatch() && s_phase == Phase::Playing && s_live && !s_ready_barrier.Cleared())
				WaitForPeerReady();
		}
	}

	// A line of the digest for the frame that starts here, and at its detail frame the hash of each 64 KB block of EE
	// and IOP RAM.
	static void WriteDigest(u32 frame, std::optional<u32> endpoint = std::nullopt)
	{
		if (THREAD_VU1 && vu1Thread.IsOpen())
			vu1Thread.WaitVU();
		DigestConsole(*s_state_digest);
		// Read both live machines, including after a restore. The GS thread sees this
		// marker after the matching VSync and before any packets from the next frame.
		std::FILE* file = endpoint ? s_end_digest_file : s_digest_file;
		MTGS::RunOnGSThread([frame, endpoint, file, cpu = s_state_digest->TakeLine()]() {
			StateDigest gs;
			DigestGraphics(gs);
			if (endpoint)
				std::fprintf(file, "%u %u %s %s\n", frame, *endpoint, cpu.c_str(), gs.TakeLine().c_str());
			else
				std::fprintf(file, "%u %s %s\n", frame, cpu.c_str(), gs.TakeLine().c_str());
			std::fflush(file);
		});

		if (s_config.digest_detail_frame != frame)
			return;
		const std::string path = fmt::format("{}{}.{}.blocks", s_config.digest_path, (endpoint && s_rollback) ? ".ends" : "", frame);
		std::FILE* blocks = FileSystem::OpenCFile(path.c_str(), "wb");
		if (!blocks)
		{
			Console.ErrorFmt("Netplay: the digest's blocks could not be written to {}.", path);
			return;
		}
		for (u32 address = 0; address < Ps2MemSize::ExposedRam; address += DIGEST_BLOCK_SIZE)
			std::fprintf(blocks, "ee %08x %016llx\n", address, static_cast<unsigned long long>(XXH3_64bits(eeMem->Main + address, DIGEST_BLOCK_SIZE)));
		for (u32 address = 0; address < Ps2MemSize::ExposedIopRam; address += DIGEST_BLOCK_SIZE)
			std::fprintf(blocks, "iop %08x %016llx\n", address, static_cast<unsigned long long>(XXH3_64bits(iopMem->Main + address, DIGEST_BLOCK_SIZE)));
		std::fclose(blocks);
	}

	void OnGSDownload(u32 bytes)
	{
		const u32 frame = s_internal ? s_internal->frame + 1 : s_frame;
		if (s_gs_download_logged == frame)
			return;
		s_gs_download_logged = frame;
		if (frame == 0)
			Console.WriteLnFmt("Netplay: before frame 0, the console read {} bytes back from the GS, which a session gives as zeros.", bytes);
		else
			Console.WriteLnFmt("Netplay: frame {} read {} bytes back from the GS, which a session gives as zeros.", frame - 1, bytes);
	}

	void OnMTVUInterrupt(u32 flag)
	{
		s_mtvu_interrupts.fetch_add(1, std::memory_order_relaxed);
		if ((s_mtvu_interrupt_logged.fetch_or(flag, std::memory_order_acq_rel) & flag) == 0)
			Console.Error(fmt::format("Netplay MTVU: unexpected interrupt flag=0x{:x} during active netplay session.", flag));
	}

	void OnMTVUFakePackets(u32 count)
	{
		s_mtvu_fake_packets.fetch_add(count, std::memory_order_relaxed);
		if (!s_mtvu_fake_packets_logged.exchange(true, std::memory_order_acq_rel))
			Console.Error(fmt::format("Netplay MTVU: non-zero gifPath[PATH1].mtvu.fakePackets={} at capture boundary.", count));
	}

	void OnMTVUDeferredFakePacket(u32 count)
	{
		s_mtvu_deferred_fake_packets.fetch_add(1, std::memory_order_relaxed);
		if (!s_mtvu_deferred_fake_packets_logged.exchange(true, std::memory_order_acq_rel))
			Console.Error(fmt::format("Netplay MTVU: deferred gifPath[PATH1].mtvu.fakePackets={} remained non-zero after GIF_TRANS_MTVU.", count));
	}

	void OnMTVUPath1OnEE()
	{
		s_mtvu_path1_on_ee.fetch_add(1, std::memory_order_relaxed);
		if (!s_mtvu_path1_on_ee_logged.exchange(true, std::memory_order_acq_rel))
			Console.Error("Netplay MTVU: Gif_Path::ExecuteGSPacket entered PATH1 on EE thread while MTVU is active.");
	}

	bool TestCacheFullPicked(char recompiler, u32 slot)
	{
		if (!IsActive() || !s_config.test_caches_seed || s_config.test_caches_parts.find(recompiler) == std::string::npos)
			return false;

		const size_t idx = recompiler == 'E' ? 0 : (recompiler == 'I' ? 1 : (slot ? 3 : 2));
		const u64 key[2] = {static_cast<u64>(recompiler) | (static_cast<u64>(slot) << 8),
			s_test_cache_full_asked[idx].fetch_add(1, std::memory_order_relaxed)};
		return XXH3_64bits_withSeed(key, sizeof(key), *s_config.test_caches_seed) % s_config.test_caches_odds == 0;
	}

	// For the cache test: what a state load drops, or the parts of it the test names.
	static void ClearTestCaches()
	{
		if (THREAD_VU1 && vu1Thread.IsOpen())
			vu1Thread.WaitVU();
		const std::string& parts = s_config.test_caches_parts;
		const auto has = [&parts](char part) { return parts.find(part) != std::string::npos; };

		if (has('e'))
			mmap_ResetBlockTracking();
		if (has('e') && has('i') && has('v'))
		{
			VMManager::Internal::ClearCPUExecutionCaches();
			return;
		}

		if (has('e') || has('b'))
			Cpu->Reset();
		if (has('i'))
			psxCpu->Reset();
		if (has('v'))
		{
			CpuVU0->Reset();
			CpuVU1->Reset();
			if constexpr (newVifDynaRec)
			{
				dVifReset(0);
				dVifReset(1);
			}
		}
	}

	static Inputs WrongInputs(u32 frame, Inputs inputs)
	{
		// Invert one face button and its pressure on each pad. Vary the button by
		// seed, frame and port, even when the real players have released everything.
		const u64 bits = XXH3_64bits_withSeed(&frame, sizeof(frame), s_config.rollback_seed);
		for (u32 port = 0; port < inputs.size(); port++)
		{
			const u32 face = (bits >> (2 * port)) & 3;
			const u8 mask = static_cast<u8>(0x10 << face);
			inputs[port][1] ^= mask;
			inputs[port][10 + face] = (inputs[port][1] & mask) ? 0 : 0xff;
		}
		return inputs;
	}

	static bool RunRollbackTrial(u32 frame)
	{
		RollbackReplay& replay = *s_rollback;
		RollbackCore& core = replay.core;
		if (core.Frame() != frame || replay.trials != frame || frame >= s_replay_frames)
			return false;
		const u32 depth = std::min(1 + frame % s_config.rollback_cap, s_replay_frames - frame);
		const u32 end = frame + depth;
		std::array<Inputs, RollbackCore::CAPACITY> real;
		real[0] = s_pending_inputs;
		const u32 host_frame = g_FrameCount;
		for (u32 i = 0; i < depth; i++)
		{
			if (i && !ReadReplayInputs(frame + i, real[i]))
				return false;
			const Inputs wrong = WrongInputs(frame + i, real[i]);
			if (wrong[0] == real[i][0] || wrong[1] == real[i][1] || !core.Advance(wrong))
				return false;
			replay.wrong++;
		}
		if (core.Frame() != end)
			return false;

		if (!replay.rejected && end > RollbackCore::CAPACITY)
		{
			// A real past input, one frame beyond the oldest possible resident slot.
			if (core.Correct(end - RollbackCore::CAPACITY - 1, real[0]) != RollbackCore::Correction::OutsideRing)
				return false;
			replay.rejected = true;
		}
		BlockHashes blocks;
		const u64 wrong_ram = MemoryChecksum(blocks);
		// Supply the corrections backwards to exercise the earliest-dirty selection.
		for (u32 i = depth; i != 0; i--)
		{
			if (core.Correct(frame + i - 1, real[i - 1]) != RollbackCore::Correction::Changed)
				return false;
			replay.corrected++;
		}

		// Only the first input becomes permanent. Advance must finish the whole
		// corrected interval before we can examine its endpoint or move back to n+1.
		const u64 repeated = core.Repeated();
		if (!core.Confirm(frame + 1) || !core.Advance(std::nullopt) || core.Frame() != end ||
			core.Repeated() - repeated != depth || core.Restored() != frame + 1)
			return false;
		replay.changed += MemoryChecksum(blocks) != wrong_ram;
		WriteDigest(frame, end);
		if (!core.ReturnToConfirmed() || core.Frame() != frame + 1)
			return false;

		g_FrameCount = host_frame + 1;
		s_applied_inputs = real[0];
		replay.full += depth == s_config.rollback_cap;
		replay.trials++;
		return true;
	}

	bool AtFrameBoundary()
	{
		if (!IsActive() || s_phase != Phase::Playing)
			return false;
		if (s_terminal_pending)
		{
			SetBothPads(s_applied_inputs[0], s_applied_inputs[1]);
			WriteDigest(s_replay_frames, s_replay_frames);
			FinishReplay();
			return true;
		}
		if (UseIdleSchedule() && s_live)
		{
			const u32 frame = s_frame;
			if (BeginLiveFrameIdle(frame))
				return false;
			if (IsActive())
			{
				if (VMManager::GetState() == VMState::Running)
					EndAtVSync("rollback_failed", TRANSLATE_NOOP("Netplay", "rollback failed at VSync {}"), frame);
				else
					End("stopped", TRANSLATE_NOOP("Netplay", "emulation stopped"));
			}
			return true;
		}
		if (s_frame == 0)
			return false;

		// Only a host poll uses the pads as scratch. Subsequent rollback trials must
		// observe the real state left by the preceding correction, including both pads.
		const u32 frame = s_frame - 1;
		if (s_live)
		{
			if (BeginLiveFrame(frame))
				return false;
			if (IsActive())
			{
				if (VMManager::GetState() == VMState::Running)
					EndAtVSync("rollback_failed", TRANSLATE_NOOP("Netplay", "rollback failed at VSync {}"), frame);
				else
					End("stopped", TRANSLATE_NOOP("Netplay", "emulation stopped"));
			}
			return true;
		}
		if (!s_rollback || frame == 0)
			SetBothPads(s_applied_inputs[0], s_applied_inputs[1]);
		if (s_snapshots && !s_snapshots->ProveRestore(frame))
		{
			EndAtVSync("restore_failed", TRANSLATE_NOOP("Netplay", "snapshot restore failed at VSync {}"), frame);
			VMManager::SetPaused(true);
			return true;
		}
		if (s_digest_file)
			WriteDigest(frame);

		if (s_rollback)
		{
			if (!RunRollbackTrial(frame))
			{
				EndAtVSync("rollback_failed", TRANSLATE_NOOP("Netplay", "rollback trial failed at VSync {}"), frame);
				VMManager::SetPaused(true);
				return true;
			}
			// The core is at the returned event test of corrected frame n+1. Let
			// the outer dispatcher process commands once before the next trial.
			ReplayFrame();
			if (IsActive())
				eeFrameBoundary = FrameBoundary::Reached;
			return true;
		}

		SetBothPads(s_pending_inputs[0], s_pending_inputs[1]);
		s_applied_inputs = s_pending_inputs;

		// For the cache test: at frames the seed picks, the same ones every run. Capital parts are emptied by their
		// recompilers, inside frames.
		if (s_config.test_caches_seed && s_config.test_caches_parts.find_first_of("ebiv") != std::string::npos &&
			XXH3_64bits_withSeed(&frame, sizeof(frame), *s_config.test_caches_seed) % s_config.test_caches_odds == 0)
		{
			ClearTestCaches();
			if (s_config.test_caches_odds >= CACHE_CLEAR_LOGGED_ODDS)
				Console.WriteLnFmt("Netplay test: cleared the recompiler caches {} at frame {}.", s_config.test_caches_parts, frame);
		}
		return false;
	}

	bool IsMakingState()
	{
		return IsActive() && s_making_state;
	}

	bool IsMakingStateSession()
	{
		return s_configured.load(std::memory_order_acquire) && s_making_state;
	}

	bool IsLiveMatch()
	{
		return IsActive() && !s_replay && !s_making_state;
	}

	bool IsLiveMatchSession()
	{
		return s_configured.load(std::memory_order_acquire) && !s_replay_session.load(std::memory_order_acquire) && !s_making_state;
	}

	bool IsHost()
	{
		return s_config.host;
	}

	bool CanPause()
	{
		return !IsLiveMatch() && !WaitingRoom::IsClosing();
	}
} // namespace Netplay
