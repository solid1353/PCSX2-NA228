// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Recording/InputRecording.h"
#include "Recording/InputRecordingControls.h"
#include "Recording/InputRecordingFile.h"
#include "Recording/NetplayRecording.h"
#include "Recording/Utilities/InputRecordingLogger.h"
#include "DebugTools/Debug.h"
#include "Host.h"
#include "Netplay.h"
#include "NetplayFiles.h"
#include "NetplayMetrics.h"
#include "NetplayTrace.h"
#include "NetplayTiming.h"
#include "VMManager.h"
#include "CDVD/CDVD.h"
#include "Input/InputManager.h"
#include "GS/Renderers/Common/GSRenderer.h"

#include "common/Path.h"
#include "common/FileSystem.h"
#include "common/Console.h"

#include <gtest/gtest.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>
#include <tuple>
#include <vector>

namespace
{
	class CaptureResolutionRenderer final : public GSRenderer
	{
	public:
		void SetInternalResolution(const GSVector2i& size) { m_real_size = size; }

	protected:
		void Draw() override {}
		GSTexture* GetOutput(int, float&, int&) override { return nullptr; }
	};

	class InputRecordingResolutionTest : public testing::Test
	{
	protected:
		void TearDown() override { GSConfig = m_original_config; }

		const Pcsx2Config::GSOptions m_original_config = GSConfig;
		CaptureResolutionRenderer m_renderer;
	};

	class InputRecordingFileTest : public testing::Test
	{
	protected:
		void SetUp() override
		{
			m_directory = std::filesystem::current_path() /
			              ("input-recording-file-test-" +
							  std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
			ASSERT_TRUE(std::filesystem::create_directories(m_directory));
			m_path = (m_directory / "recording.p2m2").string();
		}

		void TearDown() override
		{
			std::error_code error;
			std::filesystem::remove_all(m_directory, error);
		}

		std::filesystem::path m_directory;
		std::string m_path;
	};
} // namespace

// Seed recording state directly so reset tests never boot or run a VM.
class InputRecordingResetTest : public InputRecordingFileTest
{
protected:
	void Prepare(InputRecording::Type type, bool replay = false, bool initial_load_complete = true)
	{
		const auto start_type = type == InputRecording::Type::POWER_ON       ? InputRecordingFile::StartType::PowerOn :
		                        type == InputRecording::Type::FROM_SAVESTATE ? InputRecordingFile::StartType::SaveState :
		                                                                       InputRecordingFile::StartType::None;
		ASSERT_TRUE(m_recording.m_file.openNew(m_path, start_type));
		m_recording.m_file.setAuthor("Test author");
		m_recording.m_file.setGameName("Test game");
		m_recording.m_file.setEmulatorVersion();
		ASSERT_TRUE(m_recording.m_file.writeHeader());
		for (u32 frame = 0; frame <= 8; frame++)
		{
			for (u8 port = 0; port < 2; port++)
				ASSERT_TRUE(m_recording.m_file.writePadData(frame, PadData(port, 0, std::array<u8, 18>{0xaa, 0xbb})));
		}
		m_recording.m_file.setTotalFrames(8);
		m_recording.m_file.incrementUndoCount();
		// Flush the updated counters through the normal sample writer.
		ASSERT_TRUE(m_recording.m_file.writePadData(8, PadData(1, 0, std::array<u8, 18>{0xaa, 0xbb})));
		const auto before = Snapshot();
		ASSERT_TRUE(before);
		m_before = before.value();
		m_recording.m_type = type;
		m_recording.m_is_active = true;
		m_recording.m_initial_load_complete = initial_load_complete;
		m_recording.m_frame_counter = 8;
		m_recording.m_frame_counter_stateless = 12;
		m_recording.m_starting_frame = type == InputRecording::Type::FROM_SAVESTATE ? 100 : 0;
		m_recording.m_watching_for_rerecords = true;
		m_recording.m_controls.setRecordModeEnabled(!replay);
		if (!replay)
			m_recording.m_controls.setRecordMode(false);
		if (replay)
		{
			ASSERT_TRUE(m_recording.m_file.close());
			ASSERT_TRUE(m_recording.m_file.openExisting(m_path));
		}
		EXPECT_EQ(m_recording.needsPowerOnRestart(), type == InputRecording::Type::POWER_ON && !replay && initial_load_complete);
	}

	bool Restart(bool boot_succeeds = true)
	{
		int stage = 0;
		const bool restarted = m_recording.restartPowerOnRecording(
			[&]() {
				EXPECT_EQ(stage++, 0);
				EXPECT_FALSE(m_recording.isActive());
				// Shutdown must not stop the recording, close the file, or queue a deferred close.
				EXPECT_EQ(m_recording.getData().getFilename(), m_path);
			},
			[&]() {
				EXPECT_EQ(stage++, 1);
				// CDVD reset must already see an active recording, including during boot initialization.
				EXPECT_TRUE(m_recording.isActive());
				EXPECT_FALSE(m_recording.needsPowerOnRestart());
				EXPECT_TRUE(m_recording.getControls().isRecording());
				EXPECT_EQ(m_recording.getFrameCounter(), 0u);
				EXPECT_EQ(m_recording.getFrameCounterStateless(), 0u);
				EXPECT_EQ(FileSize(), 570);
				return boot_succeeds;
			});
		EXPECT_EQ(stage, 2);
		return restarted;
	}

	void TearDown() override
	{
		m_recording.m_file.close();
		InputRecordingFileTest::TearDown();
	}

	bool IsWatchingForRerecords() const { return m_recording.m_watching_for_rerecords; }
	bool CloseFile() { return m_recording.m_file.close(); }
	s64 FileSize() const { return FileSystem::FSize64(m_recording.m_file.m_recordingFile); }
	std::optional<std::vector<u8>> Snapshot() const
	{
		// Use the writer's handle: Windows does not permit a second open here.
		return FileSystem::ReadBinaryFile(m_recording.m_file.m_recordingFile);
	}

