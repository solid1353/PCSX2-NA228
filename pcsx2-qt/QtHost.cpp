// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "AutoUpdaterDialog.h"
#include "Debugger/DebuggerWindow.h"
#include "DisplayWidget.h"
#include "GameList/GameListWidget.h"
#include "LogWindow.h"
#include "MainWindow.h"
#include "Settings/ControllerSettingsWindow.h"
#include "QtHost.h"
#include "QtProgressCallback.h"
#include "QtUtils.h"
#include "SetupWizardDialog.h"

#include "pcsx2/CDVD/CDVDcommon.h"
#include "pcsx2/Achievements.h"
#include "pcsx2/BuildVersion.h"
#include "pcsx2/CDVD/CDVD.h"
#include "pcsx2/Counters.h"
#include "pcsx2/Host/AudioStream.h"
#include "pcsx2/DebugTools/Debug.h"
#include "pcsx2/GS.h"
#include "pcsx2/GS/GS.h"
#include "pcsx2/GS/GSCapture.h"
#include "pcsx2/GSDumpReplayer.h"
#include "pcsx2/GameList.h"
#include "pcsx2/Host.h"
#include "pcsx2/INISettingsInterface.h"
#include "pcsx2/ImGui/FullscreenUI.h"
#include "pcsx2/ImGui/ImGuiFullscreen.h"
#include "pcsx2/ImGui/ImGuiManager.h"
#include "pcsx2/ImGui/ImGuiOverlays.h"
#include "pcsx2/Input/InputManager.h"
#include "pcsx2/MTGS.h"
#include "pcsx2/PerformanceMetrics.h"
#include "pcsx2/Patch.h"
#include "pcsx2/Recording/InputRecording.h"
#include "pcsx2/Recording/CaptureScript.h"
#include "pcsx2/SaveState.h"
#include "pcsx2/SIO/Sio.h"
#include "pcsx2/SPU2/spu2.h"
#include "pcsx2/NA228Detection.h"
#include "pcsx2/Netplay.h"
#include "pcsx2/NetplayTiming.h"
#include "pcsx2/NetplayTrace.h"
#include "pcsx2/RollbackCore.h"
#include "pcsx2/VMManager.h"

#include "common/Assertions.h"
#include "common/Console.h"
#include "common/CrashHandler.h"
#include "common/Error.h"
#include "common/FileSystem.h"
#include "common/HTTPDownloader.h"
#include "common/Path.h"
#include "common/SettingsWrapper.h"
#include "common/StringUtil.h"
#include "common/Timer.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QTimer>
#include <QtCore/QFileInfo>
#include <QtWidgets/QApplication>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QFileDialog>
#include <QtGui/QClipboard>
#include <QtGui/QInputMethod>
#include <QtGui/QImage>
#include <QtGui/QPixmap>

#include "fmt/format.h"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <ctime>
#include <thread>
#include <limits>

#ifdef _WIN32
#include "common/RedtapeWindows.h"
#include <tlhelp32.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <strings.h>
#include <unistd.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>

static constexpr u32 SETTINGS_SAVE_DELAY = 1000;
static constexpr const char* RUNTIME_RESOURCES_URL =
	"https://github.com/PCSX2/pcsx2-windows-dependencies/releases/download/runtime-resources/";

EmuThread* g_emu_thread = nullptr;

//////////////////////////////////////////////////////////////////////////
// Local function declarations
//////////////////////////////////////////////////////////////////////////
namespace QtHost
{
	static void InitializeEarlyConsole();
	static void PrintCommandLineVersion();
	static void PrintCommandLineHelp(const std::string_view progname);
	static std::shared_ptr<VMBootParameters>& AutoBoot(std::shared_ptr<VMBootParameters>& autoboot);
	static bool ParseCommandLineOptions(const QStringList& args, std::shared_ptr<VMBootParameters>& autoboot);
	static bool InitializeConfig();
	static void SaveSettings();
	static void HookSignals();
	static void RegisterTypes();
	static void InitializeClipboard();
	static bool RunSetupWizard();
	std::optional<bool> DownloadFile(QWidget* parent, const QString& title, std::string url, std::vector<u8>* data);
} // namespace QtHost

//////////////////////////////////////////////////////////////////////////
// Local variable declarations
//////////////////////////////////////////////////////////////////////////
static QTimer* s_settings_save_timer = nullptr;
static std::unique_ptr<INISettingsInterface> s_base_settings_interface;
static std::unique_ptr<INISettingsInterface> s_secrets_settings_interface;
static bool s_batch_mode = false;
static bool s_nogui_mode = false;
// Set before anything else in main(), from -surfaceless anywhere among the arguments.
static bool s_surfaceless_mode = false;
static bool s_na228_app = false;
// A netplay session from the command line, which the main window starts on the game to boot.
static std::optional<Netplay::SessionConfig> s_netplay;
// Optional live settings, parsed independently of the position of -netplay-host or -netplay-join.
static std::optional<Netplay::LiveTiming> s_netplay_timing;
static std::optional<Netplay::LiveTiming> s_room_timing;
// A simulated lag for its packets, for tests.
static double s_netplay_lag_ms = 0.0;
static double s_netplay_jitter_ms = 0.0;
// A stalled answer from the matchmaking server, for tests.
static double s_netplay_stall_ms = 0.0;
// A match forced through the relay, for tests.
static bool s_netplay_relay_only = false;
// What pad 1 holds as the match's console starts, for tests.
static std::vector<u8> s_netplay_held;
// Where the match is recorded, when it is.
static std::string s_netplay_record;
// The state a match starts from, when it doesn't start from power-on.
static std::string s_netplay_state;
// The command line plays back a recorded match.
static bool s_netplay_replay = false;
// For the rollback proof, with a replay: where the digest of each frame goes, the frame whose RAM blocks it also
// hashes, and the cache test's seed.
static std::string s_netplay_digest;
static std::optional<u32> s_netplay_digest_detail;
static bool s_netplay_test_restore = false;
static u32 s_netplay_rollback_cap = 0;
static u64 s_netplay_rollback_seed = 0;
static std::optional<u64> s_netplay_test_caches;
static u32 s_netplay_test_caches_odds = 60;
static std::string s_netplay_test_caches_parts = "eiv";
static std::optional<Netplay::ReplayVideo> s_netplay_video;
static std::optional<Netplay::ReplayVideo> s_video_probe;
static std::array<int, 3> s_probe_bitrates;
// A plain game starts from this state in place of booting, as NA228's fast start does.
static std::string s_fast_start;
// The two players' names, which a match draws by their sides of the game's HUD.
static std::array<std::string, 2> s_netplay_players;
// The local player's in-game control scheme (-na228-controls), used as P1 offline or host P1 / guest P2 in netplay.
static std::optional<NA228Detection::ControlScheme> s_na228_controls;
// A PCSX2 input recording an offline game records into, or plays back, from power-on, once its VM starts.
static std::string s_input_recording;
static bool s_input_recording_plays = false;
static bool s_agent_replay_mode = false;
static bool s_input_recording_video_requested = false;
static bool s_capture_script_requested = false;
static bool s_pine_port_overridden = false;
// Where Qt's messages go when PCSX2 doesn't take them.
static QtMessageHandler s_qt_message_handler = nullptr;

void QtHost::ReportStartupError(const QString& title, const QString& message, bool warning)
{
	const std::string text = fmt::format("{}: {}", title.toStdString(), message.toStdString());
	if (warning)
		Console.WarningFmt("{}", text);
	else
		Console.ErrorFmt("{}", text);

	if (!s_surfaceless_mode)
	{
		if (warning)
			QMessageBox::warning(nullptr, title, message);
		else
			QMessageBox::critical(nullptr, title, message);
	}
	else if (!Log::IsConsoleOutputEnabled())
	{
		std::fprintf(stderr, "%s\n", text.c_str());
		std::fflush(stderr);
	}
}

// Hidden, a fatal error of Qt's, such as finding no platform plugin to start with, is reported as PCSX2's own are, and
// PCSX2 ends before Qt can show it in a dialog. Qt's other messages go where they would.
static void SurfacelessQtMessage(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
	if (type == QtFatalMsg)
	{
		QtHost::ReportStartupError(QStringLiteral("Qt"), message);
		std::_Exit(EXIT_FAILURE);
	}

	if (s_qt_message_handler)
		s_qt_message_handler(type, context, message);
	else
		std::fprintf(stderr, "%s\n", qFormatLogMessage(type, context, message).toUtf8().constData());
}
// The controller window's page when PCSX2 starts only to show it, as the NA2.28 app starts it.
static std::optional<ControllerSettingsWindow::Category> s_controller_settings;
// With -na228-owner, the window of the NA2.28 app that the controller or hotkey window blocks while it is open.
static quint64 s_na228_owner = 0;
// Where to write the audio output devices instead of running, for the NA2.28 app's sound settings.
static std::string s_audio_devices_file;
static bool s_start_big_picture_mode = false;
static bool s_start_fullscreen = false;
static bool s_center_display_window = false;
static bool s_no_recenter = false;
static bool s_no_side_frames = false;
static float s_center_display_window_aspect_ratio = 0.0f;
static constexpr s32 CENTERED_DISPLAY_ASPECT_RATIO_HEIGHT = 10000;
static bool s_test_config_and_exit = false;
static bool s_run_setup_wizard = false;
static bool s_cleanup_after_update = false;
static bool s_boot_and_debug = false;
static std::optional<LimiterModeType> s_timed_limiter_mode;
static int s_timed_limiter_duration_ms = 0;
static std::optional<u64> s_unlimited_frame_count;
static LimiterModeType s_unlimited_frame_fallback_mode = LimiterModeType::Nominal;
static std::atomic_int s_vm_locked_with_dialog = 0;
static std::string s_clipboard_cache;
static std::mutex s_clipboard_cache_mutex;

//////////////////////////////////////////////////////////////////////////
// CPU Thread
//////////////////////////////////////////////////////////////////////////

EmuThread::EmuThread(QThread* ui_thread)
	: QThread()
	, m_ui_thread(ui_thread)
{
}

EmuThread::~EmuThread() = default;

void EmuThread::start()
{
	pxAssertRel(!g_emu_thread, "Emu thread does not exist");

	g_emu_thread = new EmuThread(QThread::currentThread());
	g_emu_thread->m_is_surfaceless = s_surfaceless_mode;
	g_emu_thread->setStackSize(VMManager::EMU_THREAD_STACK_SIZE);
	g_emu_thread->QThread::start();
	g_emu_thread->m_started_semaphore.acquire();
	g_emu_thread->moveToThread(g_emu_thread);
}

void EmuThread::stop()
{
	pxAssertRel(g_emu_thread, "Emu thread exists");
	pxAssertRel(!g_emu_thread->isOnEmuThread(), "Not called on the emu thread");

	QMetaObject::invokeMethod(g_emu_thread, &EmuThread::stopInThread, Qt::QueuedConnection);
	while (g_emu_thread->isRunning())
		QApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 1);
}

void EmuThread::stopInThread()
{
	if (VMManager::HasValidVM())
		destroyVM();

	if (m_run_fullscreen_ui)
		stopFullscreenUI();

	m_event_loop->quit();
	m_shutdown_flag.store(true);
}

void EmuThread::startFullscreenUI(bool fullscreen)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "startFullscreenUI", Qt::QueuedConnection, Q_ARG(bool, fullscreen));
		return;
	}

	if (VMManager::HasValidVM() || MTGS::IsOpen())
		return;

	// this should just set the flag so it gets automatically started
	ImGuiManager::InitializeFullscreenUI();
	m_run_fullscreen_ui.store(true, std::memory_order_release);
	m_is_rendering_to_main = shouldRenderToMain();
	m_is_fullscreen = fullscreen;

	if (!MTGS::WaitForOpen())
	{
		m_run_fullscreen_ui.store(false, std::memory_order_release);
		return;
	}

	emit onFullscreenUIStateChange(true);

	// poll more frequently so we don't lose events
	stopBackgroundControllerPollTimer();
	startBackgroundControllerPollTimer();
}

void EmuThread::stopFullscreenUI()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::stopFullscreenUI, Qt::QueuedConnection);

		// wait until the host display is gone
		// have to test the bool, because MTGS::IsOpen() goes false as soon as the close request happens.
		while (m_run_fullscreen_ui.load(std::memory_order_acquire) || (!QtHost::IsVMValid() && MTGS::IsOpen()))
			QApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 1);

		return;
	}

	setFullscreen(false, true);

	if (MTGS::IsOpen() && !VMManager::HasValidVM())
		MTGS::WaitForClose();

	if (m_run_fullscreen_ui.load(std::memory_order_acquire))
	{
		m_run_fullscreen_ui.store(false, std::memory_order_release);
		emit onFullscreenUIStateChange(false);

		// Resume and refresh background when FullscreenUI exits
		QMetaObject::invokeMethod(g_main_window, "updateGameListBackground", Qt::QueuedConnection);
	}
}

void EmuThread::startVM(std::shared_ptr<VMBootParameters> boot_params)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "startVM", Qt::QueuedConnection, Q_ARG(std::shared_ptr<VMBootParameters>, boot_params));
		return;
	}

	boot_params->host_input_recording = !s_input_recording.empty();
	if (s_agent_replay_mode)
	{
		boot_params->start_turbo = false;
		boot_params->start_unlimited = false;
	}
	else if (s_timed_limiter_mode.has_value())
	{
		m_timed_limiter_timer->stop();
		boot_params->start_turbo = (s_timed_limiter_mode.value() == LimiterModeType::Turbo);
		boot_params->start_unlimited = (s_timed_limiter_mode.value() == LimiterModeType::Unlimited);
	}
	else if (s_unlimited_frame_count.has_value())
	{
		boot_params->start_turbo = false;
		boot_params->start_unlimited = true;
		boot_params->start_unlimited_frame_count = s_unlimited_frame_count;
		boot_params->unlimited_frame_fallback_mode = s_unlimited_frame_fallback_mode;
	}
	else if (!boot_params->start_turbo.has_value() && !boot_params->start_unlimited.has_value())
	{
		// Keep the saved default separate from explicit speed choices until the disc is identified.
		boot_params->unlimited_on_reset = Host::GetBaseBoolSettingValue("Framerate", "StartInUnlimitedMode", false);
	}

	// Determine whether to start fullscreen or not.
	m_is_rendering_to_main = shouldRenderToMain();
	if (boot_params->fullscreen.has_value())
		m_is_fullscreen = boot_params->fullscreen.value();
	else
		m_is_fullscreen = Host::GetBaseBoolSettingValue("UI", "StartFullscreen", false);

	auto hardcore_disable_callback = [](std::string reason, VMBootRestartCallback restart_callback) {
		QtHost::RunOnUIThread([reason = std::move(reason), restart_callback = std::move(restart_callback)]() {
			QString title(Achievements::GetHardcoreModeDisableTitle());
			QString text(QString::fromStdString(Achievements::GetHardcoreModeDisableText(reason.c_str())));
			if (g_main_window->confirmMessage(title, text))
				Host::RunOnCPUThread(restart_callback);
		});
	};

	std::string input_recording;
	if (!boot_params->input_recording.empty())
		input_recording = EmuFolders::ResolveInputRecordingPath(boot_params->input_recording);
	const std::string input_recording_capture_directory = boot_params->input_recording_capture_directory;
	const bool capture_input_recording = boot_params->input_recording_capture_mode.has_value() ||
		!input_recording_capture_directory.empty() || !boot_params->input_recording_capture_markers.empty();
	const InputRecordingCaptureMode input_recording_capture_mode =
		boot_params->input_recording_capture_mode.value_or(InputRecordingCaptureMode::Full);
	const InputRecordingCaptureMarkerRanges input_recording_capture_markers =
		boot_params->input_recording_capture_markers;
	const bool create_input_recording = boot_params->create_input_recording;
	const std::string input_recording_video = boot_params->input_recording_video;
	const auto input_recording_video_frames = boot_params->input_recording_video_frames;
	auto done_callback = [input_recording, input_recording_capture_directory, capture_input_recording, input_recording_capture_mode,
							 input_recording_capture_markers, create_input_recording, input_recording_video,
							 input_recording_video_frames](VMBootResult result, const Error& error) {
		if (result != VMBootResult::StartupSuccess)
		{
			if (!input_recording_video.empty() || s_capture_script_requested || s_netplay_video)
			{
				Console.Error("Recording capture failed to boot: %s", error.GetDescription().c_str());
				g_emu_thread->getEventLoop()->quit();
				Host::RequestExitApplication(false);
				return;
			}
			Host::ReportErrorAsync(TRANSLATE_STR("QtHost", "Startup Error"), error.GetDescription());
			return;
		}
		// Launch-started recording, replay, and capture sessions stay console-only for their whole life.
		g_InputRecording.setOSDMessagesEnabled(false);
		if (!input_recording.empty())
		{
			const bool started = create_input_recording ? g_InputRecording.create(input_recording, false, std::string()) :
			                                              g_InputRecording.play(input_recording, capture_input_recording,
															  input_recording_capture_directory, input_recording_capture_mode,
															  input_recording_capture_markers, input_recording_video, input_recording_video_frames);
			if (!started)
			{
				if (!input_recording_video.empty())
				{
					Console.Error("Input recording video capture failed to start replay.");
					VMManager::Shutdown(false);
					g_emu_thread->getEventLoop()->quit();
					Host::RequestExitApplication(false);
					return;
				}
				Host::ReportErrorAsync(TRANSLATE_STR("QtHost", "Input Recording Error"),
					create_input_recording ? TRANSLATE_STR("QtHost", "Failed to start power-on input recording.") :
											 TRANSLATE_STR("QtHost", "Failed to start input recording replay."));
				VMManager::Shutdown(false);
				g_emu_thread->getEventLoop()->quit();
				return;
			}
		}

		if (s_capture_script_requested)
		{
			CaptureScript::Runtime::Start(s_batch_mode);
			if (VMManager::GetState() == VMState::Stopping)
			{
				g_emu_thread->getEventLoop()->quit();
				return;
			}
		}

		if (s_netplay_video || s_capture_script_requested || !input_recording_video.empty() || (!s_agent_replay_mode && !Host::GetBoolSettingValue("UI", "StartPaused", false)))
		{
			// This will come back and call OnVMResumed().
			VMManager::SetState(VMState::Running);
		}
		else
		{
			// When starting paused, redraw the window, so there's at least something there.
			g_emu_thread->redrawDisplayWindow();
			Host::OnVMPaused();
		}

		g_emu_thread->startTimedLimiterTimer();

		g_emu_thread->getEventLoop()->quit();
	};

	VMManager::InitializeAsync(*boot_params, std::move(hardcore_disable_callback), std::move(done_callback));
}

void EmuThread::resetVM()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::resetVM, Qt::QueuedConnection);
		return;
	}

	VMManager::Reset();
}

