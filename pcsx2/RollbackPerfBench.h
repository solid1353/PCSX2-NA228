// Private benchmark instrumentation for rollback performance investigation.
#pragma once

#include "common/Pcsx2Defs.h"
#include "common/Timer.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace RollbackPerfBench
{
	struct Window
	{
		u32 start;
		u32 end;
	};

	struct TrialData
	{
		u32 frame = 0;
		u32 depth = 0;
		bool warmup = false;
		u32 window_idx = 0;
		bool active = false;

		// EE-thread non-overlapping ticks (correction phase)
		u64 corr_total = 0;
		u64 restore_vu1_drain = 0;
		u64 restore_gs_drain = 0;
		u64 restore_cpu = 0;
		u64 restore_ee_fold = 0;
		u64 restore_ee_ram = 0;
		u64 restore_ee_audit = 0;
		u64 restore_iop_ram = 0;
		u64 restore_spu2_ram = 0;
		u64 restore_vu1_cpu = 0;
		u64 restore_gs_join = 0;
		u64 reconstruct = 0;
		u64 rerun_exec = 0;
		u64 rerun_cap = 0;
		u64 rerun_cap_ee_fold = 0;
		u64 rerun_cap_ee_ram = 0;
		u64 rerun_cap_iop_ram = 0;
		u64 rerun_cap_spu2_ram = 0;
		u64 rerun_cap_audit = 0;

		// Parallel worker totals (captured on worker threads, NOT added to EE wall time)
		std::atomic<u64> gs_restore_worker{0};
		std::atomic<u64> gs_restore_vram{0};
		std::atomic<u64> gs_restore_targets{0};
		std::atomic<u64> gs_rerun_cap_worker{0};
		std::atomic<u64> gs_rerun_cap_vram{0};
		std::atomic<u64> gs_rerun_cap_targets{0};
		std::atomic<u64> vu1_rerun_cap_worker{0};

		// Normal-path capture accumulators (across speculative forward steps of trial)
		u32 norm_caps = 0;
		u64 norm_cap_total = 0;
		u64 norm_cap_ee_fold = 0;
		u64 norm_cap_ee_ram = 0;
		u64 norm_cap_iop_ram = 0;
		u64 norm_cap_spu2_ram = 0;
		std::atomic<u64> norm_cap_gs_worker{0};
		std::atomic<u64> norm_cap_gs_vram{0};
		std::atomic<u64> norm_cap_gs_targets{0};

		// Counters
		u32 reconstructed = 0;
		u32 rerun_caps = 0;
		u32 res_ee_marked = 0;
		u32 res_ee_changed = 0;
		u32 res_iop_changed = 0;
		u32 res_spu2_changed = 0;
		std::atomic<u32> res_gs_vram_changed{0};
		std::atomic<u32> res_gs_targets{0};
		u32 cap_ee_copied = 0;
		std::atomic<u32> cap_gs_targets{0};
		u32 fold_dirty_vpages = 0;

		void Reset(u32 f, u32 d, bool w, u32 widx)
		{
			frame = f;
			depth = d;
			warmup = w;
			window_idx = widx;
			active = true;
			corr_total = restore_vu1_drain = restore_gs_drain = restore_cpu = 0;
			restore_ee_fold = restore_ee_ram = restore_ee_audit = restore_iop_ram = restore_spu2_ram = 0;
			restore_vu1_cpu = restore_gs_join = reconstruct = rerun_exec = 0;
			rerun_cap = rerun_cap_ee_fold = rerun_cap_ee_ram = rerun_cap_iop_ram = rerun_cap_spu2_ram = rerun_cap_audit = 0;
			gs_restore_worker.store(0, std::memory_order_relaxed);
			gs_restore_vram.store(0, std::memory_order_relaxed);
			gs_restore_targets.store(0, std::memory_order_relaxed);
			gs_rerun_cap_worker.store(0, std::memory_order_relaxed);
			gs_rerun_cap_vram.store(0, std::memory_order_relaxed);
			gs_rerun_cap_targets.store(0, std::memory_order_relaxed);
			vu1_rerun_cap_worker.store(0, std::memory_order_relaxed);
			norm_caps = 0;
			norm_cap_total = norm_cap_ee_fold = norm_cap_ee_ram = norm_cap_iop_ram = norm_cap_spu2_ram = 0;
			norm_cap_gs_worker.store(0, std::memory_order_relaxed);
			norm_cap_gs_vram.store(0, std::memory_order_relaxed);
			norm_cap_gs_targets.store(0, std::memory_order_relaxed);
			reconstructed = rerun_caps = res_ee_marked = res_ee_changed = res_iop_changed = res_spu2_changed = 0;
			res_gs_vram_changed.store(0, std::memory_order_relaxed);
			res_gs_targets.store(0, std::memory_order_relaxed);
			cap_ee_copied = 0;
			cap_gs_targets.store(0, std::memory_order_relaxed);
			fold_dirty_vpages = 0;
		}
	};

	enum class Phase : u8
	{
		None,
		NormalCap,
		Restore,
		RerunCap,
	};

	inline thread_local Phase gs_phase = Phase::None;

	struct State
	{
		bool initialized = false;
		bool enabled = false;
		bool no_audit = false;
		bool count_diffs = false;
		bool skip_digest = false;
		u32 warmup_frames = 16;
		std::vector<Window> windows;
		std::FILE* csv = nullptr;
		TrialData trial;
		Phase phase = Phase::None;
		bool in_correction = false;

		// Prototype optimization flags (all default OFF = exact baseline)
		// 0 = baseline
		int opt_fast_fold = 0;         // sparse coarse summary for virtual_writes
		int opt_spu2_dirty = 0;        // dirty-page tracking for 2 MiB SPU2 RAM
		int opt_iop_dirty = 0;         // incremental/skip-unchanged IOP RAM tracking
		int opt_gs_vram_dirty = 0;     // dirty-page tracking for 4 MiB GS VRAM
		int opt_gs_target_skip = 0;    // skip CopyRect when target unchanged since slot capture
		int opt_capture_policy = 0;    // 1: skip cheap 30Hz VSyncs, 2: skip every 2nd rerun cap, 3: both
		int opt_vsync_queue_silent = 0;// don't stall EE on VsyncQueueSize=2 during silent reruns

		void Init()
		{
			if (initialized)
				return;
			initialized = true;
			const char* csv_path = std::getenv("PCSX2_NETPLAY_BENCH_CSV");
			if (csv_path && *csv_path)
			{
				csv = std::fopen(csv_path, "wb");
				if (csv)
				{
					enabled = true;
					std::fputs(
						"window,frame,depth,warmup,corr_total_us,"
						"restore_vu1_drain_us,restore_gs_drain_us,restore_cpu_us,"
						"restore_ee_fold_us,restore_ee_ram_us,restore_ee_audit_us,"
						"restore_iop_ram_us,restore_spu2_ram_us,restore_other_cpu_us,"
						"restore_vu1_cpu_us,restore_gs_join_us,reconstruct_us,rerun_exec_us,"
						"rerun_cap_us,rerun_cap_ee_fold_us,rerun_cap_ee_ram_us,"
						"rerun_cap_iop_ram_us,rerun_cap_spu2_ram_us,rerun_cap_other_cpu_us,"
						"rerun_cap_audit_us,corr_unaccounted_us,"
						"gs_restore_worker_us,gs_restore_vram_us,gs_restore_targets_us,"
						"gs_rerun_cap_worker_us,gs_rerun_cap_vram_us,gs_rerun_cap_targets_us,"
						"vu1_rerun_cap_worker_us,"
						"norm_cap_mean_us,norm_cap_ee_fold_us,norm_cap_ee_ram_us,"
						"norm_cap_iop_ram_us,norm_cap_spu2_ram_us,norm_cap_other_cpu_us,"
						"norm_cap_gs_worker_us,norm_cap_gs_vram_us,norm_cap_gs_targets_us,"
						"reconstructed,rerun_caps,res_ee_marked,res_ee_changed,"
						"res_iop_changed,res_spu2_changed,res_gs_vram_changed,res_gs_targets,"
						"cap_ee_copied,cap_gs_targets,fold_dirty_vpages\n",
						csv);
				}
			}
			const auto env_int = [](const char* name, int def) {
				const char* v = std::getenv(name);
				return (v && *v) ? std::atoi(v) : def;
			};
			no_audit = env_int("PCSX2_NETPLAY_BENCH_NO_AUDIT", 0) != 0;
			count_diffs = env_int("PCSX2_NETPLAY_BENCH_COUNT_DIFFS", 0) != 0;
			skip_digest = env_int("PCSX2_NETPLAY_BENCH_SKIP_DIGEST", 0) != 0;
			warmup_frames = static_cast<u32>(std::max(0, env_int("PCSX2_NETPLAY_BENCH_WARMUP", 16)));
			opt_fast_fold = env_int("PCSX2_OPT_FAST_FOLD", 0);
			opt_spu2_dirty = env_int("PCSX2_OPT_SPU2_DIRTY", 0);
			opt_iop_dirty = env_int("PCSX2_OPT_IOP_DIRTY", 0);
			opt_gs_vram_dirty = env_int("PCSX2_OPT_GS_VRAM_DIRTY", 0);
			opt_gs_target_skip = env_int("PCSX2_OPT_GS_TARGET_SKIP", 0);
			opt_capture_policy = env_int("PCSX2_OPT_CAPTURE_POLICY", 0);
			opt_vsync_queue_silent = env_int("PCSX2_OPT_VSYNC_QUEUE_SILENT", 0);

			if (const char* w = std::getenv("PCSX2_NETPLAY_BENCH_WINDOWS"); w && *w)
			{
				const char* p = w;
				while (*p)
				{
					char* dash = nullptr;
					const unsigned long a = std::strtoul(p, &dash, 10);
					if (!dash || *dash != '-')
						break;
					char* next = nullptr;
					const unsigned long b = std::strtoul(dash + 1, &next, 10);
					if (b > a)
						windows.push_back({static_cast<u32>(a), static_cast<u32>(b)});
					p = next;
					if (*p == ',')
						p++;
				}
			}
		}

		void FlushTrial()
		{
			if (!enabled || !csv || !trial.active)
				return;
			const auto us = [](u64 ticks) -> double {
				return Common::Timer::ConvertValueToMilliseconds(ticks) * 1000.0;
			};
			const u64 res_sub = trial.restore_ee_fold + trial.restore_ee_ram + trial.restore_ee_audit +
				trial.restore_iop_ram + trial.restore_spu2_ram;
			const u64 res_other = trial.restore_cpu > res_sub ? trial.restore_cpu - res_sub : 0;
			const u64 cap_sub = trial.rerun_cap_ee_fold + trial.rerun_cap_ee_ram +
				trial.rerun_cap_iop_ram + trial.rerun_cap_spu2_ram;
			const u64 cap_other = trial.rerun_cap > cap_sub ? trial.rerun_cap - cap_sub : 0;
			const u64 accounted = trial.restore_vu1_drain + trial.restore_gs_drain + trial.restore_cpu +
				trial.restore_vu1_cpu + trial.restore_gs_join + trial.reconstruct + trial.rerun_exec +
				trial.rerun_cap + trial.rerun_cap_audit;
			const double unaccounted_us = us(trial.corr_total) - us(accounted);

			const double nc = trial.norm_caps ? static_cast<double>(trial.norm_caps) : 1.0;
			const u64 ncap_sub = trial.norm_cap_ee_fold + trial.norm_cap_ee_ram +
				trial.norm_cap_iop_ram + trial.norm_cap_spu2_ram;
			const u64 ncap_other = trial.norm_cap_total > ncap_sub ? trial.norm_cap_total - ncap_sub : 0;

			const char* wname = "all";
			char wbuf[32];
			if (trial.window_idx < windows.size())
			{
				std::snprintf(wbuf, sizeof(wbuf), "%u-%u", windows[trial.window_idx].start, windows[trial.window_idx].end);
				wname = wbuf;
			}

			std::fprintf(csv,
				"%s,%u,%u,%d,%.2f,"
				"%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,"
				"%.2f,%.2f,%.2f,%.2f,"
				"%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,"
				"%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,"
				"%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,"
				"%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
				wname, trial.frame, trial.depth, trial.warmup ? 1 : 0, us(trial.corr_total),
				us(trial.restore_vu1_drain), us(trial.restore_gs_drain), us(trial.restore_cpu),
				us(trial.restore_ee_fold), us(trial.restore_ee_ram), us(trial.restore_ee_audit),
				us(trial.restore_iop_ram), us(trial.restore_spu2_ram), us(res_other),
				us(trial.restore_vu1_cpu), us(trial.restore_gs_join), us(trial.reconstruct), us(trial.rerun_exec),
				us(trial.rerun_cap), us(trial.rerun_cap_ee_fold), us(trial.rerun_cap_ee_ram),
				us(trial.rerun_cap_iop_ram), us(trial.rerun_cap_spu2_ram), us(cap_other),
				us(trial.rerun_cap_audit), unaccounted_us,
				us(trial.gs_restore_worker.load(std::memory_order_relaxed)),
				us(trial.gs_restore_vram.load(std::memory_order_relaxed)),
				us(trial.gs_restore_targets.load(std::memory_order_relaxed)),
				us(trial.gs_rerun_cap_worker.load(std::memory_order_relaxed)),
				us(trial.gs_rerun_cap_vram.load(std::memory_order_relaxed)),
				us(trial.gs_rerun_cap_targets.load(std::memory_order_relaxed)),
				us(trial.vu1_rerun_cap_worker.load(std::memory_order_relaxed)),
				us(trial.norm_cap_total) / nc, us(trial.norm_cap_ee_fold) / nc, us(trial.norm_cap_ee_ram) / nc,
				us(trial.norm_cap_iop_ram) / nc, us(trial.norm_cap_spu2_ram) / nc, us(ncap_other) / nc,
				us(trial.norm_cap_gs_worker.load(std::memory_order_relaxed)) / nc,
				us(trial.norm_cap_gs_vram.load(std::memory_order_relaxed)) / nc,
				us(trial.norm_cap_gs_targets.load(std::memory_order_relaxed)) / nc,
				trial.reconstructed, trial.rerun_caps, trial.res_ee_marked, trial.res_ee_changed,
				trial.res_iop_changed, trial.res_spu2_changed,
				trial.res_gs_vram_changed.load(std::memory_order_relaxed),
				trial.res_gs_targets.load(std::memory_order_relaxed),
				trial.cap_ee_copied,
				trial.cap_gs_targets.load(std::memory_order_relaxed),
				trial.fold_dirty_vpages);
			trial.active = false;
		}

		void Close()
		{
			if (csv)
			{
				std::fflush(csv);
				std::fclose(csv);
				csv = nullptr;
			}
		}

		// Returns {in_window, is_warmup, window_index, past_all_windows}
		struct WindowCheck
		{
			bool active = false;
			bool warmup = false;
			u32 idx = 0;
			bool past_all = false;
		};

		WindowCheck CheckFrame(u32 frame) const
		{
			if (windows.empty())
				return {true, false, 0, false};
			for (u32 i = 0; i < windows.size(); ++i)
			{
				const u32 wstart = windows[i].start > warmup_frames ? windows[i].start - warmup_frames : 0;
				if (frame >= wstart && frame < windows[i].end)
					return {true, frame < windows[i].start, i, false};
			}
			const u32 last_end = windows.back().end;
			return {false, false, 0, frame >= last_end};
		}
	};

	inline State& Get()
	{
		static State s;
		s.Init();
		return s;
	}
} // namespace RollbackPerfBench