	InputRecording m_recording;
	std::vector<u8> m_before;
};

TEST_F(InputRecordingResetTest, RestartDiscardsOldRunAndKeepsRecording)
{
	Prepare(InputRecording::Type::POWER_ON);
	ASSERT_FALSE(HasFatalFailure());
	ASSERT_TRUE(Restart());
	EXPECT_TRUE(m_recording.isActive());
	EXPECT_TRUE(m_recording.getControls().isRecording());
	EXPECT_EQ(m_recording.getFrameCounter(), 0u);
	EXPECT_EQ(m_recording.getFrameCounterStateless(), 0u);
	EXPECT_EQ(m_recording.getData().getTotalFrames(), 0u);
	EXPECT_EQ(m_recording.getData().getUndoCount(), 0u);
	EXPECT_FALSE(IsWatchingForRerecords());
	EXPECT_EQ(FileSize(), 570);
	const auto header = Snapshot();
	ASSERT_TRUE(header);
	ASSERT_EQ(header->size(), 570u);
	EXPECT_TRUE(std::equal(header->begin(), header->begin() + 561, m_before.begin()));
	EXPECT_EQ(header->at(569), 0);

	const std::array<u8, 18> new_input = {0xff, 0xff, 127, 127, 0, 255};
	for (u32 frame = 1; frame <= 2; frame++)
	{
		m_recording.incFrameCounter();
		for (int port = 0; port < 2; port++)
			m_recording.saveControllerData(PadData(port, 0, new_input), port, 0);
	}
	ASSERT_TRUE(CloseFile());
	EXPECT_EQ(FileSystem::GetPathFileSize(m_path.c_str()), 570 + 3 * 36);
	InputRecordingFile saved;
	ASSERT_TRUE(saved.openExisting(m_path));
	EXPECT_EQ(saved.getTotalFrames(), 2u);
	EXPECT_EQ(saved.getUndoCount(), 0u);
	for (u32 frame = 1; frame <= 2; frame++)
	{
		for (uint port = 0; port < 2; port++)
		{
			const auto pad = saved.readPadData(frame, port, 0);
			ASSERT_TRUE(pad);
			EXPECT_EQ(pad->ToArray(), new_input);
		}
	}
	EXPECT_FALSE(saved.readPadData(3, 0, 0));
}

TEST_F(InputRecordingResetTest, RepeatedRestartDropsEachPreviousRun)
{
	Prepare(InputRecording::Type::POWER_ON);
	ASSERT_FALSE(HasFatalFailure());
	for (int restart = 0; restart < 3; restart++)
	{
		ASSERT_TRUE(Restart());
		EXPECT_TRUE(m_recording.getControls().isRecording());
		EXPECT_EQ(m_recording.getFrameCounter(), 0u);
		EXPECT_EQ(m_recording.getFrameCounterStateless(), 0u);
		EXPECT_EQ(FileSize(), 570);
		m_recording.incFrameCounter();
		m_recording.saveControllerData(PadData(0, 0, std::array<u8, 18>{}), 0, 0);
	}
}

TEST_F(InputRecordingResetTest, FailedBootClosesRecording)
{
	Prepare(InputRecording::Type::POWER_ON);
	ASSERT_FALSE(HasFatalFailure());
	EXPECT_FALSE(Restart(false));
	EXPECT_FALSE(m_recording.isActive());
	EXPECT_FALSE(m_recording.needsPowerOnRestart());
	InputRecordingFile saved;
	ASSERT_TRUE(saved.openExisting(m_path));
	EXPECT_EQ(saved.getTotalFrames(), 0u);
	EXPECT_EQ(saved.getAuthor(), std::string("Test author"));
}

TEST_F(InputRecordingResetTest, RestartDropsDeferredCloseAndModeChangesFromPreviousRun)
{
	Prepare(InputRecording::Type::POWER_ON);
	ASSERT_FALSE(HasFatalFailure());
	m_recording.stop();
	m_recording.getControls().setReplayMode();
	ASSERT_TRUE(Restart());
	m_recording.processRecordQueue();
	m_recording.getControls().processControlQueue();
	EXPECT_TRUE(m_recording.isActive());
	EXPECT_TRUE(m_recording.getControls().isRecording());
}

TEST_F(InputRecordingResetTest, InactiveRecordingDoesNotRequestPowerOnRestart)
{
	EXPECT_FALSE(m_recording.needsPowerOnRestart());
}

TEST(InputRecordingRestart, RetainsLaunchParametersWithoutLoadingStateOrStartingAnotherSession)
{
	VMBootParameters launch;
	launch.filename = "launch.iso";
	launch.elf_override = "launch.elf";
	launch.source_type = CDVD_SourceType::Iso;
	launch.fast_boot = false;
	launch.fullscreen = true;
	launch.start_turbo = false;
	launch.start_unlimited = true;
	launch.start_unlimited_frame_count = 120;
	launch.unlimited_frame_fallback_mode = LimiterModeType::Turbo;
	launch.unlimited_on_reset = true;
	launch.disable_achievements_hardcore_mode = true;
	launch.save_state = "launch-state";
	launch.state_index = 3;
	launch.input_recording = "recording.p2m2";
	launch.create_input_recording = true;
	launch.input_recording_capture_directory = "captures";
	launch.input_recording_capture_mode = InputRecordingCaptureMode::Screenshots;
	launch.input_recording_capture_markers = {{1, 2}};
	launch.input_recording_video = "capture.mkv";
	launch.input_recording_video_frames = {{0, 9}};
	const VMBootParameters restart = VMManager::Internal::GetInputRecordingRestartParameters(launch);
	EXPECT_EQ(restart.filename, launch.filename);
	EXPECT_EQ(restart.elf_override, launch.elf_override);
	EXPECT_EQ(restart.source_type, launch.source_type);
	EXPECT_EQ(restart.fast_boot, launch.fast_boot);
	EXPECT_EQ(restart.fullscreen, launch.fullscreen);
	EXPECT_EQ(restart.start_turbo, launch.start_turbo);
	EXPECT_EQ(restart.start_unlimited, launch.start_unlimited);
	EXPECT_EQ(restart.start_unlimited_frame_count, launch.start_unlimited_frame_count);
	EXPECT_EQ(restart.unlimited_frame_fallback_mode, launch.unlimited_frame_fallback_mode);
	EXPECT_EQ(restart.unlimited_on_reset, launch.unlimited_on_reset);
	EXPECT_EQ(restart.disable_achievements_hardcore_mode, launch.disable_achievements_hardcore_mode);
	EXPECT_TRUE(restart.save_state.empty());
	EXPECT_FALSE(restart.state_index);
	EXPECT_TRUE(restart.input_recording.empty());
	EXPECT_FALSE(restart.create_input_recording);
	EXPECT_TRUE(restart.input_recording_capture_directory.empty());
	EXPECT_FALSE(restart.input_recording_capture_mode);
	EXPECT_TRUE(restart.input_recording_capture_markers.empty());
	EXPECT_TRUE(restart.input_recording_video.empty());
	EXPECT_FALSE(restart.input_recording_video_frames);
	EXPECT_EQ(launch.save_state, "launch-state");
	EXPECT_EQ(launch.input_recording, "recording.p2m2");
}

TEST_F(InputRecordingResetTest, PlaybackResetPreservesFileAndReplayMode)
{
	Prepare(InputRecording::Type::POWER_ON, true);
	ASSERT_FALSE(HasFatalFailure());
	m_recording.handleReset();
	m_recording.getControls().processControlQueue();
	EXPECT_TRUE(m_recording.getControls().isReplaying());
	EXPECT_EQ(m_recording.getFrameCounter(), 0u);
	EXPECT_EQ(m_recording.getData().getTotalFrames(), 8u);
	ASSERT_TRUE(CloseFile());
	EXPECT_EQ(FileSystem::ReadBinaryFile(m_path.c_str()).value(), m_before);
}

TEST_F(InputRecordingResetTest, InputOnlyResetPreservesSamplesAndCounters)
{
	Prepare(InputRecording::Type::NO_STATE);
	ASSERT_FALSE(HasFatalFailure());
	m_recording.handleReset();
	EXPECT_TRUE(m_recording.isInputOnly());
	EXPECT_TRUE(m_recording.getControls().isRecording());
	EXPECT_EQ(m_recording.getFrameCounter(), 8u);
	EXPECT_EQ(m_recording.getFrameCounterStateless(), 12u);
	ASSERT_TRUE(CloseFile());
	EXPECT_EQ(FileSystem::ReadBinaryFile(m_path.c_str()).value(), m_before);
}

TEST_F(InputRecordingResetTest, SavestateRecordingResetKeepsExistingReplayBehavior)
{
	Prepare(InputRecording::Type::FROM_SAVESTATE);
	ASSERT_FALSE(HasFatalFailure());
	m_recording.handleReset();
	m_recording.getControls().processControlQueue();
	EXPECT_TRUE(m_recording.getControls().isReplaying());
	EXPECT_EQ(m_recording.getFrameCounter(), 0u);
	ASSERT_TRUE(CloseFile());
	EXPECT_EQ(FileSystem::ReadBinaryFile(m_path.c_str()).value(), m_before);
}

TEST_F(InputRecordingResetTest, InitialBootResetDoesNotRestartTheRecording)
{
	Prepare(InputRecording::Type::POWER_ON, false, false);
	ASSERT_FALSE(HasFatalFailure());
	m_recording.handleReset();
	EXPECT_TRUE(m_recording.getControls().isRecording());
	EXPECT_EQ(m_recording.getFrameCounter(), 8u);
	ASSERT_TRUE(CloseFile());
	EXPECT_EQ(FileSystem::ReadBinaryFile(m_path.c_str()).value(), m_before);
}

// Exercise real logger/OSD delivery through its console sink without booting a VM.
class InputRecordingNotificationTest : public InputRecordingFileTest, public testing::WithParamInterface<bool>
{
protected:
	void SetUp() override
	{
		InputRecordingFileTest::SetUp();
		ASSERT_FALSE(g_InputRecording.isActive());
		m_osd_enabled = g_InputRecording.areOSDMessagesEnabled();
		m_console_enabled = ConsoleLogging.recordingConsole.Enabled;
		ConsoleLogging.recordingConsole.Enabled = true;
		s_messages.clear();
		Log::SetHostOutputLevel(LOGLEVEL_INFO, [](LOGLEVEL, ConsoleColors, std::string_view message) {
			s_messages.emplace_back(message);
		});
		g_InputRecording.setOSDMessagesEnabled(GetParam());
	}

	void TearDown() override
	{
		g_InputRecording.m_file.close();
		g_InputRecording.m_is_active = false;
		g_InputRecording.m_controls = {};
		g_InputRecording.m_recordingQueue = {};
		g_InputRecording.setOSDMessagesEnabled(m_osd_enabled);
		Host::ClearOSDMessages();
		Log::SetHostOutputLevel(LOGLEVEL_NONE, nullptr);
		ConsoleLogging.recordingConsole.Enabled = m_console_enabled;
		InputRecordingFileTest::TearDown();
	}