void EmuThread::restartVM()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::restartVM, Qt::QueuedConnection);
		return;
	}

	VMManager::Restart();
}

void EmuThread::setVMPaused(bool paused)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "setVMPaused", Qt::QueuedConnection, Q_ARG(bool, paused));
		return;
	}

	VMManager::SetPaused(paused);
}

void EmuThread::shutdownVM(bool save_state /* = true */)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "shutdownVM", Qt::QueuedConnection, Q_ARG(bool, save_state));
		return;
	}

	const VMState state = VMManager::GetState();
	if (state == VMState::Paused)
		m_event_loop->quit();
	else if (state != VMState::Running)
		return;

	m_save_state_on_shutdown = save_state;
	VMManager::SetState(VMState::Stopping);
}

void EmuThread::loadState(const QString& filename)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "loadState", Qt::QueuedConnection, Q_ARG(const QString&, filename));
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	Error error;
	if (!VMManager::LoadState(filename.toUtf8().constData(), &error))
	{
		QtHost::RunOnUIThread([message = QString::fromStdString(error.GetDescription())]() {
			g_main_window->reportStateLoadError(message, std::nullopt, false);
		});
	}
}

void EmuThread::loadStateFromSlot(qint32 slot, bool load_backup)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "loadStateFromSlot", Qt::QueuedConnection, Q_ARG(qint32, slot), Q_ARG(bool, load_backup));
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	Error error;
	if (!VMManager::LoadStateFromSlot(slot, load_backup, &error))
	{
		QtHost::RunOnUIThread([message = QString::fromStdString(error.GetDescription()), slot, load_backup]() {
			g_main_window->reportStateLoadError(message, slot, load_backup);
		});
	}
}

void EmuThread::saveState(const QString& filename)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "saveState", Qt::QueuedConnection, Q_ARG(const QString&, filename));
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	VMManager::SaveState(filename.toUtf8().constData(), true, false, [](const std::string& error) {
		QtHost::RunOnUIThread([message = QString::fromStdString(error)]() {
			g_main_window->reportStateSaveError(message, std::nullopt);
		});
	});
}

void EmuThread::saveStateToSlot(qint32 slot)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "saveStateToSlot", Qt::QueuedConnection, Q_ARG(qint32, slot));
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	VMManager::SaveStateToSlot(slot, true, [slot](const std::string& error) {
		QtHost::RunOnUIThread([message = QString::fromStdString(error), slot]() {
			g_main_window->reportStateSaveError(message, slot);
		});
	});
}

void EmuThread::run()
{
	// Qt-specific initialization.
	m_event_loop = new QEventLoop();
	m_started_semaphore.release();
	connectSignals();

	// Common host initialization (VM setup, etc).
	if (!VMManager::Internal::CPUThreadInitialize())
	{
		VMManager::Internal::CPUThreadShutdown();
		QMetaObject::invokeMethod(qApp, &QCoreApplication::quit, Qt::QueuedConnection);
		return;
	}

	// Start background polling because the VM won't do it for us.
	createBackgroundControllerPollTimer();
	createTimedLimiterTimer();
	startBackgroundControllerPollTimer();

	// Main CPU thread loop.
	while (!m_shutdown_flag.load())
	{
		switch (VMManager::GetState())
		{
			case VMState::Initializing:
				pxFailRel("Shouldn't be in the starting state");
				continue;

			case VMState::Shutdown:
			case VMState::Paused:
				m_event_loop->exec();
				continue;

			case VMState::Running:
				{
					const NetplayTiming::Scope timing(NetplayTiming::CPU::Host);
					m_event_loop->processEvents(QEventLoop::AllEvents);
				}
				VMManager::Execute();
				continue;

			case VMState::Resetting:
				VMManager::Reset();
				continue;

			case VMState::Stopping:
				destroyVM();
				continue;

			default:
				continue;
		}
	}

	// Teardown in reverse order.
	stopBackgroundControllerPollTimer();
	destroyBackgroundControllerPollTimer();
	destroyTimedLimiterTimer();
	VMManager::Internal::CPUThreadShutdown();

	// Move back to the UI thread, since we're no longer running.
	moveToThread(m_ui_thread);
	deleteLater();
}

void EmuThread::destroyVM()
{
	m_timed_limiter_timer->stop();
	m_last_speed = 0.0f;
	m_last_live_match = false;
	m_last_gpu_usage = 0.0f;
	m_last_game_fps = 0.0f;
	m_last_video_fps = 0.0f;
	m_last_internal_width = 0;
	m_last_internal_height = 0;
	m_last_upscale = 0.0f;
	m_last_volume = 0;
	m_last_muted = false;
	m_last_renderer = GSRendererType::Auto;
	m_last_limiter_mode = LimiterModeType::Nominal;
	m_was_paused_by_focus_loss = false;
	VMManager::Shutdown(m_save_state_on_shutdown);
	m_save_state_on_shutdown = false;
}

void EmuThread::createBackgroundControllerPollTimer()
{
	pxAssert(!m_background_controller_polling_timer);
	m_background_controller_polling_timer = new QTimer(this);
	m_background_controller_polling_timer->setSingleShot(false);
	m_background_controller_polling_timer->setTimerType(Qt::CoarseTimer);
	connect(m_background_controller_polling_timer, &QTimer::timeout, this, &EmuThread::doBackgroundControllerPoll);
}

void EmuThread::destroyBackgroundControllerPollTimer()
{
	delete m_background_controller_polling_timer;
	m_background_controller_polling_timer = nullptr;
}

void EmuThread::startBackgroundControllerPollTimer()
{
	if (m_background_controller_polling_timer->isActive())
		return;

	m_background_controller_polling_timer->start(
		FullscreenUI::IsInitialized() ? FULLSCREEN_UI_CONTROLLER_POLLING_INTERVAL : BACKGROUND_CONTROLLER_POLLING_INTERVAL);
}

void EmuThread::stopBackgroundControllerPollTimer()
{
	if (!m_background_controller_polling_timer->isActive())
		return;

	m_background_controller_polling_timer->stop();
}

void EmuThread::doBackgroundControllerPoll()
{
	VMManager::IdlePollUpdate();
}

void EmuThread::createTimedLimiterTimer()
{
	pxAssert(!m_timed_limiter_timer);
	m_timed_limiter_timer = new QTimer(this);
	m_timed_limiter_timer->setSingleShot(true);
	m_timed_limiter_timer->setTimerType(Qt::PreciseTimer);
	connect(m_timed_limiter_timer, &QTimer::timeout, this, []() {
		if (VMManager::HasValidVM() && s_timed_limiter_mode.has_value() &&
			VMManager::GetLimiterMode() == s_timed_limiter_mode.value())
		{
			VMManager::SetLimiterMode(LimiterModeType::Nominal);
		}
	});
}

void EmuThread::destroyTimedLimiterTimer()
{
	delete m_timed_limiter_timer;
	m_timed_limiter_timer = nullptr;
}

void EmuThread::startTimedLimiterTimer()
{
	if (s_timed_limiter_mode.has_value())
		m_timed_limiter_timer->start(s_timed_limiter_duration_ms);
}

void EmuThread::toggleFullscreen()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::toggleFullscreen, Qt::QueuedConnection);
		return;
	}

	setFullscreen(!m_is_fullscreen, true);
}

void EmuThread::setFullscreen(bool fullscreen, bool allow_render_to_main)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "setFullscreen", Qt::QueuedConnection, Q_ARG(bool, fullscreen), Q_ARG(bool, allow_render_to_main));
		return;
	}

	// HACK: Prevent entering/exiting fullscreen mode when a dialog is shown, so
	// that we don't destroy the dialog while inside its exec function.
	if (s_vm_locked_with_dialog > 0)
		return;

	if (!MTGS::IsOpen() || m_is_fullscreen == fullscreen)
		return;

	// This will call back to us on the MTGS thread.
	m_is_fullscreen = fullscreen;
	m_is_rendering_to_main = allow_render_to_main && shouldRenderToMain();
	MTGS::UpdateDisplayWindow();
	MTGS::WaitGS();

	// If we're using exclusive fullscreen, the refresh rate may have changed.
	VMManager::UpdateTargetSpeed();
}

void EmuThread::setSurfaceless(bool surfaceless)
{
	if (s_surfaceless_mode && !surfaceless)
		return;

	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "setSurfaceless", Qt::QueuedConnection, Q_ARG(bool, surfaceless));
		return;
	}

	if (!MTGS::IsOpen() || m_is_surfaceless == surfaceless)
		return;

	// This will call back to us on the MTGS thread.
	m_is_surfaceless = surfaceless;
	MTGS::UpdateDisplayWindow();
	MTGS::WaitGS();
}

void EmuThread::applySettings()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::applySettings, Qt::QueuedConnection);
		return;
	}

	VMManager::ApplySettings();
}

void EmuThread::reloadGameSettings()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::reloadGameSettings, Qt::QueuedConnection);
		return;
	}

	// this will skip applying settings when they're not active
	VMManager::ReloadGameSettings();
}

void EmuThread::updateEmuFolders()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::updateEmuFolders, Qt::QueuedConnection);
		return;
	}

	VMManager::Internal::UpdateEmuFolders();
}

void EmuThread::connectSignals()
{
	connect(qApp, &QGuiApplication::applicationStateChanged, this, &EmuThread::onApplicationStateChanged);
}

void EmuThread::loadSettings(SettingsInterface& si, std::unique_lock<std::mutex>& lock)
{
	m_verbose_status = si.GetBoolValue("UI", "VerboseStatusBar", false);
	m_pause_on_focus_loss = si.GetBoolValue("UI", "PauseOnFocusLoss", false);
}

void Host::LoadSettings(SettingsInterface& si, std::unique_lock<std::mutex>& lock)
{
	g_emu_thread->loadSettings(si, lock);
}

void EmuThread::checkForSettingChanges(const Pcsx2Config& old_config)
{
	if (g_main_window)
	{
		QMetaObject::invokeMethod(g_main_window, &MainWindow::checkForSettingChanges, Qt::QueuedConnection);
		updatePerformanceMetrics(true);
	}

	if (MTGS::IsOpen())
	{
		const bool render_to_main = shouldRenderToMain();
		if (!m_is_fullscreen && m_is_rendering_to_main != render_to_main)
		{
			m_is_rendering_to_main = render_to_main;
			MTGS::UpdateDisplayWindow();
			MTGS::WaitGS();
		}
	}
}

void Host::CheckForSettingsChanges(const Pcsx2Config& old_config)
{
	g_emu_thread->checkForSettingChanges(old_config);
}

bool EmuThread::shouldRenderToMain() const
{
	// Run by the NA2.28 app without -nogui, the game always shows in the main window, with its toolbar and status bar.
	return (Host::RunByNA228App() || !Host::GetBoolSettingValue("UI", "RenderToSeparateWindow", false)) &&
		   !Host::InNoGUIMode();
}

void EmuThread::toggleSoftwareRendering()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::toggleSoftwareRendering, Qt::QueuedConnection);
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	MTGS::ToggleSoftwareRendering();
}

void EmuThread::changeDisc(CDVD_SourceType source, const QString& path)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "changeDisc", Qt::QueuedConnection, Q_ARG(CDVD_SourceType, source), Q_ARG(const QString&, path));
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	VMManager::ChangeDisc(source, path.toStdString());
}

void EmuThread::setELFOverride(const QString& path)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "setELFOverride", Qt::QueuedConnection, Q_ARG(const QString&, path));
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	VMManager::SetELFOverride(path.toStdString());
}

void EmuThread::changeGSDump(const QString& path)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "changeGSDump", Qt::QueuedConnection, Q_ARG(const QString&, path));
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	VMManager::ChangeGSDump(path.toStdString());
}

void EmuThread::reloadPatches()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::reloadPatches, Qt::QueuedConnection);
		return;
	}

	VMManager::ReloadPatches(true, false, true, true);
}

void EmuThread::reloadInputSources()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::reloadInputSources, Qt::QueuedConnection);
		return;
	}

	VMManager::ReloadInputSources();
}

void EmuThread::reloadInputBindings()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::reloadInputBindings, Qt::QueuedConnection);
		return;
	}

	VMManager::ReloadInputBindings();
	if (g_main_window)
		QMetaObject::invokeMethod(g_main_window, &MainWindow::reloadHotkeyBindings, Qt::QueuedConnection);
}

void EmuThread::reloadInputDevices()
{
	if (!isOnEmuThread())
	{
		// MainWindow forwards WM_DEVICECHANGE here from the UI thread.
		const auto queued = Netplay::Trace::QueueDeviceChange();
		QMetaObject::invokeMethod(this, [this, queued]() {
			Netplay::Trace::DequeueDeviceChange(queued);
			reloadInputDevices();
		}, Qt::QueuedConnection);
		return;
	}

	InputManager::ReloadDevices();
}

void EmuThread::closeInputSources()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::reloadInputDevices, Qt::BlockingQueuedConnection);
		return;
	}

	InputManager::CloseSources();
}

void EmuThread::requestDisplaySize(float scale)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "requestDisplaySize", Qt::QueuedConnection, Q_ARG(float, scale));
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	VMManager::RequestDisplaySize(scale);
}

void EmuThread::requestCenteredDisplaySize(bool game_list)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, [this, game_list]() { requestCenteredDisplaySize(game_list); }, Qt::QueuedConnection);
		return;
	}

	if (!game_list && !VMManager::HasValidVM())
		return;

	const float present_aspect_ratio = VMManager::HasValidVM() ? GSGetPresentAspectRatio() : 16.0f / 9.0f;
	if (present_aspect_ratio <= 0.0f)
		return;

	onResizeRenderWindowRequested(
		static_cast<s32>(std::lround(present_aspect_ratio * CENTERED_DISPLAY_ASPECT_RATIO_HEIGHT)),
		CENTERED_DISPLAY_ASPECT_RATIO_HEIGHT, true, game_list);
}

void EmuThread::enumerateInputDevices()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::enumerateInputDevices, Qt::QueuedConnection);
		return;
	}

	const std::vector<std::pair<std::string, std::string>> devs(InputManager::EnumerateDevices());
	QList<QPair<QString, QString>> qdevs;
	qdevs.reserve(devs.size());
	for (const std::pair<std::string, std::string>& dev : devs)
		qdevs.emplace_back(QString::fromStdString(dev.first), QString::fromStdString(dev.second));

	onInputDevicesEnumerated(qdevs);
}

void EmuThread::enumerateVibrationMotors()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::enumerateVibrationMotors, Qt::QueuedConnection);
		return;
	}

	const std::vector<InputBindingKey> motors(InputManager::EnumerateMotors());
	QList<InputBindingKey> qmotors;
	qmotors.reserve(motors.size());
	for (InputBindingKey key : motors)
		qmotors.push_back(key);

	onVibrationMotorsEnumerated(qmotors);
}

void EmuThread::connectDisplaySignals(DisplaySurface* widget)
{
	widget->disconnect(this);

	connect(widget, &DisplaySurface::windowResizedEvent, this, &EmuThread::onDisplayWindowResized);
	connect(widget, &DisplaySurface::windowRestoredEvent, this, &EmuThread::redrawDisplayWindow);
}

void EmuThread::onDisplayWindowResized(u32 width, u32 height, float scale)
{
	if (!MTGS::IsOpen())
		return;

	MTGS::ResizeDisplayWindow(width, height, scale);
}

void EmuThread::onApplicationStateChanged(Qt::ApplicationState state)
{
	// NOTE: This is executed on the emu thread, not UI thread.
	if (!VMManager::HasValidVM())
		return;

	const bool focus_loss = (state != Qt::ApplicationActive);
	if (focus_loss)
	{
		if (m_pause_on_focus_loss && !m_was_paused_by_focus_loss && VMManager::GetState() == VMState::Running)
		{
			m_was_paused_by_focus_loss = true;
			VMManager::SetPaused(true);
		}
		VMManager::Internal::CancelFrameAdvanceHotkeyHold();

		// Clear the state of all keyboard binds.
		// That way, if we had a key held down, and lost focus, the bind won't be stuck enabled because we never
		// got the key release message, because it happened in another window which "stole" the event.
		InputManager::ClearBindStateFromSource(InputManager::MakeHostKeyboardKey(0));
	}
	else
	{
		if (m_was_paused_by_focus_loss)
		{
			m_was_paused_by_focus_loss = false;
			if (VMManager::GetState() == VMState::Paused)
				VMManager::SetPaused(false);
		}
	}
}

void EmuThread::redrawDisplayWindow()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, &EmuThread::redrawDisplayWindow, Qt::QueuedConnection);
		return;
	}

	// If we're running, we're going to re-present anyway.
	if (!VMManager::HasValidVM() || VMManager::GetState() == VMState::Running)
		return;

	MTGS::PresentCurrentFrame();
}

void EmuThread::runOnCPUThread(const std::function<void()>& func)
{
	func();
}

void EmuThread::queueSnapshot(quint32 gsdump_frames)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "queueSnapshot", Qt::QueuedConnection, Q_ARG(quint32, gsdump_frames));
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	MTGS::RunOnGSThread([gsdump_frames]() { GSQueueSnapshot(std::string(), gsdump_frames); });
}

void EmuThread::beginCapture(const QString& path)
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "beginCapture", Qt::QueuedConnection, Q_ARG(const QString&, path));
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	MTGS::RunOnGSThread([path = path.toStdString()]() {
		GSBeginCapture(std::move(path));
	});

	// Sync GS thread. We want to start adding audio at the same time as video.
	// TODO: This could be up to 64 frames behind... use the pts to adjust it.
	MTGS::WaitGS(false, false, false);
}

void EmuThread::endCapture()
{
	if (!isOnEmuThread())
	{
		QMetaObject::invokeMethod(this, "endCapture", Qt::QueuedConnection);
		return;
	}

	if (!VMManager::HasValidVM())
		return;

	MTGS::RunOnGSThread(&GSEndCapture);
}

std::optional<WindowInfo> EmuThread::acquireRenderWindow(bool recreate_window)
{
	// Check if we're wanting to get exclusive fullscreen. This should be safe to read, since we're going to be calling from the GS thread.
	m_is_exclusive_fullscreen = m_is_fullscreen && GSWantsExclusiveFullscreen();
	const bool window_fullscreen = m_is_fullscreen && !m_is_exclusive_fullscreen;
#ifdef __APPLE__
	// Fullscreen the main window instead of opening a separate one on macOS.
	const bool render_to_main = !m_is_exclusive_fullscreen && m_is_rendering_to_main;
#else
	const bool render_to_main = !m_is_exclusive_fullscreen && !window_fullscreen && m_is_rendering_to_main;
#endif

	return emit onAcquireRenderWindowRequested(recreate_window, window_fullscreen, render_to_main, m_is_surfaceless);
}

void EmuThread::releaseRenderWindow()
{
	emit onReleaseRenderWindowRequested();
}

