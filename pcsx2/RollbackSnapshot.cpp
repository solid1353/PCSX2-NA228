// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "RollbackSnapshot.h"

#include "Common.h"
#include "Gif_Unit.h"
#include "GS/Renderers/Common/GSRenderer.h"
#include "MTGS.h"
#include "MTVU.h"
#include "Netplay.h"
#include "NetplayTiming.h"
#include "R5900.h"
#include "RollbackRAM.h"
#include "RollbackPerfBench.h"
#include "RollbackState.h"
#include "vtlb.h"

#include "common/Console.h"
#include "common/FPControl.h"

#include <algorithm>
#include <span>

Common::Timer::Value RollbackSnapshots::Timing::Add(u32 frame, Timer::Value start, Timer::Value excluded)
{
	const Timer::Value elapsed = Timer::GetCurrentValue() - start - excluded;
	Record(frame, elapsed);
	return elapsed;
}

void RollbackSnapshots::Timing::Record(u32 frame, Timer::Value elapsed)
{
	total += elapsed;
	if (elapsed > longest)
	{
		longest = elapsed;
		longest_frame = frame;
	}
	count++;
}

void RollbackSnapshots::Timing::Report(const char* label) const
{
	Console.WriteLnFmt("Netplay snapshot: {} count={} mean_ms={:.4f} max_ms={:.4f} total_ms={:.3f} max_frame={}", label, count,
		Timer::ConvertValueToMilliseconds(total) / std::max(count, 1u), Timer::ConvertValueToMilliseconds(longest),
		Timer::ConvertValueToMilliseconds(total), longest_frame);
}

RollbackSnapshots::RollbackSnapshots(u32 capacity)
	: m_mtvu(THREAD_VU1)
	, m_slots(capacity)
{
	pxAssertRel(capacity > 0 && capacity <= CAPACITY, "Invalid rollback ring capacity");
	// Reserve the possible tails too. Only the live bytes are touched on each pass. The CPU
	// can own an unfinished packet on each GIF path. The GS can hold a whole transfer and
	// three buffers of vertices (16-bit indices, at most six indices per vertex).
	m_cpu_capacity = Ps2MemSize::ExposedRam + Ps2MemSize::ExposedIopRam + 3 * _1mb;
	for (u32 i = 0; i < 3; ++i)
	{
		if (!m_mtvu || i != GIF_PATH_1)
			m_cpu_capacity += gifUnit.gifPath[i].buffSize;
	}
	m_gs_capacity = 2 * VM_SIZE + 3 * 65536 * (sizeof(GSVertex) + 6 * sizeof(u16)) + _1mb;
	m_vu1_capacity = m_mtvu ? (256 * _1kb + gifUnit.gifPath[GIF_PATH_1].buffSize) : 0;
	for (Slot& slot : m_slots)
	{
		slot.owner = this;
		slot.cpu.data = std::make_unique_for_overwrite<u8[]>(m_cpu_capacity);
		slot.gs.data = std::make_unique_for_overwrite<u8[]>(m_gs_capacity);
		if (m_mtvu)
			slot.vu1.data = std::make_unique_for_overwrite<u8[]>(m_vu1_capacity);
	}
	RollbackRAM::Start(!Netplay::IsLiveMatch() && !RollbackPerfBench::Get().no_audit);
}

RollbackSnapshots::~RollbackSnapshots()
{
	RollbackRAM::Stop();
	// Drain VU1 before GS so any in-flight XGkick completes before GS drains.
	if (m_mtvu && vu1Thread.IsOpen())
		vu1Thread.WaitVU();
	// Also covers cancellation between a capture and its matching restore.
	if (MTGS::IsOpen())
	{
		MTGS::WaitGS(false);
		MTGS::RunOnGSThread([]() {
			if (g_gs_renderer)
				g_gs_renderer->ClearRollbackTargets();
		});
		MTGS::WaitGS(false);
	}
}

RollbackSnapshots::Slot* RollbackSnapshots::Find(u32 frame)
{
	for (Slot& slot : m_slots)
	{
		if (slot.cpu.frame == frame)
			return &slot;
	}
	return nullptr;
}

bool RollbackSnapshots::Has(u32 frame) const
{
	return FindAnchor(frame) == frame;
}