	void StartPowerOn()
	{
		ASSERT_TRUE(g_InputRecording.m_file.openNew(m_path, false));
		g_InputRecording.m_file.setEmulatorVersion();
		ASSERT_TRUE(g_InputRecording.m_file.writeHeader());
		g_InputRecording.m_type = InputRecording::Type::POWER_ON;
		g_InputRecording.m_is_active = true;
		g_InputRecording.m_initial_load_complete = true;
		g_InputRecording.m_controls.setRecordModeEnabled(true);
		g_InputRecording.m_controls.setRecordMode(false);
	}

	bool StartInputOnly(const std::string& path) { return g_InputRecording.createInputOnly(path); }
	void Close() { g_InputRecording.closeActiveFile(); }
	void CloseFileBeforeRestart() { g_InputRecording.m_file.close(); }

	void ExpectMessage(const std::string& message, bool osd) const
	{
		EXPECT_NE(std::ranges::find(s_messages, "[REC]: " + message), s_messages.end()) << message;
		EXPECT_EQ(std::ranges::find(s_messages, "OSD [input_rec_log]: " + message) != s_messages.end(), osd) << message;
	}

	inline static std::vector<std::string> s_messages;
	bool m_osd_enabled = true;
	bool m_console_enabled = false;
};

TEST_P(InputRecordingNotificationTest, RestartAndCloseKeepTheSessionNotificationPolicy)
{
	StartPowerOn();
	ASSERT_FALSE(HasFatalFailure());
	ExpectMessage("Record Mode Enabled", GetParam());
	for (int restart = 0; restart < 2; restart++)
	{
		ASSERT_TRUE(g_InputRecording.restartPowerOnRecording([]() {}, []() { return true; }));
		EXPECT_TRUE(g_InputRecording.isActive());
		EXPECT_EQ(g_InputRecording.areOSDMessagesEnabled(), GetParam());
	}
	ExpectMessage("Input recording restarted from power-on.", GetParam());
	// Mode changes can be deferred until after a frame, including after the file closes.
	g_InputRecording.getControls().setReplayMode();
	Close();
	g_InputRecording.getControls().processControlQueue();
	EXPECT_FALSE(g_InputRecording.isActive());
	ExpectMessage("Input recording stopped", GetParam());
	InputRec::log("Error after close", Host::OSD_ERROR_DURATION);
	ExpectMessage("Error after close", GetParam());
	if (!GetParam())
		EXPECT_FALSE(std::ranges::any_of(s_messages, [](const std::string& message) { return message.starts_with("OSD [input_rec_log]:"); }));
}

TEST_P(InputRecordingNotificationTest, FailedReplayKeepsStartupErrorsAndReadOnlyModeMessagesInConsole)
{
	InputRecordingFile file;
	ASSERT_TRUE(file.openNew(m_path, InputRecordingFile::StartType::None));
	ASSERT_TRUE(file.writeHeader());
	ASSERT_TRUE(file.close());
	EXPECT_FALSE(g_InputRecording.play(m_path));
	EXPECT_FALSE(g_InputRecording.isActive());
	ExpectMessage("This input recording has no starting state and cannot be replayed.", GetParam());
	g_InputRecording.getControls().toggleRecordMode();
	ExpectMessage("Input recording playback is read-only", GetParam());
}

TEST_P(InputRecordingNotificationTest, RestartFailureKeepsErrorsQuietAfterClosingLaunchSession)
{
	StartPowerOn();
	ASSERT_FALSE(HasFatalFailure());
	CloseFileBeforeRestart();
	bool boot_attempted = false;
	EXPECT_FALSE(g_InputRecording.restartPowerOnRecording([]() {}, [&]() {
		boot_attempted = true;
		return true; }));
	EXPECT_FALSE(boot_attempted);
	EXPECT_FALSE(g_InputRecording.isActive());
	ExpectMessage("Unable to stop input recording", GetParam());
	ExpectMessage("Failed to restart input recording; recording stopped.", GetParam());
}

TEST_P(InputRecordingNotificationTest, HotkeyRecordingRestoresNotificationsAfterLaunchSession)
{
	ASSERT_TRUE(StartInputOnly(m_path));
	EXPECT_TRUE(g_InputRecording.areOSDMessagesEnabled());
	ExpectMessage("Recording input", true);
	g_InputRecording.stop();
	EXPECT_FALSE(g_InputRecording.isActive());
	ExpectMessage("Saved input recording: recording.p2m2", true);
}

TEST_P(InputRecordingNotificationTest, FailedHotkeyStartRestoresErrorNotifications)
{
	ASSERT_TRUE(FileSystem::WriteStringToFile(m_path.c_str(), "not a directory"));
	EXPECT_FALSE(StartInputOnly(Path::Combine(m_path, "take.p2m2")));
	InputRec::log("Failed to start input recording.", Host::OSD_ERROR_DURATION);
	ExpectMessage("Failed to start input recording.", true);
}

INSTANTIATE_TEST_SUITE_P(SessionOSD, InputRecordingNotificationTest, testing::Bool());

TEST_F(InputRecordingResolutionTest, ReplayUsesInternalResolutionRegardlessOfDesktopCaptureSettings)
{
	for (const GSVector2i internal_size : {GSVector2i(2560, 2240), GSVector2i(1280, 896), GSVector2i(512, 448)})
	{
		m_renderer.SetInternalResolution(internal_size);
		for (const bool automatic : {false, true})
		{
			GSConfig.VideoCaptureAutoResolution = automatic;
			GSConfig.VideoCaptureWidth = 1920;
			GSConfig.VideoCaptureHeight = 1080;
			for (const GSVector2i requested_size : {GSVector2i(0, 0), GSVector2i(640, 480)})
			{
				const GSVector2i size = m_renderer.GetCaptureResolution(requested_size, true);
				EXPECT_EQ(size.x, internal_size.x);
				EXPECT_EQ(size.y, internal_size.y);
			}
		}
	}
}

TEST_F(InputRecordingResolutionTest, ReplayMatchesPineAutomaticResolution)
{
	m_renderer.SetInternalResolution(GSVector2i(2560, 2240));
	GSConfig.VideoCaptureAutoResolution = true;
	const GSVector2i pine_size = m_renderer.GetCaptureResolution(GSVector2i(0, 0), false);
	GSConfig.VideoCaptureAutoResolution = false;
	const GSVector2i replay_size = m_renderer.GetCaptureResolution(GSVector2i(0, 0), true);
	EXPECT_EQ(replay_size.x, pine_size.x);
	EXPECT_EQ(replay_size.y, pine_size.y);
	EXPECT_EQ(replay_size.x, 2560);
	EXPECT_EQ(replay_size.y, 2240);
}

TEST_F(InputRecordingResolutionTest, DesktopCaptureKeepsCustomAndExplicitResolutions)
{
	m_renderer.SetInternalResolution(GSVector2i(2560, 2240));
	GSConfig.VideoCaptureAutoResolution = false;
	GSConfig.VideoCaptureWidth = 1920;
	GSConfig.VideoCaptureHeight = 1080;
	const GSVector2i desktop_size = m_renderer.GetCaptureResolution(GSVector2i(0, 0), false);
	EXPECT_EQ(desktop_size.x, 1920);
	EXPECT_EQ(desktop_size.y, 1080);
	const GSVector2i explicit_size = m_renderer.GetCaptureResolution(GSVector2i(1280, 720), false);
	EXPECT_EQ(explicit_size.x, 1280);
	EXPECT_EQ(explicit_size.y, 720);
}

namespace
{
	// Hold the actual sync stream before its first checkpoint. Enqueue must work
	// independently of this lock, even when the writer has no room left.
	class SyncGate
	{
	public:
		explicit SyncGate(std::FILE* file) : m_file(file)
		{
#ifdef _WIN32
			_lock_file(m_file);
#else
			flockfile(m_file);
#endif
		}

		~SyncGate()
		{
#ifdef _WIN32
			_unlock_file(m_file);
#else
			funlockfile(m_file);
#endif
		}

	private:
		std::FILE* const m_file;
	};

	class NetplayRecordingTest : public InputRecordingFileTest
	{
	protected:
		using Inputs = NetplayRecording::Inputs;
		using Check = NetplayRecording::Check;

		std::unique_ptr<InputRecordingFile> OpenMovie()
		{
			auto movie = std::make_unique<InputRecordingFile>();
			if (!movie->openNew(m_path, true))
				return {};
			movie->setAuthor("Live players");
			movie->setGameName("Game identity");
			return movie;
		}

		static Inputs Pair(u32 frame)
		{
			Inputs pair;
			for (u32 port = 0; port < pair.size(); ++port)
				for (u32 i = 0; i < pair[port].size(); ++i)
					pair[port][i] = static_cast<u8>(frame * 37 + port * 109 + i);
			return pair;
		}