std::optional<WindowInfo> Host::AcquireRenderWindow(bool recreate_window)
{
	return g_emu_thread->acquireRenderWindow(recreate_window);
}

void Host::ReleaseRenderWindow()
{
	return g_emu_thread->releaseRenderWindow();
}

void Host::BeginPresentFrame()
{
}

void Host::RequestResizeHostDisplay(s32 width, s32 height)
{
	g_emu_thread->onResizeRenderWindowRequested(width, height, false);
}

void Host::OnVMStarting()
{
	s_center_display_window_aspect_ratio = 0.0f;
	g_emu_thread->stopBackgroundControllerPollTimer();
	emit g_emu_thread->onVMStarting();
}

void Host::OnVMStarted()
{
	g_emu_thread->updatePerformanceMetrics(true);
	emit g_emu_thread->onVMStarted();

	// The command line's input recording starts with the game's VM, once: recording or playing back resets the VM, so
	// either runs from power-on, as PCSX2's own Input Recording menu does it.
	if (!s_input_recording.empty())
	{
		Host::RunOnCPUThread([path = std::exchange(s_input_recording, std::string()), plays = s_input_recording_plays]() {
			if (!VMManager::HasValidVM())
				return;
			const bool started = plays ? g_InputRecording.play(path) : g_InputRecording.create(path, false, "NA2.28");
			if (!started)
				Console.ErrorFmt("Input recording: could not {} {}.", plays ? "play back" : "record into", path);
		});
	}
}

void Host::OnVMRestarted()
{
	g_emu_thread->startTimedLimiterTimer();
}

void Host::OnVMDestroyed()
{
	s_center_display_window_aspect_ratio = 0.0f;
	emit g_emu_thread->onVMStopped();
	g_emu_thread->startBackgroundControllerPollTimer();
}

void Host::OnVMPaused()
{
	g_emu_thread->startBackgroundControllerPollTimer();
	emit g_emu_thread->onVMPaused();
}

void Host::OnVMResumed()
{
	// exit the event loop when we eventually return
	g_emu_thread->getEventLoop()->quit();
	g_emu_thread->stopBackgroundControllerPollTimer();

	// if we were surfaceless (view->game list, system->unpause), get our display widget back
	if (g_emu_thread->isSurfaceless())
		g_emu_thread->setSurfaceless(false);

	emit g_emu_thread->onVMResumed();
}

void Host::OnGameChanged(const std::string& title, const std::string& elf_override, const std::string& disc_path,
	const std::string& disc_serial, u32 disc_crc, u32 current_crc)
{
	emit g_emu_thread->onGameChanged(QString::fromStdString(title), QString::fromStdString(elf_override),
		QString::fromStdString(disc_path), QString::fromStdString(disc_serial), disc_crc, current_crc);
}

void EmuThread::updatePerformanceMetrics(bool force)
{
	if (!g_main_window)
		return;

	const s32 slot = SaveStateSelectorUI::GetCurrentSlot();
	u32 volume = 0;
	bool muted = false;

	if (VMManager::HasValidVM())
	{
		volume = SPU2::GetOutputVolume();
		muted = SPU2::IsOutputMuted();

		QString gs_stat;
		if (m_verbose_status)
		{
			std::string gs_stat_str;
			GSgetTitleStats(gs_stat_str);

			if (THREAD_VU1)
			{
				gs_stat = tr("Slot: %1 | %2 | EE: %3% | VU: %4% | GS: %5%")
				              .arg(slot)
				              .arg(gs_stat_str.c_str())
				              .arg(PerformanceMetrics::GetCPUThreadUsage(), 0, 'f', 0)
				              .arg(PerformanceMetrics::GetVUThreadUsage(), 0, 'f', 0)
				              .arg(PerformanceMetrics::GetGSThreadUsage(), 0, 'f', 0);
			}
			else
			{
				gs_stat = tr("Slot: %1 | %2 | EE: %3% | GS: %4%")
				              .arg(slot)
				              .arg(gs_stat_str.c_str())
				              .arg(PerformanceMetrics::GetCPUThreadUsage(), 0, 'f', 0)
				              .arg(PerformanceMetrics::GetGSThreadUsage(), 0, 'f', 0);
			}
		}

		QMetaObject::invokeMethod(g_main_window, "setStatusVerboseText", Qt::QueuedConnection, Q_ARG(const QString&, gs_stat));
	}

	const GSRendererType renderer = GSGetCurrentRenderer(); // Reading from GS thread, therefore racey, but it's just visual.
	const float upscale = EmuConfig.GS.UpscaleMultiplier;
	const float speed = std::round(PerformanceMetrics::GetSpeed());
	const bool live_match = Netplay::IsLiveMatch();
	const LimiterModeType limiter_mode = VMManager::GetLimiterMode();
	const float gpu_usage = std::round(PerformanceMetrics::GetGPUUsage());
	const float gfps = std::round(PerformanceMetrics::GetInternalFPS());
	const float vfps = std::round(PerformanceMetrics::GetFPS());
	int iwidth, iheight;
	GSgetInternalResolution(&iwidth, &iheight);
	const bool netplay_active = Netplay::IsActive();
	if (netplay_active != m_last_netplay_active)
	{
		m_last_netplay_active = netplay_active;
		QMetaObject::invokeMethod(g_main_window, "onNetplayActiveChanged", Qt::QueuedConnection);
	}

	const float present_aspect_ratio = GSGetPresentAspectRatio();
	// Sizes and recenters the window, like the recenter hotkey, on every game start and later aspect-ratio change.
	// Waits for a running VM, since settings are applied during boot before its window exists.
	if ((s_center_display_window || (!s_no_recenter && Host::GetBaseBoolSettingValue("UI", "RecenterGameWindow", true))) &&
		VMManager::HasValidVM() && !m_is_fullscreen && present_aspect_ratio > 0.0f &&
		std::abs(present_aspect_ratio - s_center_display_window_aspect_ratio) > 0.0005f)
	{
		s_center_display_window_aspect_ratio = present_aspect_ratio;
		onResizeRenderWindowRequested(
			static_cast<s32>(std::lround(present_aspect_ratio * CENTERED_DISPLAY_ASPECT_RATIO_HEIGHT)),
			CENTERED_DISPLAY_ASPECT_RATIO_HEIGHT, true);
	}

	if (iwidth != m_last_internal_width || iheight != m_last_internal_height || upscale != m_last_upscale ||
		speed != m_last_speed || live_match != m_last_live_match || gpu_usage != m_last_gpu_usage || gfps != m_last_game_fps || vfps != m_last_video_fps || renderer != m_last_renderer ||
		volume != m_last_volume || muted != m_last_muted || force)
	{

		// Without a VM there is no output volume to show, and a 0 would reach the status bar slider and be saved from it.
		if (VMManager::HasValidVM() && (volume != m_last_volume || muted != m_last_muted || force))
		{
			QMetaObject::invokeMethod(g_main_window, "setStatusVolume", Qt::QueuedConnection,
				Q_ARG(int, static_cast<int>(volume)), Q_ARG(bool, muted));
			m_last_volume = volume;
			m_last_muted = muted;
		}

		if (renderer != m_last_renderer || force)
		{
			QString renderer_name = QString::fromUtf8(Pcsx2Config::GSOptions::GetRendererName(renderer));
			if (EmuConfig.GS.Renderer == GSRendererType::Auto && renderer != GSRendererType::Auto)
				renderer_name = tr("Auto (%1)").arg(renderer_name);

			QMetaObject::invokeMethod(g_main_window, "setStatusRendererText", Qt::QueuedConnection,
				Q_ARG(const QString&, renderer_name));
			m_last_renderer = renderer;
		}

		if (iwidth != m_last_internal_width || iheight != m_last_internal_height || upscale != m_last_upscale || force)
		{
			QString text;
			// Run by the NA2.28 app, the resolution is the scale a player picks, never the size in pixels.
			if (Host::RunByNA228App())
				text = tr("Resolution: %1×").arg(upscale, 0, 'g', 3);
			else if (iwidth == 0 || iheight == 0)
				text = tr("No Image");
			else
				text = tr("%1x%2 (%3x)").arg(iwidth).arg(iheight).arg(upscale, 0, 'g', 3);

			QMetaObject::invokeMethod(
				g_main_window, "setStatusResolutionText", Qt::QueuedConnection, Q_ARG(const QString&, text));

			m_last_internal_width = iwidth;
			m_last_internal_height = iheight;
			m_last_upscale = upscale;
		}

		if (gpu_usage != m_last_gpu_usage || force)
		{
			QMetaObject::invokeMethod(g_main_window, "setStatusGPUText", Qt::QueuedConnection,
				Q_ARG(const QString&, tr("GPU: %1%").arg(gpu_usage, 0, 'f', 0)));
			m_last_gpu_usage = gpu_usage;
		}

		if (gfps != m_last_game_fps || force)
		{
			QMetaObject::invokeMethod(g_main_window, "setStatusFPSText", Qt::QueuedConnection,
				Q_ARG(const QString&, gfps == 0 ? tr("FPS: N/A") : tr("FPS: %1").arg(gfps, 0, 'f', 0)));
			m_last_game_fps = gfps;
		}

		if (vfps != m_last_video_fps || force)
		{
			QMetaObject::invokeMethod(g_main_window, "setStatusVPSText", Qt::QueuedConnection,
				Q_ARG(const QString&, vfps == 0 ? tr("VPS: N/A") : tr("VPS: %1").arg(vfps, 0, 'f', 0)));
			m_last_video_fps = vfps;
		}

		if (speed != m_last_speed || live_match != m_last_live_match || force)
		{
			QMetaObject::invokeMethod(g_main_window, "setStatusSpeedText", Qt::QueuedConnection,
				Q_ARG(const QString&, tr("Speed: %1%").arg(speed, 0, 'f', 0)), Q_ARG(bool, live_match));
			m_last_speed = speed;
			m_last_live_match = live_match;
		}

		const std::optional<Netplay::ConnectionStats> connection = live_match ? Netplay::GetConnectionStats() : std::nullopt;
		const int relayed = connection.has_value() ? static_cast<int>(connection->relayed) : -1;
		if (relayed != m_last_relayed || (force && relayed >= 0))
		{
			if (relayed >= 0)
				QMetaObject::invokeMethod(g_main_window, "setStatusConnectionRoute", Qt::QueuedConnection, Q_ARG(bool, relayed != 0));
			m_last_relayed = relayed;
		}

		if (limiter_mode != m_last_limiter_mode || force)
		{
			QMetaObject::invokeMethod(g_main_window, [limiter_mode]() { g_main_window->getStatusSpeedWidget()->setIcon(QIcon::fromTheme(
																			limiter_mode == LimiterModeType::Turbo     ? QStringLiteral("fast-forward-line") :
																			limiter_mode == LimiterModeType::Slomo     ? QStringLiteral("slow-mo") :
																			limiter_mode == LimiterModeType::Unlimited ? QStringLiteral("speed-line") :
																														 QStringLiteral("dashboard-line"))); }, Qt::QueuedConnection);
			m_last_limiter_mode = limiter_mode;
		}
	}
}

void Host::OnPerformanceMetricsUpdated()
{
	g_emu_thread->updatePerformanceMetrics(false);
}

void Host::OnSaveStateLoading(const std::string_view filename)
{
	emit g_emu_thread->onSaveStateLoading(QtUtils::StringViewToQString(filename));
}

void Host::OnSaveStateLoaded(const std::string_view filename, bool was_successful)
{
	emit g_emu_thread->onSaveStateLoaded(QtUtils::StringViewToQString(filename), was_successful);
}

void Host::OnSaveStateSaved(const std::string_view filename)
{
	emit g_emu_thread->onSaveStateSaved(QtUtils::StringViewToQString(filename));
}

void Host::OnAchievementsLoginRequested(Achievements::LoginRequestReason reason)
{
	emit g_emu_thread->onAchievementsLoginRequested(reason);
}

void Host::OnAchievementsLoginSuccess(const char* username, u32 points, u32 sc_points, u32 unread_messages)
{
	const QString message =
		qApp->translate("QtHost", "RA: Logged in as %1 (%2 pts, Casual: %3 pts). %4 unread messages.")
			.arg(QString::fromUtf8(username))
			.arg(points)
			.arg(sc_points)
			.arg(unread_messages);

	emit g_emu_thread->statusMessage(message);
}

void Host::OnAchievementsRefreshed()
{
	u32 game_id = 0;

	QString game_info;

	if (Achievements::HasActiveGame())
	{
		game_id = Achievements::GetGameID();

		game_info = qApp
		                ->translate("EmuThread", "Game: %1 (%2)\n")
		                .arg(QString::fromStdString(Achievements::GetGameTitle()))
		                .arg(game_id);

		const std::string& rich_presence_string = Achievements::GetRichPresenceString();
		if (!rich_presence_string.empty())
			game_info.append(QString::fromStdString(StringUtil::Ellipsise(rich_presence_string, 128)));
		else
			game_info.append(qApp->translate("EmuThread", "Rich presence inactive or unsupported."));
	}
	else
	{
		game_info = qApp->translate("EmuThread", "Game not loaded or no RetroAchievements available.");
	}

	emit g_emu_thread->onAchievementsRefreshed(game_id, game_info);
}

void Host::OnAchievementsHardcoreModeChanged(bool enabled)
{
	emit g_emu_thread->onAchievementsHardcoreModeChanged(enabled);
}

bool Host::ShouldPreferHostFileSelector()
{
#ifdef __linux__
	// If running inside a flatpak, we want to use native selectors/portals.
	return (std::getenv("container") != nullptr);
#else
	return false;
#endif
}

void Host::OpenHostFileSelectorAsync(std::string_view title, bool select_directory, FileSelectorCallback callback,
	FileSelectorFilters filters, std::string_view initial_directory)
{
	const bool from_cpu_thread = g_emu_thread->isOnEmuThread();

	QString filters_str;
	if (!filters.empty())
	{
		filters_str.append(QStringLiteral("All File Types (%1)")
				.arg(QString::fromStdString(StringUtil::JoinString(filters.begin(), filters.end(), " "))));
		for (const std::string& filter : filters)
		{
			filters_str.append(
				QStringLiteral(";;%1 Files (%2)")
					.arg(
						QtUtils::StringViewToQString(std::string_view(filter).substr(filter.starts_with("*.") ? 2 : 0)).toUpper())
					.arg(QString::fromStdString(filter)));
		}
	}

	QtHost::RunOnUIThread([title = QtUtils::StringViewToQString(title), select_directory, callback = std::move(callback),
							  filters_str = std::move(filters_str),
							  initial_directory = QtUtils::StringViewToQString(initial_directory),
							  from_cpu_thread]() mutable {
		auto lock = g_main_window->pauseAndLockVM();

		QString path;

		if (select_directory)
			path = QFileDialog::getExistingDirectory(lock.getDialogParent(), title, initial_directory);
		else
			path = QFileDialog::getOpenFileName(lock.getDialogParent(), title, initial_directory, filters_str);

		if (!path.isEmpty())
			path = QDir::toNativeSeparators(path);

		if (from_cpu_thread)
			Host::RunOnCPUThread([callback = std::move(callback), path = path.toStdString()]() { callback(path); });
		else
			callback(path.toStdString());
	});
}

void Host::PumpMessagesOnCPUThread()
{
	const NetplayTiming::Scope timing(NetplayTiming::CPU::Host);
	g_emu_thread->getEventLoop()->processEvents(QEventLoop::AllEvents);
}

void Host::RunOnCPUThread(std::function<void()> function, bool block /* = false */)
{
	if (block && g_emu_thread->isOnEmuThread())
	{
		// probably shouldn't ever happen, but just in case..
		function();
		return;
	}

	QMetaObject::invokeMethod(g_emu_thread, "runOnCPUThread", block ? Qt::BlockingQueuedConnection : Qt::QueuedConnection,
		Q_ARG(const std::function<void()>&, std::move(function)));
}

void Host::RunOnGSThread(std::function<void()> function)
{
	RunOnCPUThread([fn = std::move(function)] { MTGS::RunOnGSThread(std::move(fn)); });
}

void Host::RefreshGameListAsync(bool invalidate_cache)
{
	QMetaObject::invokeMethod(g_main_window, "refreshGameList", Qt::QueuedConnection, Q_ARG(bool, invalidate_cache), Q_ARG(bool, true));
}

void Host::CancelGameListRefresh()
{
	QMetaObject::invokeMethod(g_main_window, "cancelGameListRefresh", Qt::BlockingQueuedConnection);
}

void Host::RequestExitApplication(bool allow_confirm)
{
	QMetaObject::invokeMethod(g_main_window, "requestExit", Qt::QueuedConnection, Q_ARG(bool, allow_confirm));
}

void Host::RequestExitBigPicture()
{
	g_emu_thread->stopFullscreenUI();
}

void Host::RequestVMShutdown(bool allow_confirm, bool allow_save_state, bool default_save_state)
{
	if (!VMManager::HasValidVM())
		return;

	// This is a bit messy here - we want to shut down immediately (in case it was requested by the game),
	// but we also need to exit-on-shutdown for batch mode. So, if we're running on the CPU thread, destroy
	// the VM, then request the main window to exit.
	if (allow_confirm || !g_emu_thread->isOnEmuThread())
	{
		// Run it on the host thread, that way we get the confirm prompt (if enabled).
		QMetaObject::invokeMethod(g_main_window, "requestShutdown", Qt::QueuedConnection, Q_ARG(bool, allow_confirm),
			Q_ARG(bool, allow_save_state), Q_ARG(bool, default_save_state));
	}
	else
	{
		// Change state to stopping -> return -> shut down VM.
		g_emu_thread->shutdownVM(allow_save_state && default_save_state);

		// This will probably call shutdownVM() again, but by the time it runs, we'll have already shut down
		// and it'll be a noop.
		if (Host::InBatchMode())
			QMetaObject::invokeMethod(g_main_window, "requestExit", Qt::QueuedConnection, Q_ARG(bool, false));
	}
}

bool Host::IsAgentReplayMode()
{
	return s_agent_replay_mode;
}

bool Host::IsFullscreen()
{
	return g_emu_thread->isFullscreen();
}

void Host::SetFullscreen(bool enabled)
{
	g_emu_thread->setFullscreen(enabled, true);
}

void Host::OnCaptureStarted(const std::string& filename)
{
	emit g_emu_thread->onCaptureStarted(QString::fromStdString(filename));
}

void Host::OnCaptureStopped()
{
	emit g_emu_thread->onCaptureStopped();
}