std::optional<u32> RollbackSnapshots::FindAnchor(u32 frame) const
{
	std::optional<u32> anchor;
	for (const Slot& slot : m_slots)
	{
		const auto tag = slot.cpu.frame;
		if (tag && *tag <= frame && tag > anchor)
			anchor = tag;
	}
	return anchor;
}

void RollbackSnapshots::ResetAllTags()
{
	if (m_mtvu && vu1Thread.IsOpen())
		vu1Thread.WaitVU();
	if (MTGS::IsOpen())
		MTGS::WaitGS(false);
	u32 mask = 0;
	for (u32 i = 0; i < m_slots.size(); ++i)
	{
		m_slots[i].cpu.frame.reset();
		m_slots[i].gs.frame.reset();
		m_slots[i].vu1.frame.reset();
		mask |= (1u << i);
	}
	if (MTGS::IsOpen())
	{
		MTGS::RunOnGSThread([mask]() {
			if (!g_gs_renderer)
				return;
			for (u32 i = 0; i < CAPACITY; ++i)
			{
				if (mask & (1u << i))
					g_gs_renderer->InvalidateRollbackTargets(i);
			}
		});
		MTGS::WaitGS(false);
	}
	RollbackRAM::Invalidate();
}

void RollbackSnapshots::InvalidateAfter(u32 frame)
{
	u32 invalidated_mask = 0;
	for (u32 i = 0; i < m_slots.size(); ++i)
	{
		Slot& slot = m_slots[i];
		if (slot.cpu.frame > frame)
		{
			slot.cpu.frame.reset();
			slot.gs.frame.reset();
			slot.vu1.frame.reset();
			invalidated_mask |= (1u << i);
		}
	}
	if (invalidated_mask != 0 && MTGS::IsOpen())
	{
		MTGS::RunOnGSThread([invalidated_mask]() {
			if (!g_gs_renderer)
				return;
			for (u32 i = 0; i < CAPACITY; ++i)
			{
				if (invalidated_mask & (1u << i))
					g_gs_renderer->InvalidateRollbackTargets(i);
			}
		});
	}
}

void RollbackSnapshots::CaptureVU1Thunk(void* arg, u32 frame)
{
	Slot& slot = *static_cast<Slot*>(arg);
	RollbackSnapshots& self = *slot.owner;
	const auto start_vu1 = Timer::GetCurrentValue();
	Image& vu1 = slot.vu1;
	RollbackState state(RollbackState::Mode::Capture, {vu1.data.get(), self.m_vu1_capacity});
	TransferVU1(state);
	self.m_vu1_error |= !state.Good();
	vu1.frame = state.Good() ? std::optional<u32>(frame) : std::nullopt;
	vu1.size = state.Size();
	vu1.high_water = std::max(vu1.high_water, vu1.size);
	const auto vu1_elapsed = self.m_capture_vu1.Add(frame, start_vu1);
	if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active && bench.in_correction)
		bench.trial.vu1_rerun_cap_worker.fetch_add(vu1_elapsed, std::memory_order_relaxed);
}