		void VerifyMovie(u32 frames)
		{
			ASSERT_EQ(FileSystem::GetPathFileSize(m_path.c_str()), 570 + 36 * frames);
			InputRecordingFile saved;
			ASSERT_TRUE(saved.openExisting(m_path));
			EXPECT_TRUE(saved.fromSaveState());
			EXPECT_STREQ(saved.getAuthor(), "Live players");
			EXPECT_STREQ(saved.getGameName(), "Game identity");
			ASSERT_EQ(saved.getTotalFrames(), frames);
			for (u32 f = 0; f < frames; ++f)
			{
				for (u32 port = 0; port < 2; ++port)
				{
					const auto data = saved.readPadData(f, port, 0);
					ASSERT_TRUE(data);
					EXPECT_EQ(data->ToArray(), Pair(f)[port]);
				}
			}
		}
	};
} // namespace

TEST_F(NetplayRecordingTest, BlockedCheckpointKeepsAdvancingAndDrainsCorrectedBatchAndTail)
{
	const std::string sync = m_path + ".sync";
	auto checks = FileSystem::OpenManagedCFile(sync.c_str(), "wb");
	auto* gate = checks.get();
	auto writer = std::make_unique<NetplayRecording>();
	ASSERT_TRUE(writer->Start(OpenMovie(), std::move(checks)));
	{
		SyncGate lock(gate);
		ASSERT_TRUE(writer->Enqueue(0, {}, Check{0, 0x123}));
		// 180 input pairs (about three seconds) while the writer cannot finish
		// the first batch. Reuse the producer's pad storage immediately.
		std::array<Inputs, 8> pairs;
		for (u32 f = 0; f < 180;)
		{
			const bool corrected = f == 116;
			const u32 count = corrected ? 8 : 1;
			for (u32 i = 0; i < count; ++i)
				pairs[i] = Pair(f + i);
			std::optional<Check> check;
			if (corrected)
				check = Check{120, 0xfedcba9876543210ULL};
			ASSERT_TRUE(writer->Enqueue(f, std::span(pairs).first(count), check));
			pairs = {};
			f += count;
		}
	}
	const auto report = writer->Stop();
	EXPECT_EQ(report.error, nullptr);
	EXPECT_FALSE(report.overflow);
	EXPECT_EQ(report.peak, 174u);
	EXPECT_EQ(report.frames, 180u);
	EXPECT_EQ(report.checks, 2u);
	VerifyMovie(180);
	EXPECT_EQ(FileSystem::ReadFileToString(sync.c_str()), "0 0000000000000123\n120 fedcba9876543210\n");
}

TEST_F(NetplayRecordingTest, FullQueueStopsAtTheLastWholeConfirmation)
{
	const std::string sync = m_path + ".sync";
	auto checks = FileSystem::OpenManagedCFile(sync.c_str(), "wb");
	auto* gate = checks.get();
	auto writer = std::make_unique<NetplayRecording>();
	ASSERT_TRUE(writer->Start(OpenMovie(), std::move(checks)));
	constexpr u32 frames = NetplayRecording::CAPACITY - 1;
	std::string expected = "0 0000000000000000\n";
	{
		SyncGate lock(gate);
		ASSERT_TRUE(writer->Enqueue(0, {}, Check{0, 0}));
		for (u32 f = 0; f < frames; ++f)
		{
			const Inputs pair = Pair(f);
			std::optional<Check> check;
			if ((f + 1) % 120 == 0)
			{
				check = Check{f + 1, 0xabc};
				expected += std::to_string(f + 1) + " 0000000000000abc\n";
			}
			ASSERT_TRUE(writer->Enqueue(f, {&pair, 1}, check));
		}
		const Inputs pair = Pair(frames);
		EXPECT_FALSE(writer->Enqueue(frames, {&pair, 1}, Check{frames + 1, 0xdef}));
	}
	const auto report = writer->Stop();
	EXPECT_TRUE(report.overflow);
	EXPECT_EQ(report.error, nullptr);
	EXPECT_EQ(report.frames, frames);
	EXPECT_EQ(report.peak, NetplayRecording::CAPACITY);
	VerifyMovie(frames);
	EXPECT_EQ(FileSystem::ReadFileToString(sync.c_str()), expected);
}

TEST_F(NetplayRecordingTest, SyncFailureDoesNotPublishTheLongerPrefixOnClose)
{
	const std::string sync = m_path + ".sync";
	ASSERT_TRUE(FileSystem::WriteStringToFile(sync.c_str(), ""));
	auto writer = std::make_unique<NetplayRecording>();
	ASSERT_TRUE(writer->Start(OpenMovie(), FileSystem::OpenManagedCFile(sync.c_str(), "rb")));
	const Inputs pair = Pair(0);
	ASSERT_TRUE(writer->Enqueue(0, {&pair, 1}, Check{1, 42}));
	const auto result = writer->Stop();
	EXPECT_STREQ(result.error, "sync write or flush");
	EXPECT_EQ(result.frames, 0u);
	EXPECT_EQ(result.checks, 0u);
	InputRecordingFile saved;
	ASSERT_TRUE(saved.openExisting(m_path));
	EXPECT_EQ(saved.getTotalFrames(), 0u);
	EXPECT_EQ(FileSystem::GetPathFileSize(sync.c_str()), 0);
}

TEST_F(NetplayRecordingTest, RejectsPartialPairsAndHeaderBeyondWrittenData)
{
	auto movie = OpenMovie();
	ASSERT_TRUE(movie && movie->writeHeader());
	const Inputs pair = Pair(0);
	const auto data = std::as_bytes(std::span(pair));
	EXPECT_FALSE(movie->appendFrames(data.first(18)));
	ASSERT_TRUE(movie->appendFrames(data));
	ASSERT_TRUE(movie->flush());
	ASSERT_TRUE(movie->commitFrameCount(1));
	EXPECT_FALSE(movie->commitFrameCount(2));
	ASSERT_TRUE(movie->close());
	VerifyMovie(1);
}

TEST(NetplayRoomTiming, AcceptsOnlyCompleteInRangePairs)
{
	EXPECT_EQ(Netplay::LiveTiming{}.delay, 0u);
	EXPECT_EQ(Netplay::LiveTiming{}.cap, 5u);
	for (u32 delay = 0; delay <= 8; ++delay)
	{
		for (u32 cap = 1; cap <= 8; ++cap)
		{
			const auto timing = Netplay::LiveTiming::ParseRoomTiming(std::to_string(delay) + "," + std::to_string(cap));
			ASSERT_TRUE(timing);
			EXPECT_EQ(timing->delay, delay);
			EXPECT_EQ(timing->cap, cap);
		}
	}
	for (const auto invalid : {"", "5", "2,", ",5", "-1,5", "2,0", "9,1", "8,9", "2,50", "2.5", "2,5,3", "2, 5", "2,5x"})
		EXPECT_FALSE(Netplay::LiveTiming::ParseRoomTiming(invalid)) << invalid;
}

TEST(NetplayRoomTiming, UsesRoundedOneWayFramesAndReservesOneRollbackFrame)
{
	for (const auto& [ping, delay] : std::array<std::pair<u32, u32>, 12>{{
			 {0, 0}, {50, 0}, {100, 0}, {133, 0}, {134, 1}, {150, 1},
			 {200, 2}, {250, 4}, {300, 5}, {367, 7}, {368, 8}, {0xffffffffu, 8}}})
	{
		Netplay::LiveTiming timing;
		const u64 start = timing.SelectStart(ping);
		EXPECT_EQ(timing.delay, delay) << ping;
		EXPECT_EQ(start, (u64(ping) << 32) | delay);
	}
}

TEST(NetplayRoomTiming, AppliesMinimumAndCapBeforeAgreement)
{
	Netplay::LiveTiming host{0, 8};
	Netplay::LiveTiming guest{1, 8};
	const auto value = host.SelectStart(300);
	EXPECT_EQ(host.delay, 2u);
	EXPECT_EQ(value, (u64(300) << 32) | (8u << 8) | 2u);
	EXPECT_EQ(guest.SelectStart(static_cast<u32>(value >> 32)), value);

	Netplay::LiveTiming higher{3, 8};
	EXPECT_NE(higher.SelectStart(300), value);
	EXPECT_EQ(higher.delay, 3u);
	Netplay::LiveTiming other_cap{0, 1};
	EXPECT_NE(other_cap.SelectStart(300), value);
	EXPECT_EQ(other_cap.delay, 8u);
	Netplay::LiveTiming smallest{0, 1};
	smallest.SelectStart(1);
	EXPECT_EQ(smallest.delay, 1u);
}

TEST(NetplayRoomTiming, DevelopmentOverridesStayFixed)
{
	auto timing = Netplay::LiveTiming::Development();
	timing.cap = 1;
	timing.SelectStart(300);
	EXPECT_EQ(timing.delay, 2u);
	timing.delay = 0;
	EXPECT_EQ(timing.SelectStart(300), (u64(300) << 32) | (1u << 8));
}

TEST(NetplayMatchMetrics, MeasuresOnlyUniqueLiveProbesAndUsesArrivalOrderForJitter)
{
	Netplay::MatchMetrics metrics;
	metrics.Pong(7, 400); // lobby
	EXPECT_NE(metrics.Serialize("stopped").find("\"ping_samples\":0,\"ping_median_ms\":null,\"ping_peak_ms\":null,\"jitter_ms\":null"), std::string::npos);
	metrics.Ping(10);
	metrics.Ping(20);
	metrics.Pong(20, 20);
	metrics.Pong(20, 500); // duplicate
	EXPECT_NE(metrics.Serialize("stopped").find("\"ping_samples\":1,\"ping_median_ms\":20.000,\"ping_peak_ms\":20.000,\"jitter_ms\":null"), std::string::npos);
	metrics.Pong(10, 4); // late
	metrics.Ping(30);
	metrics.Pong(30, 8);
	EXPECT_NE(metrics.Serialize("stopped").find("\"ping_median_ms\":8.000"), std::string::npos);
	metrics.Ping(40);
	metrics.Pong(40, 2);
	const auto json = metrics.Serialize("stopped");
	EXPECT_NE(json.find("\"ping_samples\":4,\"ping_median_ms\":6.000,\"ping_peak_ms\":20.000,\"jitter_ms\":8.667"), std::string::npos);
}

TEST(NetplayMatchMetrics, OmitsUnknownModelsAndNeverCopiesUntrustedStatusText)
{
	Netplay::MatchMetrics metrics;
	metrics.cpu = "Intel(R) Core(TM) i9-14900K @ 3.20GHz";
	metrics.gpu = "NVIDIA GeForce RTX 5090/PCIe/SSE2";
	const auto good = metrics.Serialize("out_of_sync");
	EXPECT_NE(good.find("\"cpu\":\"Intel(R) Core(TM) i9-14900K\""), std::string::npos);
	EXPECT_NE(good.find("\"gpu\":\"NVIDIA GeForce RTX 5090\""), std::string::npos);
	EXPECT_NE(good.find("\"end_reason\":\"out_of_sync\""), std::string::npos);
	metrics.cpu = "Apple M3 Max (Rosetta)";
	metrics.gpu = "Apple M3 Max";
	EXPECT_NE(metrics.Serialize("connection_broke").find("\"cpu\":\"Apple M3 Max\",\"gpu\":\"Apple M3 Max\""), std::string::npos);
	for (const auto bad : {"Unknown", "NVIDIA serial 12345678", "Intel 192.0.2.1", "AMD C:\\Users\\example", "Apple M2\nsecond line", "AMD \"model\""})
	{
		metrics.cpu = metrics.gpu = bad;
		const auto json = metrics.Serialize("untrusted text");
		EXPECT_EQ(json.find("\"cpu\":"), std::string::npos);
		EXPECT_EQ(json.find("\"gpu\":"), std::string::npos);
		EXPECT_NE(json.find("\"end_reason\":\"other\""), std::string::npos);
		EXPECT_EQ(json.find("untrusted"), std::string::npos);
	}
}

TEST_F(InputRecordingFileTest, PublishesWholeMatchMetricsBesideTheRecording)
{
	Netplay::MatchMetrics metrics;
	metrics.host = true;
	metrics.timing = {0, 8};
	metrics.frames = 124;
	metrics.confirmed = 120;
	metrics.checks = 2;
	metrics.matched = 1;
	metrics.depth_counts[0] = 4;
	metrics.depth_counts[7] = 2;
	metrics.resimulated = 20;
	metrics.relayed = true;
	metrics.renderer = GSRendererType::DX12;
	metrics.resolution_scale = 3.5f;
	const std::string path = m_path + ".metrics.json";
	const std::string temporary = path + ".tmp";
	ASSERT_TRUE(metrics.Write(m_path, "stopped_responding"));
	const auto json = FileSystem::ReadFileToString(path.c_str());
	ASSERT_TRUE(json);
	EXPECT_EQ(*json, metrics.Serialize("stopped_responding"));
	EXPECT_NE(json->find("\"version\":1,\"host\":true,\"delay\":0,\"cap\":8"), std::string::npos);
	EXPECT_NE(json->find("\"depth_counts\":[4,0,0,0,0,0,0,2],\"resimulated\":20"), std::string::npos);
	EXPECT_NE(json->find("\"route\":\"relay\",\"end_reason\":\"stopped_responding\",\"renderer\":\"d3d12\",\"resolution_scale\":3.5"), std::string::npos);
	EXPECT_FALSE(FileSystem::FileExists(temporary.c_str()));
	ASSERT_TRUE(FileSystem::WriteStringToFile(temporary.c_str(), "busy"));
	EXPECT_FALSE(metrics.Write(m_path, "left"));
	EXPECT_EQ(FileSystem::ReadFileToString(path.c_str()), json);
	EXPECT_EQ(FileSystem::ReadFileToString(temporary.c_str()), "busy");
}

TEST_F(InputRecordingFileTest, MatchFolderSeparatesPooledStateAndDiagnostics)
{
	const std::string inputs = (m_directory / "inputs.p2m2").string();
	const Netplay::MatchFiles files{inputs};
	ASSERT_TRUE(files.Pooled());
	EXPECT_TRUE(files.State().empty());
	EXPECT_EQ(files.Checks(), (m_directory / "checks.sync").string());
	EXPECT_EQ(Netplay::MatchFiles{m_path}.State(), m_path + "_SaveState.p2s");
	EXPECT_EQ(Netplay::MatchFiles{m_path}.Checks(), m_path + ".sync");

	const auto diagnostics = m_directory / "diagnostics";
	ASSERT_TRUE(std::filesystem::create_directory(diagnostics));
	NetplayTiming::Start(inputs, true, 0, 5);
	NetplayTiming::Send(0, 0, 0, true);
	NetplayTiming::Stop();
	EXPECT_TRUE(std::filesystem::exists(diagnostics / "timing.bin"));

	Netplay::MatchMetrics metrics;
	metrics.last_matched_frame = 0;
	metrics.first_failed_check = Netplay::FailedCheck{60, 1, 2, {123, 456}, {0, 0xffffffffffffffffULL}};
	for (const auto bytes : {100, 200, 125})
		metrics.graphics_bytes.Add(bytes);
	ASSERT_TRUE(metrics.Write(inputs, "out_of_sync"));
	const auto json = FileSystem::ReadFileToString((diagnostics / "metrics.json").string().c_str());
	ASSERT_TRUE(json);
	EXPECT_NE(json->find("\"last_matched_frame\":0"), std::string::npos);
	EXPECT_NE(json->find("\"graphics_bytes\":{\"start\":100,\"peak\":200,\"end\":125}"), std::string::npos);
	EXPECT_NE(json->find("\"first_failed_check\":{\"frame\":60,\"local\":\"0000000000000001\",\"remote\":\"0000000000000002\","
		"\"ee_cycle\":123,\"iop_cycle\":456,\"blocks\":[\"0000000000000000\",\"ffffffffffffffff\"]}"), std::string::npos);
}

TEST_F(InputRecordingFileTest, NetworkTraceDrainsBothProducersAndPreservesPacketRanges)
{
	namespace trace = Netplay::Trace;
	const auto path = (m_directory / "network.bin").string();
	trace::Start(path);
	trace::Event(trace::Kind::Route, 2);
	trace::Frame(37);
	const auto emit_rows = [](trace::Kind kind) {
		for (u32 i = 0; i < 1000; ++i)
			trace::Event(kind, i, 42, 3, 41);
	};
	std::thread receiver(emit_rows, trace::Kind::InputReceived);
	emit_rows(trace::Kind::InputSent);
	receiver.join();
	trace::Stop();
	const auto data = FileSystem::ReadBinaryFile(path.c_str());
	ASSERT_TRUE(data && data->size() >= 32 * 2002);
	ASSERT_EQ(data->size() % 32, 0u);
	EXPECT_EQ(std::memcmp(data->data(), "NA228NET", 8), 0);
	auto word = [&](size_t row, size_t index) {
		u32 value;
		std::memcpy(&value, data->data() + row * 32 + index * 4, sizeof(value));
		return value;
	};
	EXPECT_EQ(word(0, 6) | word(0, 7), 0u);
	EXPECT_EQ(word(1, 2), ~0u);
	EXPECT_EQ(word(1, 3), 6u);
	EXPECT_EQ(word(1, 4), 2u);
	std::array<u32, 2> counts{};
	for (size_t row = 2; row < data->size() / 32; ++row)
	{
		EXPECT_EQ(word(row, 2), 37u);
		const u32 kind = word(row, 3);
		if (kind == 18)
			continue;
		ASSERT_TRUE(kind == 1 || kind == 2);
		EXPECT_EQ(word(row, 4), counts[kind - 1]++);
		EXPECT_EQ(word(row, 5), 42u);
		EXPECT_EQ(word(row, 6), 3u);
		EXPECT_EQ(word(row, 7), 41u);
	}
	EXPECT_EQ(counts[0], 1000u);
	EXPECT_EQ(counts[1], 1000u);
}

TEST_F(InputRecordingFileTest, NetworkTraceGroupsControllerCallsAndCorrectionCosts)
{
	namespace trace = Netplay::Trace;
	using Timer = Common::Timer;
	const auto path = (m_directory / "network.bin").string();
	EXPECT_FALSE(trace::Enabled());
	EXPECT_EQ(trace::QueueDeviceChange(), 0u);
	trace::Start(path);
	EXPECT_TRUE(trace::Enabled());
	trace::Frame(37);
	trace::DequeueDeviceChange(0);
	trace::DequeueDeviceChange(trace::QueueDeviceChange());
	const auto ms = Timer::ConvertMillisecondsToValue(1);
	trace::ControllerCalls events;
	events.Report(trace::ControllerPhase::Dispatch);
	events.Add(ms);
	events.Add(2 * ms);
	events.Report(trace::ControllerPhase::PollEvent);
	trace::ControllerCalls empty;
	empty.Add(0);
	empty.Report(trace::ControllerPhase::ReloadPollEmpty);
	trace::Correction(32, 3, {10 * ms, 20 * ms, ms, 2 * ms, 3 * ms, 4 * ms, 5 * ms, 6 * ms});
	trace::Stop();
	EXPECT_FALSE(trace::Enabled());

	const auto data = FileSystem::ReadBinaryFile(path.c_str());
	ASSERT_TRUE(data && data->size() >= 32 * 9);
	ASSERT_EQ(data->size() % 32, 0u);
	// Kind, phase or first frame, count or depth, and the two microsecond fields.
	constexpr u32 expected[][5] = {
		{21, 1, 1, 0, 0}, {21, 2, 1, 0, 0}, {21, 6, 2, 3000, 2000}, {21, 9, 1, 0, 0},
		{10, 32, 3, 10000, 20000}, {22, 32, 3, 1000, 2000}, {23, 32, 3, 3000, 4000}, {24, 32, 3, 5000, 6000}};
	size_t index = 0;
	u64 correction_tick = 0;
	for (size_t offset = 32; offset < data->size(); offset += 32)
	{
		std::array<u32, 8> row;
		std::memcpy(row.data(), data->data() + offset, 32);
		if (row[3] == 18)
			continue;
		ASSERT_LT(index, std::size(expected));
		SCOPED_TRACE(index);
		const u64 tick = row[0] | (u64(row[1]) << 32);
		if (row[3] == 10)
			correction_tick = tick;
		if (row[3] >= 22)
			EXPECT_EQ(tick, correction_tick);
		EXPECT_EQ(row[2], 37u);
		for (size_t i = 0; i < 3; ++i)
			EXPECT_EQ(row[i + 3], expected[index][i]);
		if (index == 1) // Actual queue latency varies.
			EXPECT_EQ(row[6], row[7]);
		else
		{
			EXPECT_NEAR(row[6], expected[index][3], 1);
			EXPECT_NEAR(row[7], expected[index][4], 1);
		}
		++index;
	}
	EXPECT_EQ(index, std::size(expected));
}

TEST_F(InputRecordingFileTest, TimingSidecarAccountsForNestedWorkAcrossSends)
{
	namespace timing = NetplayTiming;
	timing::Start(m_path, true, 2, 5);
	timing::Sample();
	timing::Send(0, 2, 0, true);
	timing::WaitBegin();
	{
		const timing::Scope wait(timing::CPU::Remote);
	}
	timing::WaitEnd();
	timing::ExecuteBegin(0);
	u32 flags[4] = {5};
	u32 clock[2] = {};
	timing::QueueVSync(flags + 1, clock);
	timing::ExecuteEnd();
	std::thread graphics([&] {
		timing::BeginVSync(flags, clock);
		timing::BeginPresent();
		{
			const timing::Scope shader(timing::GS::Shader);
		}
		timing::EndPresent(false);
		timing::EndVSync();
	});
	graphics.join();
	{
		const timing::Scope rollback(timing::CPU::Rollback);
		timing::CorrectionBegin();
		timing::Sample();
		timing::Send(1, 3, 0, true);
		timing::CorrectionEnd(1);
	}
	timing::Stop();
	ASSERT_EQ(timing::cpu_phase, timing::CPU::Disabled);

	const auto file = FileSystem::ReadBinaryFile((m_path + ".timing").c_str());
	ASSERT_TRUE(file && file->size() > 96);
	auto read = [](const u8* ptr, auto value) {
		std::memcpy(&value, ptr, sizeof(value));
		return value;
	};
	const u8* header = file->data();
	EXPECT_EQ(std::memcmp(header, "NA228TIM", 8), 0);
	EXPECT_EQ(read(header + 28, u32{}), 0x80000005u);
	EXPECT_GT(read(header + 32, u64{}), 0u);
	EXPECT_GE(read(header + 48, u64{}), read(header + 40, u64{}));
	EXPECT_EQ(read(header + 56, u64{}), 2u);
	EXPECT_EQ(read(header + 64, u64{}), 1u);
	for (int offset : {72, 80, 88})
		EXPECT_EQ(read(header + offset, u64{}), 0u);

	std::array<u8, 2 * 208 + 112> raw{};
	ASSERT_EQ(ZSTD_decompress(raw.data(), raw.size(), header + 96, file->size() - 96), raw.size());
	u32 ticks = 0, graphics_rows = 0;
	for (size_t pos = 0; pos < raw.size();)
	{
		const u8* row = raw.data() + pos;
		if (read(row, u32{}) == 1)
		{
			ASSERT_LE(pos + 208, raw.size());
			EXPECT_EQ(read(row + 4, u32{}), ticks);
			EXPECT_EQ(read(row + 8, u32{}), ticks ? 7u : 10u);
			EXPECT_EQ(read(row + 20, u32{}), ticks);
			EXPECT_EQ(read(row + 24, u32{}), ticks);
			u64 sum = 0;
			for (int offset = 104; offset < 208; offset += 8)
				sum += read(row + offset, u64{});
			EXPECT_EQ(sum, read(row + 40, u64{}) - read(row + 32, u64{}));
			ticks++;
			pos += 208;
		}
		else
		{
			ASSERT_LE(pos + 112, raw.size());
			ASSERT_EQ(read(row, u32{}), 2u);
			EXPECT_EQ(read(row + 4, u32{}), 1u);
			EXPECT_EQ(read(row + 16, u32{}), 5u | 16u | 64u);
			EXPECT_EQ(read(row + 24, u32{}), 1u);
			graphics_rows++;
			pos += 112;
		}
	}
	EXPECT_EQ(ticks, 2u);
	EXPECT_EQ(graphics_rows, 1u);
}

TEST_F(InputRecordingFileTest, AllowsConcurrentReadOnlyPlayback)
{
	const PadData pad_data(0, 0, std::array<u8, 18>{});
	{
		InputRecordingFile recording;
		ASSERT_TRUE(recording.openNew(m_path, false));
		ASSERT_TRUE(recording.writeHeader());
		ASSERT_TRUE(recording.writePadData(0, pad_data));
	}

	InputRecordingFile first_playback;
	InputRecordingFile second_playback;
	ASSERT_TRUE(first_playback.openExisting(m_path));
	EXPECT_TRUE(second_playback.openExisting(m_path));
	EXPECT_FALSE(first_playback.writePadData(0, pad_data));
}

TEST_F(InputRecordingFileTest, EveryRecordingOriginCreatesMissingParentDirectories)
{
	for (const auto type : {InputRecordingFile::StartType::PowerOn, InputRecordingFile::StartType::SaveState,
			 InputRecordingFile::StartType::None})
	{
		const auto directory = m_directory / std::to_string(static_cast<u8>(type)) / "nested";
		const std::string filename = (directory / "take.p2m2").string();
		EXPECT_FALSE(std::filesystem::exists(directory));
		InputRecordingFile recording;
		ASSERT_TRUE(recording.openNew(filename, type));
		ASSERT_TRUE(recording.writeHeader());
		ASSERT_TRUE(recording.close());
		EXPECT_TRUE(std::filesystem::is_regular_file(filename));
	}
}

TEST_F(InputRecordingFileTest, DirectoryCreationFailureDoesNotOpenARecording)
{
	ASSERT_TRUE(FileSystem::WriteStringToFile(m_path.c_str(), "not a directory"));
	InputRecordingFile recording;
	EXPECT_FALSE(recording.openNew(Path::Combine(m_path, "take.p2m2"), false));
	EXPECT_TRUE(recording.getFilename().empty());
	EXPECT_EQ(FileSystem::ReadFileToString(m_path.c_str()).value(), "not a directory");
}

TEST(InputRecordingControls, PreventsRecordModeForReadOnlyPlayback)
{
	InputRecordingControls controls;
	controls.setRecordModeEnabled(false);
	controls.setRecordMode(false);
	EXPECT_TRUE(controls.isReplaying());

	controls.setRecordModeEnabled(true);
	controls.setRecordMode(false);
	EXPECT_TRUE(controls.isRecording());
}

TEST(InputRecordingHotkey, IsListedInSystemWithoutADefaultBinding)
{
	const HotkeyInfo* hotkey = InputManager::GetHotkeyInfo("ToggleInputRecording");
	ASSERT_NE(hotkey, nullptr);
	EXPECT_STREQ(hotkey->display_name, "Toggle Input Recording");
	EXPECT_STREQ(hotkey->category, "System");
	EXPECT_EQ(hotkey->default_binding, nullptr);
	EXPECT_NE(hotkey->handler, nullptr);
}

TEST_F(InputRecordingFileTest, NoStateFormatStoresRawPadsAndAnExplicitOrigin)
{
	const std::array<u8, 18> first = {0xff, 0xbf, 0, 255, 64, 192, 0, 0, 0, 0, 0, 0, 255};
	const std::array<u8, 18> second = {0xff, 0xff, 127, 127, 127, 127};
	InputRecordingFile recording;
	ASSERT_TRUE(recording.openNew(m_path, InputRecordingFile::StartType::None));
	ASSERT_TRUE(recording.writeHeader());
	ASSERT_TRUE(recording.writePadData(0, PadData(0, 0, first)));
	ASSERT_TRUE(recording.writePadData(0, PadData(1, 0, second)));
	ASSERT_TRUE(recording.writePadData(1, PadData(0, 0, second)));
	ASSERT_TRUE(recording.writePadData(1, PadData(1, 0, first)));
	recording.setTotalFrames(2);
	ASSERT_TRUE(recording.close());

	const auto bytes = FileSystem::ReadBinaryFile(m_path.c_str());
	ASSERT_TRUE(bytes);
	ASSERT_EQ(bytes->size(), 570u + 2u * 36u);
	EXPECT_EQ((*bytes)[0], 2); // Version 2.
	EXPECT_EQ((*bytes)[561], 2); // Little-endian sample count.
	EXPECT_EQ((*bytes)[562], 0);
	EXPECT_EQ((*bytes)[565], 0); // Undo count.
	EXPECT_EQ((*bytes)[569], 2); // No starting state.
	EXPECT_FALSE(std::filesystem::exists(m_path + "_SaveState"));

	ASSERT_TRUE(recording.openExisting(m_path));
	EXPECT_FALSE(recording.hasStartingState());
	EXPECT_FALSE(recording.fromSaveState());
	EXPECT_EQ(recording.getTotalFrames(), 2);
	const auto port0 = recording.readPadData(0, 0, 0);
	const auto port1 = recording.readPadData(1, 1, 0);
	ASSERT_TRUE(port0);
	ASSERT_TRUE(port1);
	EXPECT_EQ(port0->ToArray(), first);
	EXPECT_EQ(port1->ToArray(), first);
	EXPECT_FALSE(recording.readPadData(2, 0, 0));
	EXPECT_FALSE(recording.readPadData(0, 2, 0));
	EXPECT_FALSE(recording.readPadData(0, 0, 1));
}

TEST_F(InputRecordingFileTest, RefusesNoStateReplayBeforeResetOrSavestateLoading)
{
	InputRecordingFile recording;
	ASSERT_TRUE(recording.openNew(m_path, InputRecordingFile::StartType::None));
	ASSERT_TRUE(recording.writeHeader());
	ASSERT_TRUE(recording.close());
	for (bool capture_markers : {false, true})
	{
		InputRecording playback;
		EXPECT_FALSE(playback.play(m_path, capture_markers));
		EXPECT_FALSE(playback.isActive());
		EXPECT_FALSE(playback.isCapturingVideo());
	}
	InputRecording playback;
	EXPECT_FALSE(playback.play(m_path, false, {}, InputRecordingCaptureMode::Full, {}, "capture.mkv", InputRecordingVideoFrameRange{0, 0}));
	EXPECT_FALSE(playback.isActive());
}

TEST_F(InputRecordingFileTest, PreservesVersionOnePowerOnAndSavestateMarkers)
{
	for (bool from_state : {false, true})
	{
		InputRecordingFile recording;
		ASSERT_TRUE(recording.openNew(m_path, from_state));
		ASSERT_TRUE(recording.writeHeader());
		ASSERT_TRUE(recording.close());
		const auto bytes = FileSystem::ReadBinaryFile(m_path.c_str());
		ASSERT_TRUE(bytes);
		ASSERT_EQ(bytes->size(), 570u);
		EXPECT_EQ((*bytes)[0], 1);
		EXPECT_EQ((*bytes)[569], from_state ? 1 : 0);
		ASSERT_TRUE(recording.openExisting(m_path));
		EXPECT_TRUE(recording.hasStartingState());
		EXPECT_EQ(recording.fromSaveState(), from_state);
	}
}

TEST_F(InputRecordingFileTest, RejectsUnknownOriginMarkersAndTruncatedSamples)
{
	InputRecordingFile recording;
	ASSERT_TRUE(recording.openNew(m_path, InputRecordingFile::StartType::None));
	ASSERT_TRUE(recording.writeHeader());
	ASSERT_TRUE(recording.close());
	auto bytes = FileSystem::ReadBinaryFile(m_path.c_str());
	ASSERT_TRUE(bytes);
	(*bytes)[569] = 3;
	ASSERT_TRUE(FileSystem::WriteBinaryFile(m_path.c_str(), bytes->data(), bytes->size()));
	EXPECT_FALSE(recording.openExisting(m_path));
	(*bytes)[569] = 2;
	(*bytes)[0] = 1; // The old boolean must never be interpreted as a no-state marker.
	ASSERT_TRUE(FileSystem::WriteBinaryFile(m_path.c_str(), bytes->data(), bytes->size()));
	EXPECT_FALSE(recording.openExisting(m_path));
	(*bytes)[0] = 2;
	bytes->push_back(0xff); // One byte cannot constitute an 18-byte pad sample.
	ASSERT_TRUE(FileSystem::WriteBinaryFile(m_path.c_str(), bytes->data(), bytes->size()));
	ASSERT_TRUE(recording.openExisting(m_path));
	EXPECT_FALSE(recording.readPadData(0, 0, 0));
}

TEST_F(InputRecordingFileTest, RejectsInvalidVideoCaptureBeforeStartingVM)
{
	InputRecordingFile recording;
	ASSERT_TRUE(recording.openNew(m_path, false));
	ASSERT_TRUE(recording.writeHeader());
	recording.setTotalFrames(10);
	ASSERT_TRUE(recording.close());

	for (const auto& [path, frames] : {
			 std::tuple{"capture.mkv", std::optional<InputRecordingVideoFrameRange>{}},
			 std::tuple{"", std::optional<InputRecordingVideoFrameRange>{{0, 0}}},
			 std::tuple{"capture.mp4", std::optional<InputRecordingVideoFrameRange>{{0, 0}}},
			 std::tuple{"capture.mkv", std::optional<InputRecordingVideoFrameRange>{{0, 11}}},
			 std::tuple{"capture.mkv", std::optional<InputRecordingVideoFrameRange>{{5, 4}}}})
	{
		InputRecording playback;
		EXPECT_FALSE(playback.play(m_path, false, {}, InputRecordingCaptureMode::Full, {}, path, frames));
		EXPECT_FALSE(playback.isActive());
		EXPECT_FALSE(playback.isCapturingVideo());
		EXPECT_FALSE(playback.didVideoCaptureComplete());
	}
}

TEST_F(InputRecordingFileTest, RejectsSavestateVideoCaptureBeforeStartingVM)
{
	InputRecordingFile recording;
	ASSERT_TRUE(recording.openNew(m_path, true));
	ASSERT_TRUE(recording.writeHeader());
	ASSERT_TRUE(recording.close());

	InputRecording playback;
	EXPECT_FALSE(playback.play(m_path, false, {}, InputRecordingCaptureMode::Full, {}, "capture.mkv",
		InputRecordingVideoFrameRange{0, 0}));
	EXPECT_FALSE(playback.isActive());
	EXPECT_FALSE(playback.didVideoCaptureComplete());
}

TEST(InputRecordingCapture, ParsesSupportedModes)
{
	const std::optional<InputRecordingCaptureMode> full = ParseInputRecordingCaptureMode("full");
	const std::optional<InputRecordingCaptureMode> screenshots = ParseInputRecordingCaptureMode("screenshots");
	const std::optional<InputRecordingCaptureMode> savestates = ParseInputRecordingCaptureMode("savestates");
	ASSERT_TRUE(full.has_value());
	ASSERT_TRUE(screenshots.has_value());
	ASSERT_TRUE(savestates.has_value());
	EXPECT_EQ(full.value(), InputRecordingCaptureMode::Full);
	EXPECT_EQ(screenshots.value(), InputRecordingCaptureMode::Screenshots);
	EXPECT_EQ(savestates.value(), InputRecordingCaptureMode::Savestates);
	EXPECT_FALSE(ParseInputRecordingCaptureMode("invalid").has_value());
}

TEST(InputRecordingCapture, ParsesAndNormalizesMarkerSelection)
{
	const std::optional<InputRecordingCaptureMarkerRanges> markers =
		ParseInputRecordingCaptureMarkers("9,2-5,1,4-7");
	ASSERT_TRUE(markers.has_value());
	ASSERT_EQ(markers->size(), 2u);
	EXPECT_EQ(markers->at(0).first, 1u);
	EXPECT_EQ(markers->at(0).last, 7u);
	EXPECT_EQ(markers->at(1).first, 9u);
	EXPECT_EQ(markers->at(1).last, 9u);
}

TEST(InputRecordingCapture, ParsesInclusiveVideoFrameCounters)
{
	for (const auto [text, first, last] : {
			 std::tuple{"0-0", 0u, 0u}, std::tuple{"1-1", 1u, 1u}, std::tuple{"120-179", 120u, 179u},
			 std::tuple{"0-4294967295", 0u, 4294967295u}})
	{
		const auto range = ParseInputRecordingVideoFrames(text);
		ASSERT_TRUE(range.has_value()) << text;
		EXPECT_EQ(range->first, first);
		EXPECT_EQ(range->last, last);
	}
}

TEST(InputRecordingCapture, RejectsInvalidVideoFrameRanges)
{
	for (const std::string_view value : {"", "1", "-1", "1-", "2-1", "1--2", "-1-2", "+1-2", "1-2,4-5",
			 "1-2-3", " 1-2", "1-2 ", "1 -2", "1- 2", "a-b", "0-4294967296", "4294967296-4294967296"})
	{
		EXPECT_FALSE(ParseInputRecordingVideoFrames(value).has_value()) << value;
	}
}

TEST(InputRecordingCapture, RejectsInvalidMarkerSelection)
{
	for (const std::string_view value : {"", "0", "1,", ",1", "1,,2", "1--2", "5-3", "a", "4294967296"})
		EXPECT_FALSE(ParseInputRecordingCaptureMarkers(value).has_value()) << value;
}

TEST(NetplayReplayVideo, ValidatesGeometryRateBitrateAndEncoder)
{
	Netplay::ReplayVideo video{"match.mp4", 1280, 720, 30, 6000, "auto"};
	EXPECT_TRUE(video.Valid());
	video = {"match.mp4", 1920, 1080, 60, 12000, "gpu"};
	EXPECT_TRUE(video.Valid());
	video = {"match.mp4", 2560, 1440, 30, 18000, "cpu"};
	EXPECT_TRUE(video.Valid());
	video = {"match.mp4", 3840, 2160, 60, 30000, "auto"};
	EXPECT_TRUE(video.Valid());
	video.height = 1080;
	EXPECT_FALSE(video.Valid());
	video.height = 2160;
	video.fps = 24;
	EXPECT_FALSE(video.Valid());
	video.fps = 30;
	video.kbps = 0;
	EXPECT_FALSE(video.Valid());
	video.kbps = std::numeric_limits<s32>::max();
	EXPECT_FALSE(video.Valid());
	video.kbps = 6000;
	video.encoder = "other";
	EXPECT_FALSE(video.Valid());
}

TEST(NetplayReplayVideo, DefaultAndExplicitMP4Codecs)
{
	Netplay::ReplayVideo video{"match.mp4", 1920, 1080, 30, 6000, "auto"};
	EXPECT_EQ(video.codec, "h264");
	for (const char* codec : {"h264", "hevc", "av1"})
	{
		video.codec = codec;
		EXPECT_TRUE(video.Valid());
	}
	video.codec = "vp9";
	EXPECT_FALSE(video.Valid());
	video.codec.clear();
	EXPECT_FALSE(video.Valid());
}

TEST(NetplayReplayVideo, OnlyAutomaticAllowsBothHardwareAndSoftware)
{
	Netplay::ReplayVideo video{"match.mp4", 1280, 720, 30, 6000, "auto"};
	EXPECT_TRUE(video.TryHardware());
	EXPECT_TRUE(video.AllowSoftware());
	video.encoder = "gpu";
	EXPECT_TRUE(video.TryHardware());
	EXPECT_FALSE(video.AllowSoftware());
	video.encoder = "cpu";
	EXPECT_FALSE(video.TryHardware());
	EXPECT_TRUE(video.AllowSoftware());
}

TEST(NetplayReplayVideo, HalfRateStartsWithTheFirstInputAndKeepsTheOddTail)
{
	Netplay::ReplayVideo video{"match.mp4", 1280, 720, 30, 6000, "auto"};
	for (const int fps : {30, 60})
	{
		video.fps = fps;
		s64 pictures = 0;
		EXPECT_EQ(video.Pictures(0), 0);
		for (u32 input = 0; input < 7; input++)
		{
			const bool take = video.TakePicture(input);
			EXPECT_EQ(take, fps == 60 || input == 0 || input == 2 || input == 4 || input == 6);
			pictures += take;
			EXPECT_EQ(video.Pictures(input + 1), pictures);
		}
		EXPECT_EQ(pictures, fps == 30 ? 4 : 7);
	}
}

TEST(InputRecordingCapture, SelectsRequestedMarkerOrdinals)
{
	const InputRecordingCaptureMarkerRanges all_markers;
	EXPECT_TRUE(IsInputRecordingCaptureMarkerSelected(all_markers, 1));

	const std::optional<InputRecordingCaptureMarkerRanges> markers = ParseInputRecordingCaptureMarkers("2-4,7");
	ASSERT_TRUE(markers.has_value());
	EXPECT_FALSE(IsInputRecordingCaptureMarkerSelected(markers.value(), 1));
	EXPECT_TRUE(IsInputRecordingCaptureMarkerSelected(markers.value(), 2));
	EXPECT_TRUE(IsInputRecordingCaptureMarkerSelected(markers.value(), 4));
	EXPECT_FALSE(IsInputRecordingCaptureMarkerSelected(markers.value(), 5));
	EXPECT_TRUE(IsInputRecordingCaptureMarkerSelected(markers.value(), 7));
	EXPECT_FALSE(IsInputRecordingCaptureMarkerSelected(markers.value(), 8));
}

TEST(InputRecordingCapture, SelectsDirectoriesForEachMode)
{
	const std::string capture_root = Path::Combine("capture", "case");
	const InputRecordingCaptureDirectories full =
		GetInputRecordingCaptureDirectories("recording.p2m2", capture_root, InputRecordingCaptureMode::Full);
	const InputRecordingCaptureDirectories screenshots =
		GetInputRecordingCaptureDirectories("recording.p2m2", capture_root, InputRecordingCaptureMode::Screenshots);
	const InputRecordingCaptureDirectories savestates =
		GetInputRecordingCaptureDirectories("recording.p2m2", capture_root, InputRecordingCaptureMode::Savestates);

	EXPECT_EQ(full.savestates, Path::Combine(capture_root, "sstates"));
	EXPECT_EQ(full.screenshots, capture_root);
	EXPECT_TRUE(screenshots.savestates.empty());
	EXPECT_EQ(screenshots.screenshots, capture_root);
	EXPECT_EQ(savestates.savestates, Path::Combine(capture_root, "sstates"));
	EXPECT_TRUE(savestates.screenshots.empty());
}