bool QtHost::InitializeConfig()
{
	Error error;

	EmuFolders::SetAppRoot();

	if (!EmuFolders::SetResourcesDirectory())
	{
		ReportStartupError(QStringLiteral("PCSX2"),
			QStringLiteral("Resources directory is missing, your installation is incomplete."));
		return false;
	}

	if (!EmuFolders::SetDataDirectory(&error))
	{
		// no point translating, config isn't loaded
		ReportStartupError(QStringLiteral("PCSX2"),
			QStringLiteral("Failed to create data directory at path\n\n%1\n\n"
						   "The error was: %2\n"
						   "Please ensure this directory is writable. You can also try portable mode "
						   "by creating portable.txt in the same directory you installed PCSX2 into.")
				.arg(QString::fromStdString(EmuFolders::DataRoot))
				.arg(QString::fromStdString(error.GetDescription())));
		return false;
	}

	// Write crash dumps to the data directory, since that'll be accessible for certain.
	CrashHandler::SetWriteDirectory(EmuFolders::DataRoot);

	// Load main settings ini
	const std::string path = Path::Combine(EmuFolders::Settings, "PCSX2.ini");
	const bool settings_exists = FileSystem::FileExists(path.c_str());
	Console.WriteLnFmt("Loading config from {}.", path);

	s_base_settings_interface = std::make_unique<INISettingsInterface>(std::move(path));
	Host::Internal::SetBaseSettingsLayer(s_base_settings_interface.get());
	if (!settings_exists || !s_base_settings_interface->Load() || !VMManager::Internal::CheckSettingsVersion())
	{
		// If the config file doesn't exist, assume this is a new install and don't prompt to overwrite. Hidden, nobody
		// can answer: the answer is no, and the log says why PCSX2 ends.
		if (FileSystem::FileExists(s_base_settings_interface->GetFileName().c_str()))
		{
			if (s_surfaceless_mode)
			{
				ReportStartupError(QStringLiteral("PCSX2"),
					QStringLiteral("Settings failed to load, or are the incorrect version, and hidden, PCSX2 doesn't reset them."));
				return false;
			}

			if (QMessageBox::question(nullptr, QStringLiteral("PCSX2"),
					QStringLiteral("Settings failed to load, or are the incorrect version. Clicking Yes will reset all settings to defaults. "
								   "Do you want to continue?")) != QMessageBox::Yes)
			{
				return false;
			}
		}

		VMManager::SetDefaultSettings(*s_base_settings_interface, true, true, true, true, true);

		// Flag for running the setup wizard if this is our first run. We want to run it next time if they don't finish it.
		s_base_settings_interface->SetBoolValue("UI", "SetupWizardIncomplete", true);

		// Make sure we can actually save the config, and the user doesn't have some permission issue.
		if (!s_base_settings_interface->Save(&error))
		{
			ReportStartupError(QStringLiteral("PCSX2"),
				QStringLiteral(
					"Failed to save configuration to\n\n%1\n\nThe error was: %2\n\nPlease ensure this directory is writable. You "
					"can also try portable mode by creating portable.txt in the same directory you installed PCSX2 into.")
					.arg(QString::fromStdString(s_base_settings_interface->GetFileName()))
					.arg(QString::fromStdString(error.GetDescription())));
			return false;
		}

		// Don't save if we're running the setup wizard. We want to run it next time if they don't finish it.
		if (!s_run_setup_wizard)
			SaveSettings();
	}
	else if (Host::RunByNA228App())
	{
		InputManager::AddMissingNA228ChatHotkeys(*s_base_settings_interface);
		if (s_base_settings_interface->IsDirty() && !s_base_settings_interface->Save(&error))
			Console.ErrorFmt("Failed to save chat shortcuts: {}", error.GetDescription());
	}

	// Layer secrets ini on top
	const std::string secrets_path = Path::Combine(EmuFolders::Settings, "secrets.ini");
	const bool secrets_settings_exists = FileSystem::FileExists(secrets_path.c_str());
	Console.WriteLnFmt("Loading secrets from {}.", secrets_path);

	s_secrets_settings_interface = std::make_unique<INISettingsInterface>(std::move(secrets_path));
	Host::Internal::SetSecretsSettingsLayer(s_secrets_settings_interface.get());
	if (!secrets_settings_exists || !s_secrets_settings_interface->Load())
	{
		if (!s_secrets_settings_interface->Save(&error))
		{
			ReportStartupError(QStringLiteral("PCSX2"),
				QStringLiteral(
					"Failed to save secrets to\n\n%1\n\nThe error was: %2\n\nPlease ensure this directory is writable. You "
					"can also try portable mode by creating portable.txt in the same directory you installed PCSX2 into.")
					.arg(QString::fromStdString(s_secrets_settings_interface->GetFileName()))
					.arg(QString::fromStdString(error.GetDescription())));
			return false;
		}
	}

	// Setup wizard was incomplete last time?
	s_run_setup_wizard =
		s_run_setup_wizard || s_base_settings_interface->GetBoolValue("UI", "SetupWizardIncomplete", false);

	// TODO: -nogui console block?

	// Setting up the configuration or listing the audio devices quits right after; neither makes PCSX2's folders,
	// which the NA2.28 app, running these before its own settings are in, would get in the default places.
	if (s_test_config_and_exit || !s_audio_devices_file.empty())
		return true;

	VMManager::Internal::LoadStartupSettings();
	InstallTranslator(nullptr);
	return true;
}

void Host::SetDefaultUISettings(SettingsInterface& si)
{
	si.SetBoolValue("UI", "InhibitScreensaver", true);
	si.SetBoolValue("UI", "ConfirmShutdown", true);
	si.SetBoolValue("UI", "StartPaused", false);
	si.SetBoolValue("UI", "PauseOnFocusLoss", false);
	si.SetBoolValue("UI", "StartFullscreen", false);
	si.SetBoolValue("UI", "DoubleClickTogglesFullscreen", true);
	si.SetBoolValue("UI", "RenderToSeparateWindow", false);
	si.SetBoolValue("UI", "HideMainWindowWhenRunning", false);
	si.SetBoolValue("UI", "DisableWindowResize", false);
	si.SetBoolValue("UI", "RecenterGameWindow", true);
	si.SetBoolValue("UI", "PreferEnglishGameList", false);
	si.SetStringValue("UI", "Theme", QtHost::GetDefaultThemeName());
}

void QtHost::SaveSettings()
{
	pxAssertRel(!g_emu_thread->isOnEmuThread(), "Saving should happen on the UI thread.");

	{
		Error error;
		auto lock = Host::GetSettingsLock();
		if (!s_base_settings_interface->Save(&error))
			Console.ErrorFmt("Failed to save settings: {}", error.GetDescription());
	}

	if (s_settings_save_timer)
	{
		s_settings_save_timer->deleteLater();
		s_settings_save_timer = nullptr;
	}
}

void Host::CommitBaseSettingChanges()
{
	if (!QtHost::IsOnUIThread())
	{
		QtHost::RunOnUIThread(&Host::CommitBaseSettingChanges);
		return;
	}

	auto lock = Host::GetSettingsLock();
	if (s_settings_save_timer)
		return;

	s_settings_save_timer = new QTimer;
	s_settings_save_timer->connect(s_settings_save_timer, &QTimer::timeout, &QtHost::SaveSettings);
	s_settings_save_timer->setSingleShot(true);
	s_settings_save_timer->start(SETTINGS_SAVE_DELAY);

	static bool connected = false;
	if (!connected)
	{
		QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, []() {
			delete s_settings_save_timer;
			s_settings_save_timer = nullptr;
		});

		connected = true;
	}
}

bool Host::InBatchMode()
{
	return s_batch_mode;
}

bool Host::InNoGUIMode()
{
	return s_nogui_mode;
}

bool Host::RunByNA228App()
{
	return s_na228_app;
}

bool Host::InSurfacelessMode()
{
	return s_surfaceless_mode;
}

bool Host::SaveWindowScreenshot(std::string window, std::string path)
{
	if (!g_main_window || (window != "main" && window != "hotkeys" && window != "speed menu" && window != "renderer menu" &&
							  window != "resolution menu"))
		return false;
	// A hidden window lays itself out as it draws into the picture, so nothing need show on screen.
	QtHost::RunOnUIThread([window = std::move(window), path = QString::fromStdString(path)]() {
		QPixmap picture;
		if (window == "hotkeys")
		{
			ControllerSettingsWindow controllers;
			controllers.setCategory(ControllerSettingsWindow::Category::HotkeySettings);
			picture = controllers.grab();
		}
		else if (window.ends_with(" menu"))
		{
			picture = g_main_window->grabWithStatusBarMenu(QString::fromStdString(window.substr(0, window.size() - 5)));
		}
		else
		{
			picture = g_main_window->grab();
		}
		if (!picture.save(path, "PNG"))
			Console.ErrorFmt("Could not save the window's picture to {}.", path.toStdString());
	});
	return true;
}

bool Host::ClickStatusBarField(std::string field)
{
	if (!g_main_window)
		return false;
	bool clicked = false;
	QtHost::RunOnUIThread([field = QString::fromStdString(field), &clicked]() { clicked = g_main_window->clickStatusBarField(field); }, true);
	return clicked;
}

bool QtHost::PlaysLiveMatch()
{
	return s_netplay.has_value() && !s_netplay_replay && s_netplay->make_state_path.empty();
}

bool QtHost::PlaysNetplayReplay()
{
	return s_netplay.has_value() && s_netplay_replay;
}

bool QtHost::IsOnUIThread()
{
	QThread* ui_thread = qApp->thread();
	return (QThread::currentThread() == ui_thread);
}

bool QtHost::ShouldShowAdvancedSettings()
{
	return Host::GetBaseBoolSettingValue("UI", "ShowAdvancedSettings", false);
}

bool QtHost::ShouldCenterDisplayWindow()
{
	return s_center_display_window;
}

bool QtHost::ShouldHideSideFrames()
{
	return s_no_side_frames;
}

void QtHost::RunOnUIThread(const std::function<void()>& func, bool block /*= false*/)
{
	// main window always exists, so it's fine to attach it to that.
	QMetaObject::invokeMethod(g_main_window, "runOnUIThread", block ? Qt::BlockingQueuedConnection : Qt::QueuedConnection,
		Q_ARG(const std::function<void()>&, func));
}

bool Host::RequestResetSettings(bool folders, bool core, bool controllers, bool hotkeys, bool ui)
{
	{
		auto lock = Host::GetSettingsLock();
		VMManager::SetDefaultSettings(*s_base_settings_interface.get(), folders, core, controllers, hotkeys, ui);
	}
	Host::CommitBaseSettingChanges();

	g_emu_thread->applySettings();
	if (folders)
		g_emu_thread->updateEmuFolders();

	return true;
}

QString QtHost::GetAppNameAndVersion()
{
	return QString("PCSX2 %1").arg(BuildVersion::GitRev);
}

QString QtHost::GetAppConfigSuffix()
{
#if defined(PCSX2_DEBUG)
	return QStringLiteral(" [Debug]");
#elif defined(PCSX2_DEVBUILD)
	return QStringLiteral(" [Devel]");
#else
	// One Release build serves players and research: any run the NA2.28 app didn't start is the research PCSX2, marked as
	// the dev fork's Devel build was.
	return Host::RunByNA228App() ? QString() : QStringLiteral(" [Devel]");
#endif
}