std::optional<Common::Timer::Value> RollbackSnapshots::Capture(u32 frame, u32 keep_from)
{
	const NetplayTiming::Scope timing(NetplayTiming::CPU::Capture);
	Slot* selected = Find(frame);
	if (!selected)
	{
		// Empty tags sort before every frame, then the oldest evictable frame wins.
		selected = &*std::min_element(m_slots.begin(), m_slots.end(),
			[](const Slot& a, const Slot& b) { return a.cpu.frame < b.cpu.frame; });
		if (selected->cpu.frame >= keep_from)
			return std::nullopt;
	}
	Slot& slot = *selected;
	const u32 slot_index = static_cast<u32>(selected - m_slots.data());
	auto& bench = RollbackPerfBench::Get();
	const bool track_rerun = bench.enabled && bench.trial.active && bench.in_correction;
	const bool track_norm = bench.enabled && bench.trial.active && !bench.in_correction;
	const auto start = Timer::GetCurrentValue();
	if (m_mtvu)
		vu1Thread.RunOnVU1Thread(&CaptureVU1Thunk, &slot, frame);
	// Only the GS touches slot.gs here. Marker order handles reuse even if the GS trails
	// the CPU by more than a ring. No drain or wait for the renderer in the capture path.
	MTGS::RunOnGSThread([this, &slot, slot_index, frame, track_rerun, track_norm]() {
		const auto start_gs = Timer::GetCurrentValue();
		auto& b = RollbackPerfBench::Get();
		RollbackPerfBench::gs_phase = track_rerun ? RollbackPerfBench::Phase::RerunCap
			: (track_norm ? RollbackPerfBench::Phase::NormalCap : RollbackPerfBench::Phase::None);
		Image& gs = slot.gs;
		RollbackState state(RollbackState::Mode::Capture, {gs.data.get(), m_gs_capacity});
		g_gs_renderer->TransferRollbackState(state);
		if (state.Good())
			g_gs_renderer->CaptureRollbackTargets(slot_index);
		RollbackPerfBench::gs_phase = RollbackPerfBench::Phase::None;
		m_graphics_error |= !state.Good();
		gs.frame = state.Good() ? std::optional<u32>(frame) : std::nullopt;
		gs.size = state.Size();
		gs.high_water = std::max(gs.high_water, gs.size);
		const auto gs_elapsed = m_capture_gs.Add(frame, start_gs);
		if (track_rerun)
			b.trial.gs_rerun_cap_worker.fetch_add(gs_elapsed, std::memory_order_relaxed);
		else if (track_norm)
			b.trial.norm_cap_gs_worker.fetch_add(gs_elapsed, std::memory_order_relaxed);
	});

	if (track_rerun)
		bench.phase = RollbackPerfBench::Phase::RerunCap;
	else if (track_norm)
		bench.phase = RollbackPerfBench::Phase::NormalCap;
	Image& cpu = slot.cpu;
	RollbackState state(RollbackState::Mode::Capture, {cpu.data.get(), m_cpu_capacity});
	RollbackRAM::PrepareCapture(frame, slot_index);
	TransferConsole(state);
	cpu.size = state.Size();
	cpu.high_water = std::max(cpu.high_water, cpu.size);
	const auto elapsed = m_capture_cpu.Add(frame, start);
	if (track_rerun)
		bench.trial.rerun_cap += elapsed;
	else if (track_norm)
	{
		bench.trial.norm_cap_total += elapsed;
		bench.trial.norm_caps++;
	}
	// The independent proof scan must not influence the capture cost used by the skip policy.
	const bool ok = RollbackRAM::FinishCapture(frame, state.Good());
	bench.phase = RollbackPerfBench::Phase::None;
	if (!ok)
	{
		cpu.frame.reset();
		return std::nullopt;
	}
	cpu.frame = frame;
	return elapsed;
}

namespace
{
	// Used only for -netplay-test restore. Nothing here writes the expected byte back.
	// Observe the change before entering the real copy path and check the same live address after it.
	struct OverwriteProbe
	{
		volatile u8* address = nullptr;
		u8 original = 0;

		void Change(u8* byte)
		{
			original = *byte;
			*byte = original ^ 0xff;
			if (*static_cast<volatile u8*>(byte) != original)
				address = byte;
		}

		bool Replaced() const { return address && *address == original; }
	};
}

bool RollbackSnapshots::Restore(u32 frame)
{
	return Restore(frame, nullptr);
}

bool RollbackSnapshots::RestorePosition(u32 frame)
{
	return Restore(frame, nullptr, true);
}

