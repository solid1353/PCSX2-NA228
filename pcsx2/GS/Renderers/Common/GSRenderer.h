// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "GS/GSState.h"
#include <functional>
#include <memory>
#include <string>

class GSRenderer : public GSState
{
private:
	bool Merge(int field, bool silent = false, bool need_output = true);
	bool BeginPresentFrame(bool frame_skip);
	void EndPresentFrame();
	void SaveScreenshot();

	u64 m_shader_time_start = 0;

	std::string m_snapshot;
	// The snapshot goes to a path its caller gave.
	bool m_snapshot_exact = false;
	// Set for a screenshot written as PNG at exactly m_snapshot + ".png"; told whether it was written.
	std::function<void(bool)> m_snapshot_callback;
	std::function<void()> m_replay_capture_start;
	std::string m_dump_filename;
	u32 m_dump_frames = 0;
	// A screenshot of the on-screen display too, the path it goes to without its extension, and the frames to present
	// before it, so the on-screen display has laid itself out for its size.
	std::string m_osd_snapshot;
	u32 m_osd_snapshot_frames = 0;

	void SaveOSDSnapshot();
	u32 m_skipped_duplicate_frames = 0;

	struct StagedPresent
	{
		bool valid = false;
		bool blank_frame = false;
		bool registers_written = false;
		bool fb_sprite_frame = false;
		bool skip_frame = false;
		bool idle_frame = false;
		GSVector2i real_size{0, 0};
		GSVideoMode video_mode = GSVideoMode::Unknown;
		u32 field = 0;
		bool refreshed = false;
	};
	GSTexture* m_staged_present = nullptr;
	StagedPresent m_staged_present_info;
	bool m_presenting_staged = false;
	void ReleaseStagedPresent();

protected:
	GSVector2i m_real_size{0, 0};

	virtual GSTexture* GetOutput(int i, float& scale, int& y_offset) = 0;
	virtual GSTexture* GetFeedbackOutput(float& scale) { return nullptr; }

public:
	GSRenderer();
	virtual ~GSRenderer();

	virtual void Reset(bool hardware_reset) override;

	virtual void Destroy();

	virtual void UpdateRenderFixes();

	virtual void VSync(u32 field, bool registers_written, bool idle_frame, bool silent, bool defer_present = false, bool refresh_staged = false);
	void PresentStagedFrame(bool gs_timer_fired = false);
	virtual void CaptureRollbackTargets(u32 slot_index) {}
	virtual void RestoreRollbackTargets(u32 slot_index) {}
	virtual void InvalidateRollbackTargets(u32 slot_index) {}
	virtual void ClearRollbackTargets() {}
	virtual bool CanUpscale() { return false; }
	virtual float GetUpscaleMultiplier() { return 1.0f; }
	virtual float GetTextureScaleFactor() { return 1.0f; }
	GSVector2i GetInternalResolution();
	float GetModXYOffset();

	virtual GSTexture* LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, const GSVector2i& size);

	bool IsIdleFrame() const;

	bool SaveSnapshotToMemory(u32* width, u32* height, std::vector<u32>* pixels);
	bool SaveSnapshotToMemory(u32 window_width, u32 window_height, bool apply_aspect, bool crop_borders,
		u32* width, u32* height, std::vector<u32>* pixels);

	void QueueSnapshot(const std::string& path, const u32 gsdump_frames, std::function<void(bool)> callback = {});
	/// For hidden runs: writes what a window `width` by `height` would show, on-screen display included, to `path`, a
	/// PNG, a few frames from now. False where the device can't present without a window.
	bool QueueOSDSnapshot(const std::string& path, u32 width, u32 height);
	void WriteSavestateGSDump(std::function<void(std::vector<u8>)> data_callback);
	void StopGSDump();
	void PresentCurrentFrame();
	void QueueReplayCapture(std::function<void()> callback);
	GSVector2i GetCaptureResolution(const GSVector2i& size, bool recording_replay);
	bool BeginCapture(std::string filename, const GSVector2i& size = GSVector2i(0, 0), bool force_audio_video = false,
		bool recording_replay = false);
	bool EndCapture();
};

extern std::unique_ptr<GSRenderer> g_gs_renderer;