QIcon QtHost::GetAppIcon()
{
#ifdef _WIN32
	// Each Windows program carries its own icon: the app's PCSX2 the NA2.28 artwork, and the research copy the PCSX2
	// icon its build gives it (common/vsprops/ResearchCopy.targets).
	static const QIcon icon = []() {
		QIcon result;
		for (const int size : {16, 24, 32, 48, 64, 128, 256})
		{
			const HICON handle = static_cast<HICON>(
				LoadImageW(GetModuleHandleW(nullptr), L"IDI_ICON2", IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
			if (!handle)
				continue;
			result.addPixmap(QPixmap::fromImage(QImage::fromHICON(handle)));
			DestroyIcon(handle);
		}
		return result;
	}();
	return icon;
#else
	return QIcon(QStringLiteral(":/icons/AppIcon64.png"));
#endif
}

#ifdef _WIN32
// Whether this program may run without the NA2.28 app: only the research copy, whose build marks it, may.
static bool MayRunOutsideApp()
{
	return FindResourceW(nullptr, L"NA228_STANDALONE", RT_RCDATA) != nullptr;
}
#endif

QString QtHost::GetResourcesBasePath()
{
	return QString::fromStdString(EmuFolders::Resources);
}

std::string QtHost::GetRuntimeDownloadedResourceURL(std::string_view name)
{
	return fmt::format("{}/{}", RUNTIME_RESOURCES_URL, Path::URLEncode(name));
}

bool QtHost::SaveGameSettings(SettingsInterface* sif, bool delete_if_empty)
{
	INISettingsInterface* ini = static_cast<INISettingsInterface*>(sif);
	Error error;

	// if there's no keys, just toss the whole thing out
	if (delete_if_empty && ini->IsEmpty())
	{
		INFO_LOG("Removing empty gamesettings ini {}", Path::GetFileName(ini->GetFileName()));
		if (FileSystem::FileExists(ini->GetFileName().c_str()) &&
			!FileSystem::DeleteFilePath(ini->GetFileName().c_str(), &error))
		{
			Host::ReportErrorAsync(
				TRANSLATE_SV("QtHost", "Error"),
				fmt::format(TRANSLATE_FS("QtHost", "An error occurred while deleting empty game settings:\n{}"),
					error.GetDescription()));
			return false;
		}

		return true;
	}

	// clean unused sections, stops the file being bloated
	sif->RemoveEmptySections();

	if (!sif->Save(&error))
	{
		Host::ReportErrorAsync(
			TRANSLATE_SV("QtHost", "Error"),
			fmt::format(TRANSLATE_FS("QtHost", "An error occurred while saving game settings:\n{}"), error.GetDescription()));
		return false;
	}

	return true;
}

std::optional<bool> QtHost::DownloadFile(QWidget* parent, const QString& title, std::string url, std::vector<u8>* data)
{
	static constexpr u32 HTTP_POLL_INTERVAL = 10;

	std::unique_ptr<HTTPDownloader> http = HTTPDownloader::Create(Host::GetHTTPUserAgent());
	if (!http)
	{
		QMessageBox::critical(parent, qApp->translate("EmuThread", "Error"), qApp->translate("EmuThread", "Failed to create HTTPDownloader."));
		return false;
	}

	std::optional<bool> download_result;
	const std::string::size_type url_file_part_pos = url.rfind('/');
	QtModalProgressCallback progress(parent);
	progress.GetDialog().setLabelText(
		qApp->translate("EmuThread", "Downloading %1...").arg(QtUtils::StringViewToQString(std::string_view(url).substr((url_file_part_pos != std::string::npos) ? (url_file_part_pos + 1) : 0))));
	progress.GetDialog().setWindowTitle(title);
	progress.GetDialog().setWindowIcon(GetAppIcon());
	progress.SetCancellable(true);

	http->CreateRequest(
		std::move(url), [parent, data, &download_result](s32 status_code, const std::string&, std::vector<u8> hdata) {
			if (status_code == HTTPDownloader::HTTP_STATUS_CANCELLED)
				return;

			if (status_code != HTTPDownloader::HTTP_STATUS_OK)
			{
				QMessageBox::critical(parent, qApp->translate("EmuThread", "Error"),
					qApp->translate("EmuThread", "Download failed with HTTP status code %1.").arg(status_code));
				download_result = false;
				return;
			}

			if (hdata.empty())
			{
				QMessageBox::critical(parent, qApp->translate("EmuThread", "Error"),
					qApp->translate("EmuThread", "Download failed: Data is empty.").arg(status_code));

				download_result = false;
				return;
			}

			*data = std::move(hdata);
			download_result = true;
		},
		&progress);

	// Block until completion.
	while (http->HasAnyRequests())
	{
		QApplication::processEvents(QEventLoop::AllEvents, HTTP_POLL_INTERVAL);
		http->PollRequests();
	}

	return download_result;
}

bool QtHost::DownloadFile(QWidget* parent, const QString& title, std::string url, const std::string& path)
{
	std::vector<u8> data;
	if (!DownloadFile(parent, title, std::move(url), &data).value_or(false) || data.empty())
		return false;

	// Directory may not exist. Create it.
	const std::string directory(Path::GetDirectory(path));
	if ((!directory.empty() && !FileSystem::DirectoryExists(directory.c_str()) &&
			!FileSystem::CreateDirectoryPath(directory.c_str(), true)) ||
		!FileSystem::WriteBinaryFile(path.c_str(), data.data(), data.size()))
	{
		QMessageBox::critical(parent, qApp->translate("EmuThread", "Error"),
			qApp->translate("EmuThread", "Failed to write downloaded data to file '%1'.").arg(QString::fromStdString(path)));
		return false;
	}

	return true;
}

void Host::ReportInfoAsync(const std::string_view title, const std::string_view message)
{
	if (!title.empty() && !message.empty())
		INFO_LOG("ReportInfoAsync: {}: {}", title, message);
	else if (!message.empty())
		INFO_LOG("ReportInfoAsync: {}", message);

	// Hidden, PCSX2 shows no dialog: the log has it.
	if (s_surfaceless_mode)
		return;

	QMetaObject::invokeMethod(g_main_window, "reportInfo", Qt::QueuedConnection,
		Q_ARG(const QString&, title.empty() ? QString() : QString::fromUtf8(title.data(), title.size())),
		Q_ARG(const QString&, message.empty() ? QString() : QString::fromUtf8(message.data(), message.size())));
}

void Host::ReportErrorAsync(const std::string_view title, const std::string_view message)
{
	if (!title.empty() && !message.empty())
		ERROR_LOG("ReportErrorAsync: {}: {}", title, message);
	else if (!message.empty())
		ERROR_LOG("ReportErrorAsync: {}", message);

	// Hidden, PCSX2 shows no dialog: the log has it.
	if (s_surfaceless_mode)
		return;

	QMetaObject::invokeMethod(g_main_window, "reportError", Qt::QueuedConnection,
		Q_ARG(const QString&, title.empty() ? QString() : QString::fromUtf8(title.data(), title.size())),
		Q_ARG(const QString&, message.empty() ? QString() : QString::fromUtf8(message.data(), message.size())));
}

void Host::OpenURL(const std::string_view url)
{
	QtHost::RunOnUIThread([url = QtUtils::StringViewToQString(url)]() { QtUtils::OpenURL(g_main_window, QUrl(url)); });
}

bool Host::CopyTextToClipboard(const std::string_view text)
{
	QtHost::RunOnUIThread([text = QtUtils::StringViewToQString(text)]() {
		QClipboard* clipboard = QGuiApplication::clipboard();
		if (clipboard)
			clipboard->setText(text);
	});
	return true;
}

std::string Host::GetTextFromClipboard()
{
	std::lock_guard<std::mutex> lock(s_clipboard_cache_mutex);
	return s_clipboard_cache;
}

void Host::BeginTextInput()
{
	QInputMethod* method = qApp->inputMethod();
	if (method)
		QMetaObject::invokeMethod(method, "show", Qt::QueuedConnection);
}

void Host::EndTextInput()
{
	QInputMethod* method = qApp->inputMethod();
	if (method)
		QMetaObject::invokeMethod(method, "hide", Qt::QueuedConnection);
}

std::optional<WindowInfo> Host::GetTopLevelWindowInfo()
{
	std::optional<WindowInfo> ret;
	QMetaObject::invokeMethod(g_main_window, &MainWindow::getWindowInfo, Qt::BlockingQueuedConnection, &ret);
	return ret;
}

void Host::OnInputDeviceConnected(const std::string_view identifier, const std::string_view device_name, bool announce)
{
	emit g_emu_thread->onInputDeviceConnected(identifier.empty() ? QString() : QString::fromUtf8(identifier.data(), identifier.size()),
		device_name.empty() ? QString() : QString::fromUtf8(device_name.data(), device_name.size()));


	if (announce && (VMManager::HasValidVM() || g_emu_thread->isRunningFullscreenUI()))
	{
		Host::AddIconOSDMessage(fmt::format("controller_connected_{}", identifier), ICON_FA_GAMEPAD,
			fmt::format(TRANSLATE_FS("QtHost", "Controller {} connected."), identifier),
			Host::OSD_INFO_DURATION);
	}
}

void Host::OnInputDeviceDisconnected(const InputBindingKey key, const std::string_view identifier)
{
	emit g_emu_thread->onInputDeviceDisconnected(identifier.empty() ? QString() : QString::fromUtf8(identifier.data(), identifier.size()));

	if (VMManager::GetState() == VMState::Running && Host::GetBoolSettingValue("UI", "PauseOnControllerDisconnection", false) &&
		InputManager::HasAnyBindingsForSource(key))
	{
		std::string message =
			fmt::format(TRANSLATE_FS("QtHost", "System paused because controller {} was disconnected."), identifier);
		Host::RunOnCPUThread([message = QString::fromStdString(message)]() {
			VMManager::SetPaused(true);

			// has to be done after pause, otherwise pause message takes precedence
			emit g_emu_thread->statusMessage(message);
		});
		Host::AddIconOSDMessage(fmt::format("controller_connected_{}", identifier), ICON_FA_GAMEPAD, std::move(message),
			Host::OSD_WARNING_DURATION);
	}
	else if (VMManager::HasValidVM() || g_emu_thread->isRunningFullscreenUI())
	{
		Host::AddIconOSDMessage(fmt::format("controller_connected_{}", identifier), ICON_FA_GAMEPAD,
			fmt::format(TRANSLATE_FS("QtHost", "Controller {} disconnected."), identifier),
			Host::OSD_INFO_DURATION);
	}
}

void Host::SetMouseMode(bool relative_mode, bool hide_cursor)
{
	emit g_emu_thread->onMouseModeRequested(relative_mode, hide_cursor);
}

void Host::SetMouseLock(bool state)
{
	emit g_emu_thread->onMouseLockRequested(state);
}

void QtHost::LockVMWithDialog()
{
	s_vm_locked_with_dialog++;
}

void QtHost::UnlockVMWithDialog()
{
	s_vm_locked_with_dialog--;
}

namespace
{
	class QtHostProgressCallback final : public BaseProgressCallback
	{
	public:
		QtHostProgressCallback();
		~QtHostProgressCallback() override;

		__fi const std::string& GetName() const { return m_name; }

		void PushState() override;
		void PopState() override;

		bool IsCancelled() const override;

		void SetCancellable(bool cancellable) override;
		void SetTitle(const char* title) override;
		void SetStatusText(const char* text) override;
		void SetProgressRange(u32 range) override;
		void SetProgressValue(u32 value) override;

		void DisplayError(const char* message) override;
		void DisplayWarning(const char* message) override;
		void DisplayInformation(const char* message) override;
		void DisplayDebugMessage(const char* message) override;

		void ModalError(const char* message) override;
		bool ModalConfirmation(const char* message) override;
		void ModalInformation(const char* message) override;

		void SetCancelled();

	private:
		struct SharedData
		{
			QProgressDialog* dialog = nullptr;
			QString init_title;
			QString init_status_text;
			std::atomic_bool cancelled{false};
			bool cancellable = true;
			bool was_fullscreen = false;
		};

		void EnsureHasData();
		static void EnsureDialogVisible(const std::shared_ptr<SharedData>& data);
		void Redraw(bool force);

		std::string m_name;
		std::shared_ptr<SharedData> m_data;
		int m_last_progress_percent = -1;
	};
} // namespace

QtHostProgressCallback::QtHostProgressCallback()
	: BaseProgressCallback()
{
}

QtHostProgressCallback::~QtHostProgressCallback()
{
	if (m_data)
	{
		QtHost::RunOnUIThread([data = m_data]() {
			if (!data->dialog)
				return;

			data->dialog->close();
			delete data->dialog;
			if (data->was_fullscreen)
				g_emu_thread->setFullscreen(true, false);
		});
	}
}

void QtHostProgressCallback::PushState()
{
	BaseProgressCallback::PushState();
}

void QtHostProgressCallback::PopState()
{
	BaseProgressCallback::PopState();
	Redraw(true);
}

void QtHostProgressCallback::SetCancellable(bool cancellable)
{
	BaseProgressCallback::SetCancellable(cancellable);
	EnsureHasData();
	m_data->cancellable = cancellable;
}

void QtHostProgressCallback::SetTitle(const char* title)
{
	EnsureHasData();
	QtHost::RunOnUIThread([data = m_data, title = QString::fromUtf8(title)]() {
		if (data->dialog)
			data->dialog->setWindowTitle(title);
		else
			data->init_title = title;
	});
}

void QtHostProgressCallback::SetStatusText(const char* text)
{
	BaseProgressCallback::SetStatusText(text);

	EnsureHasData();
	QtHost::RunOnUIThread([data = m_data, text = QString::fromUtf8(text)]() {
		if (data->dialog)
			data->dialog->setLabelText(text);
		else
			data->init_status_text = text;
	});
}

void QtHostProgressCallback::SetProgressRange(u32 range)
{
	u32 last_range = m_progress_range;

	BaseProgressCallback::SetProgressRange(range);

	if (m_progress_range != last_range)
		Redraw(false);
}

void QtHostProgressCallback::SetProgressValue(u32 value)
{
	u32 lastValue = m_progress_value;

	BaseProgressCallback::SetProgressValue(value);

	if (m_progress_value != lastValue)
		Redraw(false);
}

void QtHostProgressCallback::Redraw(bool force)
{
	const int percent = static_cast<int>((static_cast<float>(m_progress_value) / static_cast<float>(m_progress_range)) * 100.0f);
	if (percent == m_last_progress_percent && !force)
		return;

	// If this is the emu uthread, we need to process the un-fullscreen message.
	if (g_emu_thread->isOnEmuThread())
		Host::PumpMessagesOnCPUThread();

	m_last_progress_percent = percent;
	EnsureHasData();
	QtHost::RunOnUIThread([data = m_data, percent]() {
		EnsureDialogVisible(data);
		data->dialog->setValue(percent);
	});
}

void QtHostProgressCallback::DisplayError(const char* message)
{
	Console.Error(message);
	Host::ReportErrorAsync("Error", message);
}

void QtHostProgressCallback::DisplayWarning(const char* message)
{
	Console.Warning(message);
}

void QtHostProgressCallback::DisplayInformation(const char* message)
{
	Console.WriteLn(message);
}

void QtHostProgressCallback::DisplayDebugMessage(const char* message)
{
	DevCon.WriteLn(message);
}

void QtHostProgressCallback::ModalError(const char* message)
{
	Console.Error(message);
	Host::ReportErrorAsync("Error", message);
}

bool QtHostProgressCallback::ModalConfirmation(const char* message)
{
	return false;
}

void QtHostProgressCallback::ModalInformation(const char* message)
{
	Console.WriteLn(message);
}

void QtHostProgressCallback::SetCancelled()
{
	// not done here
}

bool QtHostProgressCallback::IsCancelled() const
{
	return m_data && m_data->cancelled.load(std::memory_order_acquire);
}

void QtHostProgressCallback::EnsureHasData()
{
	if (!m_data)
		m_data = std::make_shared<SharedData>();
}

void QtHostProgressCallback::EnsureDialogVisible(const std::shared_ptr<SharedData>& data)
{
	pxAssert(data);
	if (data->dialog)
		return;

	data->was_fullscreen = g_emu_thread->isFullscreen();
	if (data->was_fullscreen)
		g_emu_thread->setFullscreen(false, true);

	data->dialog = new QProgressDialog(data->init_status_text,
		data->cancellable ? qApp->translate("QtHost", "Cancel") : QString(),
		0, 100, g_main_window);
	if (data->cancellable)
	{
		data->dialog->connect(data->dialog, &QProgressDialog::canceled,
			[data]() { data->cancelled.store(true, std::memory_order_release); });
	}
	data->dialog->setWindowIcon(QtHost::GetAppIcon());
	data->dialog->setMinimumWidth(400);
	data->dialog->show();
	data->dialog->raise();
	data->dialog->activateWindow();
	if (!data->init_title.isEmpty())
	{
		data->dialog->setWindowTitle(data->init_title);
		data->init_title = QString();
	}
}

std::unique_ptr<ProgressCallback> Host::CreateHostProgressCallback()
{
	return std::make_unique<QtHostProgressCallback>();
}

//////////////////////////////////////////////////////////////////////////
// Hotkeys
//////////////////////////////////////////////////////////////////////////

// clang-format off
BEGIN_HOTKEY_LIST(g_host_hotkeys)
{"RecenterDisplay", TRANSLATE_NOOP("Hotkeys", "Navigation"), TRANSLATE_NOOP("Hotkeys", "Recenter Display"),
	[](s32 pressed) {
		if (pressed == 0 && g_emu_thread && !g_emu_thread->isFullscreen())
			QMetaObject::invokeMethod(g_main_window, "recenterWindow", Qt::QueuedConnection);
	}, "Keyboard/Control & Keyboard/W"},
#define DEFINE_GAME_LIST_HOTKEY(name, label, binding) \
	{name, TRANSLATE_NOOP("Hotkeys", "Game List"), label, nullptr, binding},
DEFINE_GAME_LIST_HOTKEY("GameListRescan", TRANSLATE_NOOP("Hotkeys", "Rescan All Games"), "Keyboard/Control & Keyboard/R")
DEFINE_GAME_LIST_HOTKEY("GameListSearch", TRANSLATE_NOOP("Hotkeys", "Search"), "Keyboard/Control & Keyboard/F")
DEFINE_GAME_LIST_HOTKEY("GameListRename", TRANSLATE_NOOP("Hotkeys", "Rename File"), "Keyboard/F2")
DEFINE_GAME_LIST_HOTKEY("GameListDelete", TRANSLATE_NOOP("Hotkeys", "Delete File"), "Keyboard/Delete")
DEFINE_GAME_LIST_HOTKEY("GameListCopyFileName", TRANSLATE_NOOP("Hotkeys", "Copy File Name"), "Keyboard/Control & Keyboard/C")
DEFINE_GAME_LIST_HOTKEY("GameListZoomIn", TRANSLATE_NOOP("Hotkeys", "Zoom In (Grid View)"), "Keyboard/Control & Keyboard/Plus")
DEFINE_GAME_LIST_HOTKEY("GameListZoomOut", TRANSLATE_NOOP("Hotkeys", "Zoom Out (Grid View)"), "Keyboard/Control & Keyboard/Minus")
#undef DEFINE_GAME_LIST_HOTKEY
DEFINE_HOTKEY("Mute", TRANSLATE_NOOP("Hotkeys", "Audio"), TRANSLATE_NOOP("Hotkeys", "Toggle Mute"), [](s32 pressed) {
	// Mutes like the status bar mute button, so the choice is saved.
	if (!pressed && VMManager::HasValidVM())
		QMetaObject::invokeMethod(g_main_window, "toggleMute", Qt::QueuedConnection);
})
END_HOTKEY_LIST()
// clang-format on


//////////////////////////////////////////////////////////////////////////
// Interface Stuff
//////////////////////////////////////////////////////////////////////////

static void SignalHandler(int signal)
{
	// First try the normal (graceful) shutdown/exit.
	static bool graceful_shutdown_attempted = false;
	if (!graceful_shutdown_attempted && g_main_window)
	{
		std::fprintf(stderr, "Received CTRL+C, attempting graceful shutdown. Press CTRL+C again to force.\n");
		graceful_shutdown_attempted = true;

		// This could be a bit risky invoking from a signal handler... hopefully it's okay.
		QMetaObject::invokeMethod(g_main_window, "requestExit", Qt::QueuedConnection, Q_ARG(bool, false));
		return;
	}

	std::signal(signal, SIG_DFL);

	// MacOS is missing std::quick_exit() despite it being C++11...
#ifndef __APPLE__
	std::quick_exit(1);
#else
	_Exit(1);
#endif
}

#ifdef _WIN32

static BOOL WINAPI ConsoleCtrlHandler(DWORD dwCtrlType)
{
	if (dwCtrlType != CTRL_C_EVENT)
		return FALSE;

	SignalHandler(SIGTERM);
	return TRUE;
}

#endif

void QtHost::HookSignals()
{
	std::signal(SIGINT, SignalHandler);
	std::signal(SIGTERM, SignalHandler);

#if defined(_WIN32)
	SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
#elif defined(__linux__)
	// Ignore SIGCHLD by default on Linux, since we kick off aplay asynchronously.
	struct sigaction sa_chld = {};
	sigemptyset(&sa_chld.sa_mask);
	sa_chld.sa_flags = SA_SIGINFO | SA_RESTART | SA_NOCLDSTOP | SA_NOCLDWAIT;
	sigaction(SIGCHLD, &sa_chld, nullptr);
#endif
}

void QtHost::InitializeEarlyConsole()
{
	Log::SetConsoleOutputLevel(LOGLEVEL_DEBUG);
}

void QtHost::PrintCommandLineVersion()
{
	InitializeEarlyConsole();
	std::fprintf(stderr, "%s\n", (GetAppNameAndVersion() + GetAppConfigSuffix()).toUtf8().constData());
	std::fprintf(stderr, "https://pcsx2.net/\n");
	std::fprintf(stderr, "\n");
}

void QtHost::PrintCommandLineHelp(const std::string_view progname)
{
	PrintCommandLineVersion();
	fmt::print(stderr, "Usage: {} [parameters] [--] [boot filename]\n", progname);
	std::fprintf(stderr, "\n");
	std::fprintf(stderr, "  -help: Displays this information and exits.\n");
	std::fprintf(stderr, "  -version: Displays version information and exits.\n");
	std::fprintf(stderr, "  -batch: Enables batch mode (exits after shutting down).\n");
	std::fprintf(stderr, "  -nogui: Hides main window while running (implies batch mode).\n");
	std::fprintf(stderr, "  -surfaceless: Runs emulation without creating or activating a window and opens no controllers (implies batch mode).\n");
	std::fprintf(stderr, "  -na228-app: Run by the NA2.28 app (implies batch mode): without -nogui, the game shows in the main window,\n"
						 "    with its toolbar and status bar but no menu bar, once it runs; the windows and menus keep to what\n"
						 "    NA228's players use.\n");
	std::fprintf(stderr, "  -agent-replay: Starts a read-only input recording paused and surfaceless for PINE analysis.\n");
	std::fprintf(stderr, "  -mute: Mutes audio output for this process without changing persistent settings.\n");
	std::fprintf(stderr, "  -read-only-settings: Prevents settings INI writes for this process.\n");
	std::fprintf(stderr, "  -setting <Section>/<Key>=<Value>: Overrides a setting for this process, ahead of game settings. May be repeated; the last value wins.\n");
	std::fprintf(stderr, "  -discard-memory-card-writes: Reports memory card writes as successful without changing card contents.\n");
	std::fprintf(stderr, "  -volatile-memory-card: Keeps file card changes in RAM for the life of the process; folder card changes stay in memory and are dropped when the card is closed or reindexed (game boot or emulation stop).\n");
	std::fprintf(stderr, "  -memory-card <path|none>: Uses an existing card file as a file card or folder card as a folder card in port 1, or disconnects all slots with none for this process.\n");
	std::fprintf(stderr, "                            Does not change persistent settings; none is case-insensitive.\n");
	std::fprintf(stderr, "  -savestate-folder <path>: Saves and loads every savestate in this folder, created if missing, for this process.\n");
	std::fprintf(stderr, "  -textures-folder <path>: Dumps and loads replacement textures in this folder, created if missing, for this process.\n");
	std::fprintf(stderr, "  -input-recording-folder <path>: Uses this InputRecordings folder for this process; creates it only when writing a recording.\n");
	std::fprintf(stderr, "  -pnach <path>: Uses supplied PNACH files in order instead of automatic CRC-PNACH loading. May be repeated.\n");
	std::fprintf(stderr, "  -pnach-line <line>: Appends an executable PNACH line after file-based PNACHs. May be repeated.\n");
	std::fprintf(stderr, "  -portable: Force enable portable mode to store data in local PCSX2 path instead of the default configuration path. Overrides '-datapath'.\n");
	std::fprintf(stderr, "  -datapath <path>: Specify the directory to be used for all application data. Overrides a portable.txt beside the program.\n");
	std::fprintf(stderr, "  -pine-port <port>: Override the PINE TCP port for this process without changing persistent settings.\n");
	std::fprintf(stderr, "  -elf <file>: Overrides the boot ELF with the specified filename.\n");
	std::fprintf(stderr, "  -gameargs <string>: passes the specified quoted space-delimited string of launch arguments.\n");
	std::fprintf(stderr, "  -disc <path>: Uses the specified host DVD drive as a source.\n");
	std::fprintf(stderr, "  -logfile <path>: Writes the application log to path instead of emulog.txt.\n");
	std::fprintf(stderr, "  -bios: Starts the BIOS (System Menu/OSDSYS).\n");
	std::fprintf(stderr, "  -fastboot: Force fast boot for provided filename.\n");
	std::fprintf(stderr, "  -slowboot: Force slow boot for provided filename.\n");
	std::fprintf(stderr, "  -state <index>: Loads specified save state by index.\n");
	std::fprintf(stderr, "  -statefile <filename>: Loads state from the specified filename.\n");
	std::fprintf(stderr, "  -input-recording <path>: Replays read-only without captures from an exact absolute path or a path relative to the primary InputRecordings folder.\n");
	std::fprintf(stderr, "  -input-recording-capture-directory <path>: Sets the root directory for replay marker captures.\n");
	std::fprintf(stderr, "  -input-recording-capture-mode <full|screenshots|savestates>: Enables L3+R3 marker capture with both outputs, screenshots only, or savestates only.\n");
	std::fprintf(stderr, "  -input-recording-capture-markers <spec>: Captures only the specified 1-based marker numbers and ranges (for example, 1,3-5).\n");
	std::fprintf(stderr, "  -input-recording-video <path.mkv>: Writes video and audio with the configured capture settings during power-on replay.\n");
	std::fprintf(stderr, "  -input-recording-video-frames <first>-<last>: Selects an inclusive range of recording frame counters (0..total), then shuts down.\n");
	std::fprintf(stderr, "  -capture-script <script>: Runs semicolon-separated wait/run/hold/capture/stop/hook/updates/at statements from power-on.\n");
	std::fprintf(stderr, "  -input-recording-create <path>: Creates at an exact absolute path or a path relative to the primary InputRecordings folder.\n");
	std::fprintf(stderr, "  -fullscreen: Enters fullscreen mode immediately after starting.\n");
	std::fprintf(stderr, "  -nofullscreen: Prevents fullscreen mode from triggering if enabled.\n");
	std::fprintf(stderr, "  -centered-window: Fits the window to the presented game image without borders and centers it at approximately 1024x768, independent of display scaling.\n");
	std::fprintf(stderr, "  -no-recenter: Does not recenter the window on game start or aspect-ratio change, whatever the Recenter Window On Aspect Change setting says.\n");
	std::fprintf(stderr, "  -no-side-frames: Draws the main window over its left, right and bottom frames, keeping the title bar (Windows), so tiled windows meet edge to edge.\n");
	std::fprintf(stderr, "  -bigpicture: Forces PCSX2 to use the Big Picture mode (useful for controller-only and couch play).\n");
	std::fprintf(stderr, "  -earlyconsolelog: Forces logging of early console messages to console.\n");
	std::fprintf(stderr, "  -testconfig: Initializes configuration and checks version, then exits.\n");
	std::fprintf(stderr, "  -setupwizard: Forces initial setup wizard to run.\n");
	std::fprintf(stderr, "  -debugger: Open debugger and break on entry point.\n");
	std::fprintf(stderr, "  -turbo: Enters turbo (fast forward) mode after starting.\n");
	std::fprintf(stderr, "  -unlimited: Enters unlimited (fast forward) mode after starting.\n");
	std::fprintf(stderr, "  -netplay-host <code>: Hosts the game given in the netplay room with this code, which the\n"
						 "    matchmaking server opened; you are player 1.\n");
	std::fprintf(stderr, "  -netplay-join <code>: Joins the netplay room with this code on the game given; you are player 2.\n");
	std::fprintf(stderr, "  -netplay-room-timing <minimum>,<cap>: Set the app room's minimum delay and rollback limit.\n"
						 "    Both peers choose a fixed delay from ping before boot (minimum 0 to %u, limit 1 to %u).\n",
		Netplay::LiveTiming::MAX_DELAY, RollbackCore::CAPACITY);
	std::fprintf(stderr, "  -netplay-delay <frames>: In a live development match, set input delay (0 to %u, default %u).\n",
		Netplay::LiveTiming::MAX_DELAY, Netplay::LiveTiming::Development().delay);
	std::fprintf(stderr, "  -netplay-rollback <frames>: In a live development match, set the rollback limit (1 to %u, default %u).\n",
		RollbackCore::CAPACITY, Netplay::LiveTiming{}.cap);
	std::fprintf(stderr, "  -netplay-lag <ms> [-netplay-jitter <ms>]: For tests, holds every packet from the other PC this\n"
						 "    long, plus up to the jitter more at random.\n");
	std::fprintf(stderr, "  -netplay-stall <ms>: For tests, the answers to this PC's relay-login request and to its connection\n"
						 "    details come no sooner than this long after its first request for each, as when requests stall.\n");
	std::fprintf(stderr, "  -netplay-relay-only: For tests, with both PCs given it, the two connect through the relay, as when\n"
						 "    their routers block a direct connection.\n");
	std::fprintf(stderr, "  -netplay-held <hex>: For tests, pad 1 holds this pad state, 18 bytes as PINE's 0x81 takes them,\n"
						 "    when the match's console starts.\n");
	std::fprintf(stderr, "  -netplay-record <file>: Records the match into this PCSX2 input recording, its sync checks in\n"
						 "    <file>.sync. For inputs.p2m2, uses checks.sync and a separate -netplay-state on playback.\n");
	std::fprintf(stderr, "  -netplay-replay <file>: Plays back a recorded match on the game given, as it went, and ends it\n"
						 "    where a sync check differs.\n");
	std::fprintf(stderr, "  -netplay-digest <file>: With -netplay-replay, writes a line at every frame boundary: the frame, then a\n"
						 "    hash of each part of the console's state.\n");
	std::fprintf(stderr, "  -netplay-digest-detail <frame>: With -netplay-digest, also writes <file>.<frame>.blocks at that frame,\n"
						 "    a hash of each 64 KB block of EE and IOP RAM.\n");
	std::fprintf(stderr, "  -netplay-test restore: With -netplay-replay and -netplay-digest, save and restore every input frame.\n");
	std::fprintf(stderr, "  -netplay-test rollback=<cap>,<seed>: With -netplay-replay and -netplay-digest, correct wrong inputs\n"
						 "    at every frame, sweeping depths 1 through cap (at most %u).\n", RollbackCore::CAPACITY);
	std::fprintf(stderr, "  -netplay-test <mode>=<value>: With -netplay-replay, a rollback proof test: caches=<seed> clears every\n"
						 "    recompiler cache at the frame boundaries the seed picks. caches=<seed>,<odds>,<parts> picks one\n"
						 "    boundary in <odds>, 60 unless given, and clears the caches <parts> names, a letter each: e the EE's\n"
						 "    with its page tracking, b the EE's blocks alone, i the IOP's, v the VUs' and the VIF unpacker's.\n"
						 "    A capital E, I or V has that recompiler empty its cache as when its code buffer is full, inside\n"
						 "    a frame: the EE and the IOP at one compile in <odds>, microVU at one program's end in <odds>.\n"
						 "    An unknown mode is an error.\n");
	std::fprintf(stderr, "  -netplay-video-probe <width> <height> <30|60> <h264_kbps> <hevc_kbps> <av1_kbps>:\n"
						 "    Reports MP4 encoders for this size and rate. Requires -surfaceless without a game.\n");
	std::fprintf(stderr, "  -netplay-video <file.mp4> <width> <height> <30|60> <kbps> <auto|gpu|cpu> [h264|hevc|av1]:\n"
						 "    Exports -netplay-replay with -surfaceless at 720p, 1080p, 1440p or 2160p.\n");
	std::fprintf(stderr, "  -netplay-state <file>: Starts a hosted or joined match from this savestate, or supplies the\n"
						 "    original match state for -netplay-replay (including video export).\n");
	std::fprintf(stderr, "  -netplay-make-state <script> <file>: Boots the game given as a match boots, plays player 1's input\n"
						 "    from the script, saves the state to the file at the frame the script says, and quits.\n");
	std::fprintf(stderr, "  -netplay-players <player 1> <player 2>: For the host, the two players' names, which the game draws in\n"
						 "    place of the HUD's character names; the guest and the recording take them from the host.\n");
	std::fprintf(stderr, "  -na228-fast-start <state>: Starts the game given from this state in place of booting, as NA228's fast start\n"
						 "    does: the console's clock comes from the PC, the memory cards stay in, and nothing says a state loaded.\n");
	std::fprintf(stderr, "  -input-record <file>: Records the game given, from power-on, into this PCSX2 input recording.\n");
	std::fprintf(stderr, "  -input-play <file>: Plays this PCSX2 input recording back on the game given, from power-on.\n");
	std::fprintf(stderr, "  -controller-settings: Opens only the controller window, on the controller mappings; closing it quits.\n");
	std::fprintf(stderr, "  -hotkey-settings: Opens only the controller window, on the hotkeys; closing it quits.\n");
	std::fprintf(stderr, "  -na228-language <en|pt>: Outside netplay, the game starts in this language, which 228.BIN's header\n"
						 "    gives the mod, unless a save holds one; the first-boot language screen never opens.\n");
	std::fprintf(stderr, "  -na228-players <player 1> <player 2>: Outside netplay, the battle HUD shows these names in place of the\n"
						 "    characters', as in an online match, converted as the netplay host converts its players' names.\n");
	std::fprintf(stderr, "  -na228-controls <csv>: 10 comma-separated action IDs (0..11, excluding 5, no duplicate non-zero) and\n"
						 "    vibration (0 or 1) for the local player's in-game control scheme (P1 offline, or host P1 / guest P2 in netplay).\n");
	std::fprintf(stderr, "  -na228-owner <window handle>: With -controller-settings or -hotkey-settings, on Windows, the window\n"
						 "    with this handle owns the controller window and is disabled while it is open; it is enabled again as\n"
						 "    the controller window closes, so it gets the focus back.\n");
	std::fprintf(stderr, "  -list-audio-devices <file>: Writes the audio output devices to this file, a line each,\n"
						 "    the device's name and the name to show separated by a tab, and quits.\n");
	std::fprintf(stderr, "  -turbo-for <seconds>: Uses turbo mode for the specified duration after each game starts.\n");
	std::fprintf(stderr, "  -unlimited-for <seconds>: Uses unlimited mode for the specified duration after each game starts.\n");
	std::fprintf(stderr, "  -unlimited-for-frames <frames>: Uses unlimited mode for the specified emulated frames after each game starts.\n");
#ifdef ENABLE_RAINTEGRATION
	std::fprintf(stderr, "  -raintegration: Use RAIntegration instead of built-in achievement support.\n");
#endif
	std::fprintf(stderr, "  --: Signals that no more arguments will follow and the remaining\n"
						 "    parameters make up the filename. Use when the filename contains\n"
						 "    spaces or starts with a dash.\n");
	std::fprintf(stderr, "\n");
}

std::shared_ptr<VMBootParameters>& QtHost::AutoBoot(std::shared_ptr<VMBootParameters>& autoboot)
{
	if (!autoboot)
		autoboot = std::make_shared<VMBootParameters>();

	return autoboot;
}

bool QtHost::ParseCommandLineOptions(const QStringList& args, std::shared_ptr<VMBootParameters>& autoboot)
{
	bool no_more_args = false;
	bool explicit_discard_memory_card_writes = false;

	if (args.empty())
	{
		// Nothing to do here.
		return true;
	}

	// Hidden, the log has whatever the arguments get wrong, wherever -logfile stands among them.
	if (s_surfaceless_mode)
	{
		const auto logfile = std::find(std::next(args.begin()), args.end(), QStringLiteral("-logfile"));
		if (logfile != args.end() && std::next(logfile) != args.end())
			VMManager::Internal::SetFileLogPath(std::next(logfile)->toStdString());
	}

	for (auto it = std::next(args.begin()); it != args.end(); ++it)
	{
		if (!no_more_args)
		{
#define CHECK_ARG(str) (*it == str)
#define CHECK_ARG_PARAM(str) (*it == str && std::next(it) != args.end())

			if (CHECK_ARG(QStringLiteral("-help")))
			{
				PrintCommandLineHelp(args.front().toStdString());
				return false;
			}
			else if (CHECK_ARG(QStringLiteral("-version")))
			{
				PrintCommandLineVersion();
				return false;
			}
			else if (CHECK_ARG(QStringLiteral("-batch")))
			{
				s_batch_mode = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-nogui")))
			{
				s_batch_mode = true;
				s_nogui_mode = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-surfaceless")))
			{
				s_batch_mode = true;
				s_nogui_mode = true;
				s_surfaceless_mode = true;
				InputManager::SetPhysicalInputDisabled(true);
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-na228-app")))
			{
				s_batch_mode = true;
				s_na228_app = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-agent-replay")))
			{
				s_agent_replay_mode = true;
				s_batch_mode = true;
				s_nogui_mode = true;
				s_surfaceless_mode = true;
				InputManager::SetPhysicalInputDisabled(true);
				VMManager::Internal::SetOutputMutedOverride(true);
				VMManager::Internal::SetPINEEnabledOverride(true);
				INISettingsInterface::SetSaveSuppressed(true);
				MemcardBusy::SetWriteDiscardMode(true);
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-mute")))
			{
				VMManager::Internal::SetOutputMutedOverride(true);
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-read-only-settings")))
			{
				INISettingsInterface::SetSaveSuppressed(true);
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-setting")))
			{
				Error error;
				if (++it == args.end())
				{
					std::fprintf(stderr, "-setting requires <Section>/<Key>=<Value>.\n");
					return false;
				}
				if (!Host::Internal::SetCommandLineSetting(it->toStdString(), &error))
				{
					fmt::print(stderr, "Invalid -setting argument '{}': {}\n", it->toStdString(), error.GetDescription());
					return false;
				}
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-discard-memory-card-writes")))
			{
				explicit_discard_memory_card_writes = true;
				MemcardBusy::SetWriteDiscardMode(true);
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-volatile-memory-card")))
			{
				FileMcd_SetVolatileMode(true);
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-memory-card")))
			{
				const QString value = *(++it);
				if (value.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0)
				{
					VMManager::Internal::SetMemoryCardsDisconnected();
					continue;
				}

				const QFileInfo path(value);
				if (!path.isFile() && !path.isDir())
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Memory card does not exist: %1").arg(path.absoluteFilePath()));
					return false;
				}

				VMManager::Internal::SetMemoryCardOverride(
					QDir::toNativeSeparators(path.absoluteFilePath()).toStdString());
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-pnach")))
			{
				if (++it == args.end())
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("-pnach requires a file path."));
					return false;
				}
				const QFileInfo path(*it);
				if (!path.isFile())
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("PNACH file does not exist: %1").arg(path.absoluteFilePath()));
					return false;
				}

				const std::string absolute_path = QDir::toNativeSeparators(path.absoluteFilePath()).toStdString();
				if (!Patch::AddPnachOverridePath(absolute_path))
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Could not use PNACH file: %1").arg(path.absoluteFilePath()));
					return false;
				}
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-pnach-line")))
			{
				if (++it == args.end())
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("-pnach-line requires an executable PNACH line."));
					return false;
				}

				if (!Patch::AddPnachLine(it->toStdString()))
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Invalid PNACH line: %1").arg(*it));
					return false;
				}
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-portable")))
			{
				EmuConfig.IsPortableMode = true;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-datapath")))
			{
				std::string path = (++it)->toStdString();
				EmuConfig.CustomDataPath = path;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-savestate-folder")))
			{
				const std::string path = QDir::toNativeSeparators(QFileInfo(*(++it)).absoluteFilePath()).toStdString();
				Error error;
				if (!FileSystem::CreateDirectoryPath(path.c_str(), true, &error))
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Failed to create savestate folder %1: %2")
							.arg(QString::fromStdString(path))
							.arg(QString::fromStdString(error.GetDescription())));
					return false;
				}

				EmuFolders::SetSavestatesOverride(path);
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-textures-folder")))
			{
				const std::string path = QDir::toNativeSeparators(QFileInfo(*(++it)).absoluteFilePath()).toStdString();
				Error error;
				if (!FileSystem::CreateDirectoryPath(path.c_str(), true, &error))
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Failed to create textures folder %1: %2")
							.arg(QString::fromStdString(path))
							.arg(QString::fromStdString(error.GetDescription())));
					return false;
				}

				EmuFolders::SetTexturesOverride(path);
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-input-recording-folder")))
			{
				const QString path = *(++it);
				if (path.isEmpty())
				{
					std::fprintf(stderr, "Input recording folder must not be empty.\n");
					return false;
				}
				EmuFolders::SetInputRecordingsOverride(
					QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()).toStdString());
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-pine-port")))
			{
				bool ok = false;
				const int port = (++it)->toInt(&ok);
				if (!ok || port < 1024 || port > 65535)
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("PINE port must be an integer between 1024 and 65535."));
					return false;
				}

				VMManager::Internal::SetPINEPortOverride(port);
				s_pine_port_overridden = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-fastboot")))
			{
				AutoBoot(autoboot)->fast_boot = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-slowboot")))
			{
				AutoBoot(autoboot)->fast_boot = false;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-state")))
			{
				AutoBoot(autoboot)->state_index = (++it)->toInt();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-statefile")))
			{
				AutoBoot(autoboot)->save_state = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-input-recording")))
			{
				const std::string filename = (++it)->toStdString();
				if (!EmuFolders::IsInputRecordingPathValid(filename))
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Input recording path must be absolute or a valid relative path inside the primary InputRecordings folder."));
					return false;
				}
				AutoBoot(autoboot)->input_recording = filename;
				AutoBoot(autoboot)->create_input_recording = false;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-input-recording-capture-directory")))
			{
				AutoBoot(autoboot)->input_recording_capture_directory = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-input-recording-capture-mode")))
			{
				const std::optional<InputRecordingCaptureMode> mode =
					ParseInputRecordingCaptureMode((++it)->toStdString());
				if (!mode.has_value())
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Input recording capture mode must be 'full', 'screenshots', or 'savestates'."));
					return false;
				}
				AutoBoot(autoboot)->input_recording_capture_mode = mode.value();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-input-recording-capture-markers")))
			{
				std::optional<InputRecordingCaptureMarkerRanges> markers =
					ParseInputRecordingCaptureMarkers((++it)->toStdString());
				if (!markers.has_value())
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Input recording capture markers must be a comma-separated list of positive marker numbers or ascending ranges (for example, '1,3-5')."));
					return false;
				}
				AutoBoot(autoboot)->input_recording_capture_markers = std::move(markers.value());
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-input-recording-video")))
			{
				const std::string path = (++it)->toStdString();
				if (path.empty() || !StringUtil::compareNoCase(Path::GetExtension(path), "mkv"))
				{
					std::fprintf(stderr, "Input recording video path must name an .mkv file.\n");
					return false;
				}
				AutoBoot(autoboot)->input_recording_video = path;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-capture-script")))
			{
				if (std::next(it) == args.end())
				{
					std::fprintf(stderr, "Capture script requires a script argument.\n");
					return false;
				}
				std::string error;
				if (s_capture_script_requested || !CaptureScript::Runtime::Configure((++it)->toStdString(), &error))
				{
					std::fprintf(stderr, "Capture script parse error: %s\n", s_capture_script_requested ? "option specified twice" : error.c_str());
					return false;
				}
				s_capture_script_requested = true;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-input-recording-video-frames")))
			{
				const auto frames = ParseInputRecordingVideoFrames((++it)->toStdString());
				if (!frames)
				{
					std::fprintf(stderr, "Input recording video frames must be an inclusive first-last range of nonnegative frame counters.\n");
					return false;
				}
				AutoBoot(autoboot)->input_recording_video_frames = frames;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-input-recording-create")))
			{
				const std::string filename = (++it)->toStdString();
				if (!EmuFolders::IsInputRecordingPathValid(filename))
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Input recording creation path must be absolute or a valid relative path inside the primary InputRecordings folder."));
					return false;
				}
				AutoBoot(autoboot)->input_recording = filename;
				AutoBoot(autoboot)->create_input_recording = true;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-elf")))
			{
				AutoBoot(autoboot)->elf_override = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-gameargs")))
			{
				EmuConfig.CurrentGameArgs = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-disc")))
			{
				AutoBoot(autoboot)->source_type = CDVD_SourceType::Disc;
				AutoBoot(autoboot)->filename = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-logfile")))
			{
				VMManager::Internal::SetFileLogPath((++it)->toStdString());
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-bios")))
			{
				AutoBoot(autoboot)->source_type = CDVD_SourceType::NoDisc;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-fullscreen")))
			{
				AutoBoot(autoboot)->fullscreen = true;
				s_start_fullscreen = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-nofullscreen")))
			{
				AutoBoot(autoboot)->fullscreen = false;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-centered-window")))
			{
				s_center_display_window = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-no-recenter")))
			{
				s_no_recenter = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-no-side-frames")))
			{
				s_no_side_frames = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-earlyconsolelog")))
			{
				InitializeEarlyConsole();
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-bigpicture")))
			{
				s_start_big_picture_mode = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-testconfig")))
			{
				s_test_config_and_exit = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-setupwizard")))
			{
				s_run_setup_wizard = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-debugger")))
			{
				s_boot_and_debug = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-updatecleanup")))
			{
				s_cleanup_after_update = AutoUpdaterDialog::isSupported();
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-turbo")))
			{
				if (s_timed_limiter_mode.has_value())
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Timed and permanent fast-forward options cannot be combined."));
					return false;
				}
				AutoBoot(autoboot)->start_turbo = true;
				if (s_unlimited_frame_count.has_value())
					s_unlimited_frame_fallback_mode = LimiterModeType::Turbo;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-unlimited")))
			{
				if (s_timed_limiter_mode.has_value() || s_unlimited_frame_count.has_value())
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Timed and permanent fast-forward options cannot be combined."));
					return false;
				}
				AutoBoot(autoboot)->start_unlimited = true;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-controller-settings")))
			{
				s_controller_settings = ControllerSettingsWindow::Category::FirstControllerSettings;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-list-audio-devices")))
			{
				s_audio_devices_file = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-hotkey-settings")))
			{
				s_controller_settings = ControllerSettingsWindow::Category::HotkeySettings;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-na228-language")))
			{
				const QString language = (++it)->trimmed().toUpper();
				if (language != QStringLiteral("EN") && language != QStringLiteral("PT"))
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("-na228-language takes en or pt."));
					return false;
				}
				// The language's folder code in 228.BIN's header word, "EN\0\0" or "PT\0\0".
				const QByteArray code = language.toLatin1();
				NA228Detection::SetLaunchLanguage(static_cast<u32>(static_cast<u8>(code[0])) |
												  (static_cast<u32>(static_cast<u8>(code[1])) << 8));
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-na228-players")))
			{
				if (std::next(it) == args.end() || std::next(it, 2) == args.end())
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("-na228-players takes player 1's and player 2's names."));
					return false;
				}
				const QByteArray player1 = (++it)->toUtf8();
				const QByteArray player2 = (++it)->toUtf8();
				NA228Detection::SetLaunchPlayerNames(NA228Detection::MakePlayerNames(
					std::string_view(player1.constData(), player1.size()), std::string_view(player2.constData(), player2.size())));
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-na228-controls")))
			{
				if (std::next(it) == args.end())
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("-na228-controls takes 10 action IDs and vibration (0 or 1)."));
					return false;
				}
				const QByteArray csv = (++it)->toUtf8();
				const std::optional<NA228Detection::ControlScheme> scheme =
					NA228Detection::ParseControlScheme(std::string_view(csv.constData(), csv.size()));
				if (!scheme.has_value())
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("Invalid -na228-controls value: '%1'").arg(*it));
					return false;
				}
				s_na228_controls = *scheme;
				NA228Detection::SetLaunchControls(s_na228_controls);
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-na228-owner")))
			{
				bool valid = false;
				s_na228_owner = (++it)->toULongLong(&valid, 0);
				if (!valid || s_na228_owner == 0)
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("-na228-owner takes a window handle."));
					return false;
				}
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-host")) || CHECK_ARG_PARAM(QStringLiteral("-netplay-join")))
			{
				const bool host = CHECK_ARG(QStringLiteral("-netplay-host"));
				const QString code = (++it)->trimmed().toUpper();
				if (!Netplay::IsRoomCode(code.toStdString()))
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("Invalid netplay room code: '%1'").arg(*it));
					return false;
				}
				s_netplay = Netplay::SessionConfig{.host = host, .room_code = code.toStdString()};
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-record")))
			{
				s_netplay_record = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-state")))
			{
				s_netplay_state = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-make-state")) && std::next(it, 2) != args.end())
			{
				const std::string script = (++it)->toStdString();
				s_netplay = Netplay::SessionConfig{.make_state_script = script, .make_state_path = (++it)->toStdString()};
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-netplay-video-probe")))
			{
				if (s_video_probe || std::distance(it, args.end()) < 7)
					return false;
				auto& video = s_video_probe.emplace();
				video.width = (++it)->toInt();
				video.height = (++it)->toInt();
				video.fps = (++it)->toInt();
				video.encoder = "auto";
				for (int& bitrate : s_probe_bitrates)
				{
					bitrate = (++it)->toInt();
					video.kbps = bitrate;
					if (!video.Valid())
						return false;
				}
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-netplay-video")))
			{
				if (s_netplay_video || std::distance(it, args.end()) < 7)
				{
					std::fprintf(stderr, "Expected one -netplay-video <file.mp4> <width> <height> <30|60> <kbps> <auto|gpu|cpu> [h264|hevc|av1].\n");
					return false;
				}
				auto& video = s_netplay_video.emplace();
				video.path = (++it)->toStdString();
				video.width = (++it)->toInt();
				video.height = (++it)->toInt();
				video.fps = (++it)->toInt();
				video.kbps = (++it)->toInt();
				video.encoder = (++it)->toStdString();
				if (std::next(it) != args.end() && Netplay::ReplayVideo::IsCodec(std::next(it)->toStdString()))
					video.codec = (++it)->toStdString();
				if (!video.Valid() || !StringUtil::compareNoCase(Path::GetExtension(video.path), "mp4") ||
					FileSystem::FileExists(video.path.c_str()))
				{
					std::fprintf(stderr, "Invalid netplay video settings or MP4 destination already exists.\n");
					return false;
				}
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-replay")))
			{
				s_netplay = Netplay::SessionConfig{.replay_path = (++it)->toStdString()};
				s_netplay_replay = true;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-digest")))
			{
				s_netplay_digest = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-digest-detail")))
			{
				bool ok = false;
				s_netplay_digest_detail = (++it)->toUInt(&ok);
				if (!ok)
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("Invalid digest frame: '%1'").arg(*it));
					return false;
				}
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-test")))
			{
				// A mode and its value; a build that doesn't know the mode says so and quits, which is how the proof
				// learns what a build supports.
				const QString test = *++it;
				if (test == QStringLiteral("restore"))
				{
					s_netplay_test_restore = true;
					continue;
				}
				const qsizetype equals = test.indexOf(QLatin1Char('='));
				const QString mode = equals < 0 ? test : test.left(equals);
				bool ok = false;
				if (mode == QStringLiteral("rollback"))
				{
					const QStringList values = test.mid(equals + 1).split(QLatin1Char(','));
					if (values.size() == 2)
					{
						s_netplay_rollback_cap = values[0].toUInt(&ok, 0);
						if (ok && s_netplay_rollback_cap > 0 && s_netplay_rollback_cap <= RollbackCore::CAPACITY)
							s_netplay_rollback_seed = values[1].toULongLong(&ok, 0);
						else
							ok = false;
					}
				}
				else if (mode == QStringLiteral("caches"))
				{
					// A seed, then optionally how often and which caches.
					const QStringList values = test.mid(equals + 1).split(QLatin1Char(','));
					s_netplay_test_caches = values[0].toULongLong(&ok, 0);
					if (ok && values.size() > 1)
					{
						s_netplay_test_caches_odds = values[1].toUInt(&ok, 0);
						ok = ok && s_netplay_test_caches_odds > 0;
					}
					if (ok && values.size() > 2)
					{
						s_netplay_test_caches_parts = values[2].toStdString();
						ok = !s_netplay_test_caches_parts.empty() &&
							 s_netplay_test_caches_parts.find_first_not_of("ebivEIV") == std::string::npos &&
							 !(s_netplay_test_caches_parts.find('e') != std::string::npos &&
								 s_netplay_test_caches_parts.find('b') != std::string::npos);
					}
					ok = ok && values.size() <= 3;
				}
				else
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("Unknown -netplay-test mode: '%1'").arg(mode));
					return false;
				}
				if (equals < 0 || !ok)
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("Invalid -netplay-test value: '%1'").arg(test));
					return false;
				}
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-players")) && std::next(it, 2) != args.end())
			{
				s_netplay_players[0] = (++it)->toStdString();
				s_netplay_players[1] = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-na228-fast-start")))
			{
				s_fast_start = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-input-record")) || CHECK_ARG_PARAM(QStringLiteral("-input-play")))
			{
				s_input_recording_plays = CHECK_ARG(QStringLiteral("-input-play"));
				s_input_recording = (++it)->toStdString();
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-netplay-room-timing")))
			{
				if (s_room_timing || std::next(it) == args.end() ||
					!(s_room_timing = Netplay::LiveTiming::ParseRoomTiming((++it)->toStdString())))
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("-netplay-room-timing takes one delay,cap pair (0 to 8, 1 to 8)."));
					return false;
				}
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-delay")) || CHECK_ARG_PARAM(QStringLiteral("-netplay-rollback")))
			{
				const QString option = *it;
				const bool delay = option == QStringLiteral("-netplay-delay");
				const u32 minimum = delay ? 0 : 1;
				const u32 maximum = delay ? Netplay::LiveTiming::MAX_DELAY : RollbackCore::CAPACITY;
				bool ok = false;
				const u32 frames = (++it)->toUInt(&ok);
				if (!ok || frames < minimum || frames > maximum)
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("%1 takes a whole number of frames from %2 to %3.").arg(option).arg(minimum).arg(maximum));
					return false;
				}
				if (!s_netplay_timing)
					s_netplay_timing = Netplay::LiveTiming::Development();
				(delay ? s_netplay_timing->delay : s_netplay_timing->cap) = frames;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-lag")) || CHECK_ARG_PARAM(QStringLiteral("-netplay-jitter")) ||
					 CHECK_ARG_PARAM(QStringLiteral("-netplay-stall")))
			{
				double& value = CHECK_ARG(QStringLiteral("-netplay-lag"))    ? s_netplay_lag_ms :
								CHECK_ARG(QStringLiteral("-netplay-jitter")) ? s_netplay_jitter_ms :
																			   s_netplay_stall_ms;
				bool ok = false;
				value = (++it)->toDouble(&ok);
				if (!ok || value < 0.0)
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("Invalid netplay lag: '%1'").arg(*it));
					return false;
				}
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-netplay-relay-only")))
			{
				s_netplay_relay_only = true;
				continue;
			}
			else if (CHECK_ARG_PARAM(QStringLiteral("-netplay-held")))
			{
				const std::optional<std::vector<u8>> held = StringUtil::DecodeHex((++it)->toStdString());
				if (!held.has_value() || held->size() != 18)
				{
					ReportStartupError(QStringLiteral("Error"), QStringLiteral("Invalid netplay pad state: '%1'").arg(*it));
					return false;
				}
				s_netplay_held = *held;
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-turbo-for")) || CHECK_ARG(QStringLiteral("-unlimited-for")))
			{
				const QString option = *it;
				if (++it == args.end())
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("%1 requires a duration in seconds.").arg(option));
					return false;
				}

				bool ok = false;
				const qint64 duration_seconds = it->toLongLong(&ok);
				constexpr qint64 max_duration_seconds = std::numeric_limits<int>::max() / 1000;
				if (!ok || duration_seconds <= 0 || duration_seconds > max_duration_seconds)
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("%1 duration must be a positive integer no greater than %2 seconds.")
							.arg(option)
							.arg(max_duration_seconds));
					return false;
				}
				if (s_timed_limiter_mode.has_value() || s_unlimited_frame_count.has_value() ||
					(autoboot && (autoboot->start_turbo.value_or(false) || autoboot->start_unlimited.value_or(false))))
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Timed and permanent fast-forward options cannot be combined."));
					return false;
				}

				s_timed_limiter_mode = (option == QStringLiteral("-turbo-for")) ? LimiterModeType::Turbo : LimiterModeType::Unlimited;
				s_timed_limiter_duration_ms = static_cast<int>(duration_seconds * 1000);
				continue;
			}
			else if (CHECK_ARG(QStringLiteral("-unlimited-for-frames")))
			{
				const QString option = *it;
				if (++it == args.end())
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("%1 requires a frame count.").arg(option));
					return false;
				}

				bool ok = false;
				const qulonglong frame_count = it->toULongLong(&ok);
				if (!ok || frame_count == 0)
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("%1 frame count must be a positive integer.").arg(option));
					return false;
				}
				if (s_timed_limiter_mode.has_value() || s_unlimited_frame_count.has_value() ||
					(autoboot && autoboot->start_unlimited.value_or(false)))
				{
					ReportStartupError(QStringLiteral("Error"),
						QStringLiteral("Only one timed or permanent unlimited option may be used."));
					return false;
				}

				s_unlimited_frame_count = static_cast<u64>(frame_count);
				if (autoboot && autoboot->start_turbo.value_or(false))
					s_unlimited_frame_fallback_mode = LimiterModeType::Turbo;
				continue;
			}
#ifdef ENABLE_RAINTEGRATION
			else if (CHECK_ARG(QStringLiteral("-raintegration")))
			{
				Achievements::SwitchToRAIntegration();
				continue;
			}
#endif
			else if (CHECK_ARG(QStringLiteral("--")))
			{
				no_more_args = true;
				continue;
			}
			else if ((*it)[0] == '-')
			{
				ReportStartupError(QStringLiteral("Error"), QStringLiteral("Unknown parameter: '%1'").arg(*it));
				return false;
			}

#undef CHECK_ARG
#undef CHECK_ARG_PARAM
		}

		if (!AutoBoot(autoboot)->filename.empty())
			AutoBoot(autoboot)->filename += ' ';

		AutoBoot(autoboot)->filename += it->toStdString();
	}
	if (autoboot &&
		(autoboot->input_recording_capture_mode.has_value() || !autoboot->input_recording_capture_markers.empty()) &&
		(autoboot->input_recording.empty() || autoboot->create_input_recording))
	{
		ReportStartupError(QStringLiteral("Error"),
			QStringLiteral("Input recording capture options require -input-recording playback."));
		return false;
	}
	if (autoboot && (!autoboot->input_recording_video.empty() || autoboot->input_recording_video_frames))
	{
		if (autoboot->input_recording_video.empty() || !autoboot->input_recording_video_frames ||
			autoboot->input_recording.empty() || autoboot->create_input_recording || s_agent_replay_mode)
		{
			std::fprintf(stderr, "Input recording video capture requires -input-recording, -input-recording-video, and -input-recording-video-frames, without -agent-replay.\n");
			return false;
		}
		if (!autoboot->source_type.has_value() && autoboot->filename.empty() && autoboot->elf_override.empty())
		{
			std::fprintf(stderr, "Input recording video capture requires a boot filename or -bios.\n");
			return false;
		}
		s_input_recording_video_requested = true;
	}
	if (s_capture_script_requested && (!autoboot || !VMManager::IsDiscFileName(autoboot->filename) ||
										  !autoboot->elf_override.empty() || !autoboot->save_state.empty() || autoboot->state_index.has_value() ||
										  (autoboot->source_type && autoboot->source_type != CDVD_SourceType::Iso) || !autoboot->input_recording.empty() || s_agent_replay_mode))
	{
		std::fprintf(stderr, "Capture script requires a boot ISO, without savestate loading or input recording options.\n");
		return false;
	}
	if (FileMcd_IsVolatileMode() && explicit_discard_memory_card_writes)
	{
		ReportStartupError(QStringLiteral("Error"),
			QStringLiteral("-volatile-memory-card cannot be combined with -discard-memory-card-writes."));
		return false;
	}
	// The explicit volatile mode overrides agent replay's implicit discard default.
	if (FileMcd_IsVolatileMode())
		MemcardBusy::SetWriteDiscardMode(false);
	if (s_agent_replay_mode)
	{
		if (!autoboot || autoboot->input_recording.empty() || autoboot->create_input_recording)
		{
			ReportStartupError(QStringLiteral("Error"),
				QStringLiteral("Agent replay mode requires -input-recording playback."));
			return false;
		}
		if (!s_pine_port_overridden)
		{
			ReportStartupError(QStringLiteral("Error"),
				QStringLiteral("Agent replay mode requires -pine-port."));
			return false;
		}
		if (!autoboot->input_recording_capture_directory.empty() || autoboot->input_recording_capture_mode.has_value() ||
			!autoboot->input_recording_capture_markers.empty())
		{
			ReportStartupError(QStringLiteral("Error"),
				QStringLiteral("Agent replay mode cannot be combined with marker capture options."));
			return false;
		}
		if (s_timed_limiter_mode.has_value() || s_unlimited_frame_count.has_value() || autoboot->start_turbo.value_or(false) ||
			autoboot->start_unlimited.value_or(false))
		{
			ReportStartupError(QStringLiteral("Error"),
				QStringLiteral("Agent replay mode cannot be combined with fast-forward options."));
			return false;
		}
	}

	// check autoboot parameters, if we set something like fullscreen without a bios
	// or disc, we don't want to actually start.
	if (autoboot && !autoboot->source_type.has_value() && autoboot->filename.empty() && autoboot->elf_override.empty())
	{
		Console.Warning("Skipping autoboot due to no boot parameters.");
		autoboot.reset();
	}

	if (s_room_timing)
	{
		if (!s_na228_app || !QtHost::PlaysLiveMatch() || s_netplay->room_code.empty() || s_netplay_timing)
		{
			ReportStartupError(QStringLiteral("Error"),
				QStringLiteral("-netplay-room-timing requires a live app room without development timing overrides."));
			return false;
		}
		s_netplay->timing = *s_room_timing;
	}

	// A diagnostic replay may continue past a mismatch or run silent trials. An export must do neither.
	if ((s_netplay_video || s_video_probe) && (!s_netplay_digest.empty() || s_netplay_digest_detail ||
		s_netplay_test_restore || s_netplay_rollback_cap || s_netplay_test_caches))
	{
		std::fprintf(stderr, "Video export and probing cannot be combined with replay diagnostics.\n");
		return false;
	}

	if (s_video_probe)
	{
		if (!s_surfaceless_mode || autoboot || s_netplay || s_netplay_video || s_controller_settings ||
			s_start_big_picture_mode || s_test_config_and_exit || !s_audio_devices_file.empty() || s_capture_script_requested)
		{
			std::fprintf(stderr, "-netplay-video-probe requires -surfaceless without a game or other session.\n");
			return false;
		}
		return true;
	}

	if (s_netplay_video)
	{
		if (!s_surfaceless_mode || !s_netplay || s_netplay->replay_path.empty() || !autoboot ||
			s_capture_script_requested || !s_netplay_record.empty() || !autoboot->input_recording.empty() ||
			autoboot->state_index || !autoboot->save_state.empty())
		{
			std::fprintf(stderr, "-netplay-video requires -surfaceless and -netplay-replay without another recording or state.\n");
			return false;
		}
		s_netplay->video = s_netplay_video;
		autoboot->start_unlimited = true;
		autoboot->start_unlimited_frame_count = 0;
		autoboot->disable_achievements_hardcore_mode = true;
	}
	if (s_netplay)
	{
		if (!autoboot || autoboot->filename.empty())
		{
			ReportStartupError(QStringLiteral("Error"), QStringLiteral("Netplay needs the game to boot."));
			return false;
		}
		s_netplay->game_path = autoboot->filename;
		s_netplay->lag_ms = s_netplay_lag_ms;
		s_netplay->jitter_ms = s_netplay_jitter_ms;
		s_netplay->stall_ms = s_netplay_stall_ms;
		s_netplay->relay_only = s_netplay_relay_only;
		s_netplay->held_pad = s_netplay_held;
		s_netplay->record_path = s_netplay_record;
		s_netplay->player_names = s_netplay_players;
		s_netplay->digest_path = s_netplay_digest;
		s_netplay->digest_detail_frame = s_netplay_digest_detail;
		s_netplay->test_restore = s_netplay_test_restore;
		s_netplay->rollback_cap = s_netplay_rollback_cap;
		s_netplay->rollback_seed = s_netplay_rollback_seed;
		s_netplay->test_caches_seed = s_netplay_test_caches;
		s_netplay->test_caches_odds = s_netplay_test_caches_odds;
		s_netplay->test_caches_parts = s_netplay_test_caches_parts;
		s_netplay->local_controls = s_na228_controls;
		if (!s_netplay_state.empty())
		{
			if (!s_netplay->make_state_path.empty())
			{
				ReportStartupError(QStringLiteral("Error"),
					QStringLiteral("-netplay-state goes with -netplay-host, -netplay-join or -netplay-replay."));
				return false;
			}
			s_netplay->state_path = s_netplay_state;
		}
	}

	if ((s_netplay_test_restore || s_netplay_rollback_cap) &&
		(s_netplay_digest.empty() || s_netplay_test_caches || (s_netplay_test_restore && s_netplay_rollback_cap)))
	{
		ReportStartupError(QStringLiteral("Error"),
			QStringLiteral("Restore and rollback require -netplay-digest and cannot be combined with another test."));
		return false;
	}
	if ((!s_netplay_digest.empty() || s_netplay_test_caches) && !s_netplay_replay)
	{
		ReportStartupError(QStringLiteral("Error"), QStringLiteral("-netplay-digest and -netplay-test go with -netplay-replay."));
		return false;
	}
	if (s_netplay_digest_detail && s_netplay_digest.empty())
	{
		ReportStartupError(QStringLiteral("Error"), QStringLiteral("-netplay-digest-detail goes with -netplay-digest."));
		return false;
	}

	if (s_na228_owner != 0 && !s_controller_settings)
	{
		ReportStartupError(QStringLiteral("Error"), QStringLiteral("-na228-owner goes with -controller-settings or -hotkey-settings."));
		return false;
	}

	if (!s_fast_start.empty())
	{
		if (s_netplay || !s_input_recording.empty() || !autoboot || autoboot->filename.empty() ||
			!autoboot->save_state.empty() || autoboot->state_index.has_value())
		{
			ReportStartupError(QStringLiteral("Error"),
				QStringLiteral("-na228-fast-start goes with a game to boot, outside netplay, input recordings and other states."));
			return false;
		}
		autoboot->save_state = s_fast_start;
		autoboot->state_as_boot = true;
	}

	if (!s_input_recording.empty() && (s_netplay || !autoboot || autoboot->filename.empty()))
	{
		ReportStartupError(QStringLiteral("Error"),
			QStringLiteral("-input-record and -input-play go with a game to boot, outside netplay."));
		return false;
	}

	if (autoboot && autoboot->start_turbo.value_or(false) && autoboot->start_unlimited.value_or(false))
	{
		Console.Warning("Both turbo and unlimited frame limit modes requested. Using unlimited.");
		autoboot->start_turbo.reset();
	}

	if (s_center_display_window && autoboot)
		autoboot->fullscreen = false;

	// if we don't have autoboot, we definitely don't want batch mode (because that'll skip
	// scanning the game list). Opening only the controller window, setting up the configuration and listing the
	// audio devices need no game.
	if (s_batch_mode && !s_start_big_picture_mode && !autoboot && !s_controller_settings && !s_test_config_and_exit &&
		s_audio_devices_file.empty())
	{
		ReportStartupError(QStringLiteral("Error"),
			s_nogui_mode ? QStringLiteral("Cannot use no-gui mode, because no boot filename was specified.") :
						   QStringLiteral("Cannot use batch mode, because no boot filename was specified."));
		return false;
	}

	return true;
}

#ifndef _WIN32

// See note in EarlyHardwareChecks.cpp as to why we don't do this on Windows.
static bool PerformEarlyHardwareChecks()
{
	// NOTE: No point translating this message, because the configuration isn't loaded yet, so we
	// won't know which language to use, and loading the configuration uses float instructions.
	const char* error;
	if (VMManager::PerformEarlyHardwareChecks(&error))
		return true;

	QtHost::ReportStartupError(QStringLiteral("Hardware Check Failed"), QString::fromUtf8(error));
	return false;
}

#endif

void QtHost::RegisterTypes()
{
	qRegisterMetaType<std::optional<bool>>();
	qRegisterMetaType<std::optional<WindowInfo>>("std::optional<WindowInfo>()");
	// Bit of fun with metatype names
	// On Windows, the real type name here is "std::function<void __cdecl(void)>"
	// Normally, the fact that we `Q_DECLARE_METATYPE(std::function<void()>);` in QtHost.h would make it also register under "std::function<void()>"
	// The metatype is a pointer to `QMetaTypeInterfaceWrapper<std::function<void()>>::metaType`, which contains a pointer to the function that would register the alternate name
	// But to anyone who can't see QtHost.h, that pointer should be null, opening us up to ODR violations
	// Turns out some of our automoc files also instantiate that metaType (with the null pointer), so if we try to rely on it, everything will break if we get unlucky with link order
	// Instead, manually register under the desired name:
	qRegisterMetaType<std::function<void()>>("std::function<void()>");
	qRegisterMetaType<std::shared_ptr<VMBootParameters>>();
	qRegisterMetaType<GSRendererType>();
	qRegisterMetaType<InputBindingKey>();
	qRegisterMetaType<CDVD_SourceType>();
	qRegisterMetaType<const GameList::Entry*>();
	qRegisterMetaType<Achievements::LoginRequestReason>();
}

void QtHost::InitializeClipboard()
{
	QClipboard* clipboard = QGuiApplication::clipboard();
	if (clipboard)
	{
		{
			std::lock_guard<std::mutex> lock(s_clipboard_cache_mutex);
			s_clipboard_cache = clipboard->text().toStdString();
		}
		QObject::connect(clipboard, &QClipboard::dataChanged, []() {
			QClipboard* cb = QGuiApplication::clipboard();
			if (cb)
			{
				std::lock_guard<std::mutex> lock(s_clipboard_cache_mutex);
				s_clipboard_cache = cb->text().toStdString();
			}
		});
	}
}

bool QtHost::RunSetupWizard()
{
	SetupWizardDialog dialog;
	if (dialog.exec() == QDialog::Rejected)
		return false;

	// Remove the flag.
	Host::SetBaseBoolSettingValue("UI", "SetupWizardIncomplete", false);
	Host::CommitBaseSettingChanges();
	return true;
}

class PCSX2MainApplication : public QApplication
{
public:
	using QApplication::QApplication;

	bool event(QEvent* event) override
	{
		if (event->type() == QEvent::FileOpen)
		{
			QFileOpenEvent* open = static_cast<QFileOpenEvent*>(event);
			const QUrl url = open->url();
			if (url.isLocalFile())
				return g_main_window->startFile(url.toLocalFile());
			else
				return false; // No URL schemas currently supported
		}
		return QApplication::event(event);
	}
};

// Whether another PCSX2 process is running; true where that cannot be told.
static bool IsAnotherPCSX2Running()
{
#ifdef _WIN32
	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE)
		return true;
	const DWORD own_pid = GetCurrentProcessId();
	PROCESSENTRY32W entry = {};
	entry.dwSize = sizeof(entry);
	bool found = false;
	for (BOOL valid = Process32FirstW(snapshot, &entry); valid && !found; valid = Process32NextW(snapshot, &entry))
		found = entry.th32ProcessID != own_pid && _wcsnicmp(entry.szExeFile, L"pcsx2", 5) == 0;
	CloseHandle(snapshot);
	return found;
#elif defined(__APPLE__)
	const int count = proc_listallpids(nullptr, 0);
	if (count <= 0)
		return true;
	std::vector<pid_t> pids(static_cast<size_t>(count) * 2);
	const int listed = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
	if (listed <= 0)
		return true;
	for (int i = 0; i < listed; i++)
	{
		char name[256] = {};
		if (pids[i] != getpid() && proc_name(pids[i], name, sizeof(name)) > 0 && strncasecmp(name, "pcsx2", 5) == 0)
			return true;
	}
	return false;
#else
	return true;
#endif
}

// Moves savestate backups made over a week ago, with their screenshots, to the trash. It waits while another
// PCSX2 runs, so no open session loses the backups it made.
static void TrashOldSaveStateBackups()
{
	static constexpr std::time_t MAX_BACKUP_AGE = 7 * 24 * 60 * 60;
	const std::string directory = Path::Combine(EmuFolders::Savestates, "backups");
	if (!FileSystem::DirectoryExists(directory.c_str()) || IsAnotherPCSX2Running())
		return;

	FileSystem::FindResultsArray backups;
	FileSystem::FindFiles(directory.c_str(), "*.backup", FILESYSTEM_FIND_FOLDERS | FILESYSTEM_FIND_HIDDEN_FILES, &backups);
	const std::time_t cutoff = std::time(nullptr) - MAX_BACKUP_AGE;
	for (const FILESYSTEM_FIND_DATA& backup : backups)
	{
		if (backup.ModificationTime >= cutoff)
			continue;
		const std::string screenshot = SaveState_GetScreenshotPath(backup.FileName);
		if (!QFile::moveToTrash(QString::fromStdString(backup.FileName)))
		{
			Console.Warning(fmt::format("Could not move old savestate backup '{}' to the trash.", backup.FileName));
			continue;
		}
		if (FileSystem::FileExists(screenshot.c_str()) && !QFile::moveToTrash(QString::fromStdString(screenshot)))
			Console.Warning(fmt::format("Could not move old savestate backup screenshot '{}' to the trash.", screenshot));
	}
}

int main(int argc, char* argv[])
{
	CrashHandler::Install();

	// Hidden (-surfaceless anywhere among the arguments), neither PCSX2 nor the system shows a dialog from here on:
	// what one would show goes to the log and stderr, and a crash or a failed assertion ends PCSX2 without asking.
	if (std::any_of(argv + 1, argv + argc, [](const char* arg) { return std::strcmp(arg, "-surfaceless") == 0; }))
	{
		s_surfaceless_mode = true;
		CrashHandler::SetNoDialogs();
		s_qt_message_handler = qInstallMessageHandler(SurfacelessQtMessage);
	}

// Exceptions are disabled, so we can't try/catch this.
// Timestamps in some locales showed up wrong on Windows.
// Qt already applies the user locale on Unix-like systems.
#ifdef _WIN32
	std::locale::global(std::locale(""));
#endif

	QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
	QtHost::RegisterTypes();

	PCSX2MainApplication app(argc, argv);

	QtHost::InitializeClipboard();

#ifndef _WIN32
	if (!PerformEarlyHardwareChecks())
		return EXIT_FAILURE;
#endif

	std::shared_ptr<VMBootParameters> autoboot;
	if (!QtHost::ParseCommandLineOptions(app.arguments(), autoboot))
		return EXIT_FAILURE;

	app.setWindowIcon(QtHost::GetAppIcon());
#ifdef _WIN32
	// The app's PCSX2 runs only under the app; on its own, PCSX2 is the research copy.
	if (!Host::RunByNA228App() && !MayRunOutsideApp())
	{
		QtHost::ReportStartupError(QStringLiteral("Narutimate Accel 2.28"),
			QStringLiteral("This PCSX2 is part of Narutimate Accel 2.28. Start it from the NA2.28 app."));
		return EXIT_FAILURE;
	}
#endif

	// Probing needs neither a VM nor an initialized settings directory.
	if (s_video_probe)
	{
		// Match the exporter's worker-thread environment, outside the UI thread's COM apartment.
		std::string capabilities;
		std::thread probe([&capabilities]() { capabilities = GSCapture::ProbeReplayVideo(*s_video_probe, s_probe_bitrates); });
		probe.join();
		if (capabilities.empty())
			return EXIT_FAILURE;
		const std::string line = fmt::format("Netplay video capabilities: {}\n", capabilities);
#ifdef _WIN32
		// The GUI executable has no console. Write directly to the pipe inherited from the launcher.
		DWORD written = 0;
		return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line.data(), static_cast<DWORD>(line.size()), &written, nullptr) &&
			written == line.size() ? EXIT_SUCCESS : EXIT_FAILURE;
#else
		return std::fwrite(line.data(), 1, line.size(), stdout) == line.size() && std::fflush(stdout) == 0 ?
			EXIT_SUCCESS : EXIT_FAILURE;
#endif
	}

	// Bail out if we can't find any config.
	if (!QtHost::InitializeConfig())
		return EXIT_FAILURE;

	if (s_netplay_timing)
	{
		if (!QtHost::PlaysLiveMatch() || !Host::GetBaseBoolSettingValue("NA228", "Development", false))
		{
			QtHost::ReportStartupError(QStringLiteral("Error"),
				QStringLiteral("-netplay-delay and -netplay-rollback require a live development match."));
			return EXIT_FAILURE;
		}
		s_netplay->timing = *s_netplay_timing;
	}

	// Are we just setting up the configuration?
	if (s_test_config_and_exit)
		return EXIT_SUCCESS;

	// Or listing the audio devices, of the backend and driver the settings choose, as the sound settings list them?
	if (!s_audio_devices_file.empty())
	{
		const AudioBackend backend = AudioStream::ParseBackendName(
			Host::GetBaseStringSettingValue("SPU2/Output", "Backend", "").c_str())
										 .value_or(Pcsx2Config::SPU2Options::DEFAULT_BACKEND);
		const std::string driver = Host::GetBaseStringSettingValue("SPU2/Output", "DriverName", "");
		std::string lines;
		for (const AudioStream::DeviceInfo& device : AudioStream::GetOutputDevices(backend, driver.c_str()))
			lines += fmt::format("{}\t{}\n", device.name, device.display_name);
		return FileSystem::WriteStringToFile(s_audio_devices_file.c_str(), lines) ? EXIT_SUCCESS : EXIT_FAILURE;
	}

	// Remove any previous-version remanants.
	if (s_cleanup_after_update)
		AutoUpdaterDialog::cleanupAfterUpdate();

	// Run by the NA2.28 app, savestate backups stay, as PCSX2 keeps them.
	if (!s_na228_app)
		TrashOldSaveStateBackups();

	// Set theme before creating any windows.
	QtHost::UpdateApplicationTheme();

	// Start logging early.
	LogWindow::updateSettings();

	// Start up the CPU thread.
	QtHost::HookSignals();
	EmuThread::start();

	// Optionally run setup wizard, which waits for a run that shows it.
	int result;
	if (s_run_setup_wizard && !s_surfaceless_mode && !QtHost::RunSetupWizard())
	{
		result = EXIT_FAILURE;
		goto shutdown_and_exit;
	}

	// Create all window objects, the emuthread might still be starting up at this point.
	g_main_window = new MainWindow();
	if (s_surfaceless_mode)
	{
		g_main_window->setAttribute(Qt::WA_ShowWithoutActivating);
		g_main_window->setWindowFlag(Qt::WindowDoesNotAcceptFocus);
	}
	g_main_window->initialize();

	// When running in batch mode, ensure game list is loaded, but don't scan for any new files.
	if (!s_batch_mode)
		g_main_window->refreshGameList(false, false);
	else
		GameList::Refresh(false, true);

	// Don't bother showing the window in no-gui mode.
	if (!s_nogui_mode)
	{
		g_main_window->show();
		g_main_window->raise();
		g_main_window->activateWindow();
	}

	// Initialize big picture mode if requested by command line or settings.
	// As CLI arguments are baked-in, they're tracked separately from settings which can be changed during runtime.
	// Hidden, PCSX2 opens neither it nor the debugger.
	if (!s_surfaceless_mode && (s_start_big_picture_mode || Host::GetBaseBoolSettingValue("UI", "StartBigPictureMode", false)))
		g_emu_thread->startFullscreenUI(s_start_fullscreen || Host::GetBaseBoolSettingValue("UI", "StartFullscreen", false));

	if (!s_surfaceless_mode && (s_boot_and_debug || DebuggerWindow::shouldShowOnStartup()))
	{
		DebugInterface::setPauseOnEntry(s_boot_and_debug);
		g_main_window->openDebugger();
	}

	// Skip the update check if we're booting a game directly.
	if (s_controller_settings)
		g_main_window->openControllerSettingsOnly(*s_controller_settings, s_na228_owner);
	else if (autoboot && s_netplay)
		g_main_window->startNetplay(std::move(*s_netplay), std::move(autoboot));
	else if (autoboot)
		g_emu_thread->startVM(std::move(autoboot));
	else if (!s_nogui_mode)
		g_main_window->startupUpdateCheck();

	// This doesn't return until we exit.
	result = app.exec();

shutdown_and_exit:
	// Shutting down.
	EmuThread::stop();
	if (g_main_window)
	{
		g_main_window->close();
		delete g_main_window;
	}

	// Ensure config is written. Prevents destruction order issues.
	if (s_base_settings_interface->IsDirty())
		s_base_settings_interface->Save();

	if (s_netplay_video && Netplay::GetRoomState().end_code != "replay_over")
		return EXIT_FAILURE;
	if (s_input_recording_video_requested && !g_InputRecording.didVideoCaptureComplete())
	{
		Console.Error("Input recording video capture did not complete successfully.");
		return EXIT_FAILURE;
	}
	if (s_capture_script_requested && !CaptureScript::Runtime::DidComplete())
	{
		Console.Error("Capture script did not complete successfully.");
		return EXIT_FAILURE;
	}
	return result;
}

#include "moc_QtHost.cpp"