bool RollbackSnapshots::Restore(u32 frame, Evidence* proof, bool positioning)
{
	FPControlRegisterBackup fp(FPControlRegister::GetCurrent());
	const auto start = Timer::GetCurrentValue();
	Slot* selected = Find(frame);
	if (!selected)
		return false;
	Slot& slot = *selected;

	auto& bench = RollbackPerfBench::Get();
	const bool track_restore = bench.enabled && bench.trial.active && !positioning;
	// Drain VU1 before GS so any in-flight XGkick completes before GS drains.
	if (m_mtvu)
	{
		const auto vu1_drain_start = Timer::GetCurrentValue();
		vu1Thread.WaitVU();
		if (!positioning)
		{
			const auto dt = m_vu1_drain.Add(frame, vu1_drain_start);
			if (track_restore)
				bench.trial.restore_vu1_drain += dt;
		}
	}
	// An earlier GS packet can still point into a CPU GIF path, even if the requested
	// snapshot itself has finished. Drain everything before touching either live image.
	const auto gs_drain_start = Timer::GetCurrentValue();
	MTGS::WaitGS(false);
	if (!positioning)
	{
		const auto dt = m_drain.Add(frame, gs_drain_start);
		if (track_restore)
			bench.trial.restore_gs_drain += dt;
	}
	else if (bench.enabled && bench.trial.active)
	{
		// Both VU1 and GS have just finished all rerun capture thunks for the completed trial.
		bench.FlushTrial();
	}
	if (m_graphics_error || slot.gs.frame != frame)
		return false;
	if (m_mtvu && (m_vu1_error || slot.vu1.frame != frame))
		return false;

	// Keep artificial writes and the work of making a protected page writable outside
	// the measured restore. Touch RAM once at boot, and a register on each side every frame.
	OverwriteProbe ee, iop, pc, reg, vram, vu1_reg, vu1_mem;
	Timer::Value setup = 0;
	if (proof)
	{
		const auto probe_start = Timer::GetCurrentValue();
		MTGS::RunOnGSThread([&reg, &vram, frame]() {
			g_gs_renderer->FinishRasterWork();
			reg.Change(reinterpret_cast<u8*>(&g_gs_renderer->m_regs->BGCOLOR));
			if (frame == 0)
				vram.Change(g_gs_renderer->m_mem.m_vm8 + VM_SIZE - 1);
		});
		if (frame == 0)
		{
			mmap_PrepareRamRestore(0);
			RollbackRAM::Mark(eeMem->Main, 1);
			ee.Change(eeMem->Main);
			iop.Change(iopMem->Main);
		}
		pc.Change(reinterpret_cast<u8*>(&cpuRegs.pc));
		if (m_mtvu)
		{
			vu1_reg.Change(reinterpret_cast<u8*>(&vuRegs[1].VF[1]));
			if (frame == 0)
				vu1_mem.Change(vuRegs[1].Mem + VU1_MEMSIZE - 1);
		}
		MTGS::WaitGS(false);
		setup = m_probe_setup.Add(frame, probe_start);
	}

	const u32 slot_index = static_cast<u32>(selected - m_slots.data());
	bool gs_ok = false;
	MTGS::RunOnGSThread([this, &slot, slot_index, &gs_ok, &reg, &vram, proof, frame, positioning, track_restore]() {
		const auto start_gs = Timer::GetCurrentValue();
		RollbackPerfBench::gs_phase = track_restore ? RollbackPerfBench::Phase::Restore : RollbackPerfBench::Phase::None;
		RollbackState state(RollbackState::Mode::Restore, {slot.gs.data.get(), slot.gs.size});
		g_gs_renderer->TransferRollbackState(state);
		if (state.Good())
			g_gs_renderer->RestoreRollbackTargets(slot_index);
		RollbackPerfBench::gs_phase = RollbackPerfBench::Phase::None;
		if (!positioning)
		{
			const auto dt = m_restore_gs.Add(frame, start_gs);
			if (track_restore)
				RollbackPerfBench::Get().trial.gs_restore_worker.fetch_add(dt, std::memory_order_relaxed);
		}
		gs_ok = state.Good() && state.Size() == slot.gs.size;
		if (proof)
			proof->gs = reg.Replaced() && (frame != 0 || vram.Replaced());
	});

	if (track_restore)
		bench.phase = RollbackPerfBench::Phase::Restore;
	const auto start_cpu = Timer::GetCurrentValue();
	RollbackState state(RollbackState::Mode::Restore, {slot.cpu.data.get(), slot.cpu.size});
	RollbackRAM::PrepareRestore(frame, slot_index);
	TransferConsole(state);
	if (!positioning)
	{
		const auto dt = m_restore_cpu.Add(frame, start_cpu);
		if (track_restore)
			bench.trial.restore_cpu += dt;
	}
	bench.phase = RollbackPerfBench::Phase::None;

	bool vu1_ok = true;
	if (m_mtvu)
	{
		const u32 restored_fake_packets = gifUnit.gifPath[GIF_PATH_1].mtvu.fakePackets;
		if (restored_fake_packets != 0)
		{
			vu1_ok = false;
		}
		else
		{
			const auto start_vu1 = Timer::GetCurrentValue();
			while (vu1Thread.semaXGkick.TryWait())
			{
			}
			gifUnit.gifPath[GIF_PATH_1].Reset(false);
			RollbackState vu1_state(RollbackState::Mode::Restore, {slot.vu1.data.get(), slot.vu1.size});
			TransferVU1(vu1_state);
			if (!positioning)
			{
				const auto dt = m_restore_vu1.Add(frame, start_vu1);
				if (track_restore)
					bench.trial.restore_vu1_cpu += dt;
			}
			vu1_ok = vu1_state.Good() && vu1_state.Size() == slot.vu1.size;
		}
	}

	if (proof)
	{
		const bool vu1_replaced = !m_mtvu || (vu1_reg.Replaced() && (frame != 0 || vu1_mem.Replaced()));
		proof->vu1 = vu1_replaced;
		proof->cpu = pc.Replaced() && (frame != 0 || (ee.Replaced() && iop.Replaced())) && vu1_replaced;
	}
	const auto join = Timer::GetCurrentValue();
	MTGS::WaitGS(false);
	if (positioning)
		m_position.Add(frame, start);
	else
	{
		const auto jdt = m_join.Add(frame, join);
		if (track_restore)
			bench.trial.restore_gs_join += jdt;
		m_restore.Add(frame, start, setup);
	}
	return gs_ok && vu1_ok && state.Good() && state.Size() == slot.cpu.size && RollbackRAM::Verified();
}

