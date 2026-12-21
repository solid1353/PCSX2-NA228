// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "PadData.h"

#include "common/Pcsx2Defs.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

// NOTE / TODOs for Version 2
// - Move fromSavestate, undoCount, and total frames into the header

// Handles all operations on the input recording file
class InputRecordingFile
{
public:
	enum class StartType : u8
	{
		PowerOn = 0,
		SaveState = 1,
		None = 2,
	};

private:
	friend class InputRecordingResetTest;

	struct InputRecordingFileHeader
	{
		u8 m_fileVersion = 1;
		char m_emulatorVersion[50]{};
		char m_author[255]{};
		char m_gameName[255]{};

	public:
		void init() noexcept;
	} m_header = {};
	static_assert(sizeof(InputRecordingFileHeader) == 561);


public:
	void setEmulatorVersion();
	void setAuthor(const std::string& author);
	void setGameName(const std::string& cdrom);
	const char* getEmulatorVersion() const noexcept;
	const char* getAuthor() const noexcept;
	const char* getGameName() const noexcept;

	~InputRecordingFile() { close(); }

	// Closes the underlying input recording file, writing the header and
	// prepares for a possible new recording to be started
	bool close() noexcept;
	// Writes what is buffered to the file, so a recording still in progress stays readable if the program ends
	// without closing it
	bool flush() noexcept;

	// Sequential output for a live match. Only complete pairs may be appended, and
	// only the file owner publishes a flushed prefix. Neither operation touches GS.
	bool appendFrames(std::span<const std::byte> bytes) noexcept;
	bool commitFrameCount(u32 frames) noexcept;
	
	// The number of times a save-state has been loaded while recording this movie
	// this is also often referred to as a "re-record"

	// Whether or not this input recording starts by loading a save-state or by booting the game fresh
	bool fromSaveState() const noexcept;
	bool hasStartingState() const noexcept { return m_start_type != StartType::None; }
	// Increment the number of undo actions and commit it to the recording file
	void incrementUndoCount();
	// Open an existing recording file
	// Open an existing recording file for shared, read-only playback
	bool openExisting(const std::string& path);
	// Create and open a brand new input recording, either starting from a save-state or from
	// booting the game
	bool openNew(const std::string& path, bool fromSaveState);
	bool openNew(const std::string& path, StartType start_type);
	// Discard all samples and counters while preserving a power-on recording's metadata.
	bool restartPowerOnRecording();
	// Reads the current frame's input data from the file in order to intercept and overwrite
	// the current frame's value from the emulator
	std::optional<PadData> readPadData(const uint frame, const uint port, const uint slot);
	// Updates the total frame counter and commit it to the recording file
	void setTotalFrames(u32 frames);
	// Persist the input recording file header's current state to the file
	bool writeHeader() const;
	// Writes the current frame's input data to the file so it can be replayed
	bool writePadData(const uint frame, const PadData data) const;


	// Retrieve the input recording's filename (not the path)
	const std::string& getFilename() const noexcept;
	u32 getTotalFrames() const noexcept;
	u32 getUndoCount() const noexcept;

	void logRecordingMetadata();
	std::vector<PadData> bulkReadPadData(u32 frameStart, u32 frameEnd, const uint port);

private:
	static constexpr size_t s_controllerPortsSupported = 2;
	static constexpr size_t s_controllerInputBytes = 18;
	static constexpr size_t s_inputBytesPerFrame = s_controllerInputBytes * s_controllerPortsSupported;
	// TODO - version 2, this could be greatly simplified if everything was in the header
	// + 4 + 4 is the totalFrame and undoCount values
	static constexpr size_t s_headerSize = sizeof(InputRecordingFileHeader) + 4 + 4;
	// DEPRECATED / Slated for Removal
	static constexpr size_t s_recordingSavestateHeaderSize = sizeof(StartType);
	static constexpr size_t s_seekpointTotalFrames = sizeof(InputRecordingFileHeader);
	static constexpr size_t s_seekpointUndoCount = sizeof(InputRecordingFileHeader) + 4;
	static constexpr size_t s_seekpointSaveStateHeader = s_seekpointUndoCount + 4;

	std::string m_filename = "";
	FILE* m_recordingFile = nullptr;
	bool m_writable = false;
	StartType m_start_type = StartType::PowerOn;

	// An signed 32-bit frame limit is equivalent to 1.13 years of continuous 60fps footage
	u32 m_totalFrames = 0;
	u32 m_undoCount = 0;

	// Calculates the position of the current frame in the input recording
	size_t getRecordingBlockSeekPoint(const u32 frame) const noexcept;
	bool verifyRecordingFileHeader();
};