bool RollbackSnapshots::ProveRestore(u32 frame)
{
	Evidence proof;
	if (!Capture(frame, frame) || !Restore(frame, &proof))
		return false;
	m_cpu_overwrites += proof.cpu;
	m_gs_overwrites += proof.gs;
	m_vu1_overwrites += proof.vu1;
	if (!proof.cpu || !proof.gs || !proof.vu1)
		return false;
	m_restored++;
	return true;
}

void RollbackSnapshots::ReportMetrics() const
{
	size_t cpu = 0, gs = 0, vu1 = 0, used = 0;
	for (const Slot& slot : m_slots)
	{
		cpu = std::max(cpu, slot.cpu.high_water);
		gs = std::max(gs, slot.gs.high_water);
		vu1 = std::max(vu1, slot.vu1.high_water);
		used += slot.cpu.high_water + slot.gs.high_water + slot.vu1.high_water;
	}
	if (m_mtvu)
	{
		Console.WriteLnFmt("Netplay snapshot: slots={} cpu_peak_bytes={} gs_peak_bytes={} vu1_peak_bytes={} ring_used_bytes={} ring_reserved_bytes={}",
			Capacity(), cpu, gs, vu1, used, (m_cpu_capacity + m_gs_capacity + m_vu1_capacity) * Capacity());
	}
	else
	{
		Console.WriteLnFmt("Netplay snapshot: slots={} cpu_peak_bytes={} gs_peak_bytes={} ring_used_bytes={} ring_reserved_bytes={}",
			Capacity(), cpu, gs, used, (m_cpu_capacity + m_gs_capacity) * Capacity());
	}
	m_capture_cpu.Report("capture_cpu");
	m_capture_gs.Report("capture_gs");
	if (m_mtvu)
	{
		m_capture_vu1.Report("capture_vu1");
		m_vu1_drain.Report("vu1_drain");
	}
	m_drain.Report("gs_drain");
	if (m_probe_setup.count)
		m_probe_setup.Report("proof_setup");
	m_restore_cpu.Report("restore_cpu");
	m_restore_gs.Report("restore_gs");
	if (m_mtvu)
		m_restore_vu1.Report("restore_vu1");
	m_join.Report("gs_join");
	m_restore.Report("restore_elapsed");
	if (m_position.count)
		m_position.Report("replay_reposition");
	RollbackRAM::Report();
}

void RollbackSnapshots::ReportProof(u32 frames) const
{
	ReportMetrics();
	if (m_mtvu)
		Console.WriteLnFmt("Netplay snapshot: vu1_overwrite={}", static_cast<int>(frames != 0 && m_vu1_overwrites == frames));
	Console.WriteLnFmt("Netplay proof: restore frames={} restored={} cpu_overwrite={} gs_overwrite={}", frames, m_restored,
		static_cast<int>(frames != 0 && m_cpu_overwrites == frames), static_cast<int>(frames != 0 && m_gs_overwrites == frames));
}
