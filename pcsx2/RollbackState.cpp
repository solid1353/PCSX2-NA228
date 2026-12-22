// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "RollbackState.h"

#include "Common.h"
#include "CDVD/CDVD.h"
#include "CDVD/Ps1CD.h"
#include "COP0.h"
#include "Counters.h"
#include "GS.h"
#include "Gif.h"
#include "Gif_Unit.h"
#include "Hw.h"
#include "IopCounters.h"
#include "IopHw.h"
#include "IPU/IPU.h"
#include "IPU/IPU_Fifo.h"
#include "IPU/IPU_MultiISA.h"
#include "IPU/IPUdma.h"
#include "MTVU.h"
#include "Netplay.h"
#include "R3000A.h"
#include "R5900.h"
#include "RollbackRAM.h"
#include "RollbackPerfBench.h"
#include "Sif.h"
#include "SIO/Memcard/MemoryCardProtocol.h"
#include "SIO/Multitap/MultitapProtocol.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Pad/PadBase.h"
#include "SIO/Sio.h"
#include "SIO/Sio0.h"
#include "SIO/Sio2.h"
#include "SPU2/defs.h"
#include "SPU2/spu2.h"
#include "Vif_Dma.h"
#include "Vif_Dynarec.h"
#include "VUmicro.h"
#include "ps2/BiosTools.h"
#include "vtlb.h"

#include <algorithm>
#include <array>
#include <vector>

extern bool hBlanking;
extern bool vBlanking;

// A host pointer into a block, as an offset from the block's start, or all ones when it is null.
static u64 OffsetIn(const void* pointer, const void* block)
{
	return pointer ? static_cast<u64>(static_cast<const u8*>(pointer) - static_cast<const u8*>(block)) : ~u64(0);
}

static void TransferGifPath(RollbackState& state, Gif_Path& path)
{
	// The path's parse state and the packet bytes the CPU still owns, from the start of the packet being assembled:
	// what it queued to the GS thread before that, how far the GS thread has read (readAmount) and where the host
	// buffer lies are not the console's.
	state.AddValue(path.buffSize);
	state.AddValue(path.buffLimit);
	state.AddValue(path.curSize);
	state.AddValue(path.curOffset);
	state.AddValue(path.dmaRewind);
	state.AddValue(path.gifTag);
	state.AddValue(path.gsPack);
	state.AddValue(path.idx);
	state.AddValue(path.state);
	const u32 start = std::min(path.gsPack.offset, path.curSize);
	state.Add(path.buffer + start, path.curSize - start);
}

static void TransferVU(RollbackState& state, VURegs& vu)
{
	if (state.Digest())
		state.Digest()->AddPatched(&vu, sizeof(vu), {{&vu.Mem, 0}, {&vu.Micro, 0}});
	else
		state.AddValue(vu);
}

#ifdef _M_X86
static void RestoreIopRam(u8* ram, const u8* saved, u32 size)
{
	constexpr u32 page = 4096;
	constexpr u32 magic = 0x41e00000;
	const bool mirrored = size < Ps2MemSize::TotalIopRam;
	std::array<u32, Ps2MemSize::TotalIopRam / page> dirty;
	size_t count = 0;
	std::vector<IopRestoreRange> ranges;

	const auto word = [](const u8* data, u32 offset) {
		u32 value;
		std::memcpy(&value, data + offset, sizeof(value));
		return value;
	};

	// irxImportTableAddr walks back from the stub, starting 0x18 bytes
	// before it and stopping strictly short of 0x2000. RAM can repeat.
	const auto imports = [&](u32 header) {
		const u32 start = header + 0x18;
		const u32 end = header + 0x2000;
		if (start < size)
			ranges.push_back({start, std::min(end, size)});
		if (mirrored && end > size)
			ranges.push_back({std::max(start, size) - size, end - size});
	};

	for (u32 offset = 0; offset < size; offset += page)
	{
		if (std::memcmp(ram + offset, saved + offset, page) == 0)
			continue;
		dirty[count++] = offset;
		const u32 end = offset + page;
		u32 run = end;
		for (u32 w = offset; w < end; w += 4)
		{
			const u32 old_word = word(ram, w);
			const u32 new_word = word(saved, w);
			if (old_word == new_word)
			{
				if (run != end)
				{
					ranges.push_back({run, w});
					run = end;
				}
				continue;
			}

			if (run == end)
				run = w;
			if (old_word == magic || new_word == magic)
				imports(w);

			// psxRecompileIrxImport also reads the eight-byte library name.
			// A disappearing header is covered by the change to its magic.
			for (u32 delta : {12u, 16u})
			{
				if (w < delta && !mirrored)
					continue;
				const u32 header = (w - delta) & (size - 1);
				if (word(saved, header) == magic)
					imports(header);
			}
		}
		if (run != end)
			ranges.push_back({run, end});
	}

	// Keep both images intact until the compiler has checked its lookahead.
	if (count)
		iopRecClearRollback(saved, ranges);
	for (size_t i = 0; i < count; i++)
		std::memcpy(ram + dirty[i], saved + dirty[i], page);
	if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active && bench.phase == RollbackPerfBench::Phase::Restore)
		bench.trial.res_iop_changed += static_cast<u32>(count);
}
#endif

static void TransferRAM(RollbackState& state, bool ee)
{
	u8* const ram = ee ? eeMem->Main : iopMem->Main;
	const u32 size = ee ? Ps2MemSize::ExposedRam : Ps2MemSize::ExposedIopRam;
	state.Begin(ee ? "ee_ram" : "iop_ram");
	if (!state.Restoring())
	{
		if (!ee || state.Digest())
		{
			if (!ee && !state.Digest())
			{
				const auto t0 = Common::Timer::GetCurrentValue();
				state.Add(ram, size);
				if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active)
				{
					const u64 dt = Common::Timer::GetCurrentValue() - t0;
					if (bench.phase == RollbackPerfBench::Phase::RerunCap)
						bench.trial.rerun_cap_iop_ram += dt;
					else if (bench.phase == RollbackPerfBench::Phase::NormalCap)
						bench.trial.norm_cap_iop_ram += dt;
				}
			}
			else
				state.Add(ram, size);
		}
		else if (u8* saved = state.Take(size))
			RollbackRAM::Capture(saved);
		return;
	}

	const u8* const saved = state.Take(size);
	if (!saved)
		return;
	if (ee)
		return RollbackRAM::Restore(saved);
	const auto t0 = Common::Timer::GetCurrentValue();
#ifdef _M_X86
	if (psxCpu == &psxRec)
	{
		RestoreIopRam(ram, saved, size);
		if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active && bench.phase == RollbackPerfBench::Phase::Restore)
			bench.trial.restore_iop_ram += Common::Timer::GetCurrentValue() - t0;
		return;
	}
#endif
	constexpr u32 page = 4096;
	for (u32 offset = 0; offset < size; offset += page)
	{
		if (std::memcmp(ram + offset, saved + offset, page) == 0)
			continue;
		std::memcpy(ram + offset, saved + offset, page);
	}
	if (auto& bench = RollbackPerfBench::Get(); bench.enabled && bench.trial.active && bench.phase == RollbackPerfBench::Phase::Restore)
		bench.trial.restore_iop_ram += Common::Timer::GetCurrentValue() - t0;
}

static void TransferTLB(RollbackState& state)
{
	state.Begin("tlb");
	if (state.Restoring())
	{
		tlbs saved[std::size(tlb)];
		state.AddValue(saved);
		if (state.Good() && std::memcmp(tlb, saved, sizeof(tlb)) != 0)
		{
			// Remove old mappings before installing any new ones, including exchanged entries.
			for (int i = 0; i < static_cast<int>(std::size(tlb)); i++)
			{
				if (std::memcmp(&tlb[i], &saved[i], sizeof(tlbs)) != 0)
					UnmapTLB(tlb[i], i);
			}
			for (int i = 0; i < static_cast<int>(std::size(tlb)); i++)
			{
				if (std::memcmp(&tlb[i], &saved[i], sizeof(tlbs)) != 0)
				{
					tlb[i] = saved[i];
					MapTLB(tlb[i], i);
				}
			}
			Cpu->ClearAll();
		}
	}
	else
		state.AddValue(tlb);
	state.AddValue(cachedTlbs);
}

static void TransferFIFO(RollbackState& state, std::deque<u8>& fifo)
{
	size_t size = fifo.size();
	state.AddValue(size);
	if (state.Restoring())
		fifo.resize(size);
	for (u8& byte : fifo)
		state.AddValue(byte);
}

static void TransferPeripheralState(RollbackState& state)
{
	// Even a disconnected slot accepts protocol commands, e.g. SET_TERMINATOR.
	// Cards themselves are disabled for the whole session.
	state.AddValue(g_MultitapArr);
	state.AddValue(g_MemoryCardProtocol);
	for (auto& port : mcds)
	{
		for (_mcd& card : port)
		{
			bool selected = mcd == &card;
			state.AddValue(selected);
			if (state.Restoring() && selected)
				mcd = &card;
			state.AddValue(card.currentCommand);
			state.AddValue(card.term);
			state.AddValue(card.goodSector);
			state.AddValue(card.msb);
			state.AddValue(card.lsb);
			state.AddValue(card.sectorAddr);
			state.AddValue(card.transferAddr);
			state.AddValue(card.FLAG);
			state.AddValue(card.autoEjectTicks);
			size_t size = card.buf.size();
			state.AddValue(size);
			if (state.Restoring())
				card.buf.resize(size);
			state.Add(card.buf.data(), size);
		}
	}
}

void TransferVU1(RollbackState& state)
{
	state.Part("vu1_data", vuRegs[1].Mem, VU1_MEMSIZE);
	state.Part("vu1_code", vuRegs[1].Micro, VU1_PROGSIZE);
	state.Begin("vu1");
	TransferVU(state, vuRegs[1]);
#ifdef _M_X86
	mVUState(state, 1);
#endif
	state.AddValue(vu1Thread.vif);
	state.AddValue(vu1Thread.vifRegs);
	state.AddValue(vu1Thread.vuFBRST);
	for (size_t i = 0; i < 4; ++i)
	{
		unsigned int cycles = vu1Thread.vuCycles[i].load(std::memory_order_relaxed);
		state.AddValue(cycles);
		if (state.Restoring())
			vu1Thread.vuCycles[i].store(cycles, std::memory_order_relaxed);
	}
	state.AddValue(vu1Thread.vuCycleIdx);
	u32 interrupts = vu1Thread.mtvuInterrupts.load(std::memory_order_relaxed);
	state.AddValue(interrupts);
	if (state.Restoring())
		vu1Thread.mtvuInterrupts.store(interrupts, std::memory_order_relaxed);
	u64 signal = vu1Thread.gsSignal.load(std::memory_order_relaxed);
	state.AddValue(signal);
	if (state.Restoring())
		vu1Thread.gsSignal.store(signal, std::memory_order_relaxed);
	u64 label = vu1Thread.gsLabel.load(std::memory_order_relaxed);
	state.AddValue(label);
	if (state.Restoring())
		vu1Thread.gsLabel.store(label, std::memory_order_relaxed);
	TransferGifPath(state, gifUnit.gifPath[GIF_PATH_1]);
}

void TransferConsole(RollbackState& state)
{
	const bool split_vu1 = THREAD_VU1 && !state.Digest();

	// The memories.
	TransferRAM(state, true);
	TransferRAM(state, false);
	state.Part("scratchpad", eeMem->Scratch, Ps2MemSize::Scratch);
	state.Part("ee_hw", eeHw, Ps2MemSize::Hardware);
	state.AddValue(rdram_sdevid);
	TransferFIFO(state, ee_sio_rx_fifo);
	deci2State(state);
	const u32 old_icfg = psxHu32(HW_ICFG);
	state.Part("iop_hw", iopHw, Ps2MemSize::IopHardware);
	firewireState(state);
	if (state.Restoring() && ((old_icfg ^ psxHu32(HW_ICFG)) & 8))
		psxCpu->Reset();
	state.Part("iop_page", iopMem->P, sizeof(iopMem->P));
	state.Part("sif_regs", iopMem->Sif, sizeof(iopMem->Sif));
	state.Part("gs_regs", g_RealGSMem, Ps2MemSize::GSregs);
	gsStateWritten(state);
	state.Part("vu0_data", vuRegs[0].Mem, VU0_MEMSIZE);
	state.Part("vu0_code", vuRegs[0].Micro, VU0_PROGSIZE);
	if (!split_vu1)
	{
		state.Part("vu1_data", vuRegs[1].Mem, VU1_MEMSIZE);
		state.Part("vu1_code", vuRegs[1].Micro, VU1_PROGSIZE);
	}
	if (!state.Digest())
	{
		auto& bench = RollbackPerfBench::Get();
		if (bench.enabled && bench.trial.active && bench.count_diffs && state.Restoring())
		{
			// Measure how many 4 KiB SPU2 pages actually changed (only in diff-counting diagnostic runs).
			const u8* saved_spu = state.Take(sizeof(_spu2mem));
			if (saved_spu)
			{
				const u8* live = reinterpret_cast<const u8*>(_spu2mem);
				u32 diff_pages = 0;
				for (u32 off = 0; off < sizeof(_spu2mem); off += 4096)
				{
					if (std::memcmp(live + off, saved_spu + off, 4096) != 0)
						diff_pages++;
				}
				if (bench.phase == RollbackPerfBench::Phase::Restore)
					bench.trial.res_spu2_changed += diff_pages;
				const auto t0 = Common::Timer::GetCurrentValue();
				std::memcpy(_spu2mem, saved_spu, sizeof(_spu2mem));
				const u64 dt = Common::Timer::GetCurrentValue() - t0;
				if (bench.phase == RollbackPerfBench::Phase::Restore)
					bench.trial.restore_spu2_ram += dt;
			}
		}
		else
		{
			const auto t0 = Common::Timer::GetCurrentValue();
			state.Part("spu2_ram", _spu2mem, sizeof(_spu2mem));
			if (bench.enabled && bench.trial.active)
			{
				const u64 dt = Common::Timer::GetCurrentValue() - t0;
				if (bench.phase == RollbackPerfBench::Phase::Restore)
					bench.trial.restore_spu2_ram += dt;
				else if (bench.phase == RollbackPerfBench::Phase::RerunCap)
					bench.trial.rerun_cap_spu2_ram += dt;
				else if (bench.phase == RollbackPerfBench::Phase::NormalCap)
					bench.trial.norm_cap_spu2_ram += dt;
			}
		}
	}
	else
		state.Part("spu2_ram", _spu2mem, sizeof(_spu2mem));
	state.Part("spu2_regs", spu2regs, sizeof(spu2regs));

	// Both recompilers decode into .code and write it before interpreter fallbacks.
	// Keep it in the local copy. Its value at a dispatcher return depends on cache hits.
	if (state.Digest())
	{
		cpuRegisters cpu = cpuRegs;
		cpu.code = 0;
		state.Part("cpu", &cpu, sizeof(cpu));
		psxRegisters iop = psxRegs;
		iop.code = 0;
		state.Part("iop", &iop, sizeof(iop));
	}
	else
	{
		const u32 config = cpuRegs.CP0.n.Config;
		state.AddValue(cpuRegs);
		state.AddValue(psxRegs);
		if (state.Restoring() && ((config ^ cpuRegs.CP0.n.Config) & (1u << 18)))
			Cpu->ClearAll();
	}
	state.Part("fpu", &fpuRegs, sizeof(fpuRegs));
	TransferTLB(state);

	state.Begin("boot");
	state.AddValue(NoOSD);
	state.AddValue(ParamsRead);
	state.AddValue(AllowParams1);
	state.AddValue(AllowParams2);
	state.AddValue(configParams1);
	state.AddValue(configParams2);
	vmBootState(state);
	// The BIOS uses instant DMA. At ELF entry this game also changes both VU clamp
	// modes. Only that transition can change the session's locked CPU configuration.
	const auto old_fixes = EmuConfig.Gamefixes;
	const auto old_recompiler = EmuConfig.Cpu.Recompiler;
	state.AddValue(EmuConfig.Gamefixes);
	state.AddValue(EmuConfig.Cpu.Recompiler);
	if (state.Restoring() && (old_fixes != EmuConfig.Gamefixes || old_recompiler != EmuConfig.Cpu.Recompiler))
	{
		Cpu->ClearAll();
		CpuVU0->Reset();
		CpuVU1->Reset();
	}

	state.Begin("cycles");
	state.AddValue(EEsCycle);
	state.AddValue(EEoCycle);
	state.AddValue(PSXCLK);
	if (state.Digest())
	{
		// Also compare the two clocks independently of the layout of the native registers.
		state.AddValue(cpuRegs.cycle);
		state.AddValue(psxRegs.cycle);
	}

	state.Begin("ee_counters");
	rcntState(state);

	state.Begin("iop_counters");
	state.Add(psxCounters, sizeof(psxCounters));
	state.AddValue(psxNextStartCounter);
	state.AddValue(psxNextDeltaCounter);
	state.AddValue(hBlanking);
	state.AddValue(vBlanking);

	state.Begin("spr_dma");
	sprState(state);

	state.Begin("vif");
	state.AddValue(vif0);
	state.AddValue(vif1);
	state.AddValue(g_vif0Cycles);
	state.AddValue(g_vif1Cycles);
	for (nVifStruct& unpack : nVif)
	{
		// A partial unpack waiting for its next transfer; the rest of the struct is the unpack recompiler's cache.
		state.AddValue(unpack.bSize);
		state.Add(unpack.buffer, unpack.bSize);
	}

	state.Begin("gif");
	state.AddValue(gifUnit.stat);
	state.AddValue(gifUnit.gsSIGNAL);
	state.AddValue(gifUnit.gsFINISH);
	state.AddValue(gifUnit.lastTranType);
	for (u32 i = 0; i < 3; ++i)
	{
		Gif_Path& path = gifUnit.gifPath[i];
		if (split_vu1 && i == GIF_PATH_1)
		{
			if (!state.Restoring() && path.mtvu.fakePackets != 0)
				Netplay::OnMTVUFakePackets(path.mtvu.fakePackets);
			state.AddValue(path.mtvu.fakePackets);
		}
		else
		{
			TransferGifPath(state, path);
		}
	}
	state.AddValue(gif);
	state.AddValue(gif_fifo);

	state.Begin("ipu");
	state.AddValue(ipu_fifo);
	state.AddValue(g_BP);
	state.Add(g_ipu_vqclut, sizeof(g_ipu_vqclut));
	state.Add(g_ipu_thresh, sizeof(g_ipu_thresh));
	state.AddValue(coded_block_pattern);
	state.AddValue(decoder);
	state.AddValue(ipu_cmd);
	state.AddValue(IPUCoreStatus);
	state.AddValue(IPU1Status);

	state.Begin("sif");
	state.AddValue(sif0);
	state.AddValue(sif1);
	state.AddValue(sif2);

	state.Part("sio0", &g_Sio0, sizeof(g_Sio0));

	state.Begin("sio2");
	state.AddValue(g_Sio2);
	// Heap containers: their bytes, not the container.
	TransferFIFO(state, g_Sio2FifoIn);
	TransferFIFO(state, g_Sio2FifoOut);
	TransferPeripheralState(state);

	state.Begin("pads");
	for (u32 slot = 0; slot < Pad::NUM_CONTROLLER_PORTS; slot++)
	{
		if (PadBase* pad = Pad::GetPad(static_cast<u8>(slot)))
			pad->StateSaved(state);
	}

	if (state.Restoring() && CDVDsys_GetSourceType() == CDVD_SourceType::Iso)
		DrainISORead();
	state.Part("cdvd", &cdvd, sizeof(cdvd));
	if (state.Restoring() && cdvd.Reading && cdvd.ReadErr == 0)
		cdvd.ReadErr = DoCDVDreadTrack(cdvd.SeekCompleted ? cdvd.CurrentSector : cdvd.SeekToSector, cdvd.ReadMode);
	state.Begin("cdr");
	if (state.Digest())
		state.Digest()->AddPatched(&cdr, sizeof(cdr), {{&cdr.pTransfer, OffsetIn(cdr.pTransfer, cdr.Transfer)}});
	else
		state.AddValue(cdr);

	state.Begin("spu2");
	for (V_Core& core : Cores)
	{
		if (!state.Digest())
		{
			state.AddValue(core);
			continue;
		}
		// Host pointers: DMA positions as offsets into IOP RAM, each voice's decoded block as its cache line.
		std::vector<u8> copy(reinterpret_cast<const u8*>(&core), reinterpret_cast<const u8*>(&core) + sizeof(core));
		const auto patch = [&copy, &core](const void* field, u64 value) {
			std::memcpy(&copy[static_cast<const u8*>(field) - reinterpret_cast<const u8*>(&core)], &value, sizeof(void*));
		};
		patch(&core.DMAPtr, OffsetIn(core.DMAPtr, iopMem->Main));
		patch(&core.DMARPtr, OffsetIn(core.DMARPtr, iopMem->Main));
		for (V_Voice& voice : core.Voices)
			patch(&voice.SBuffer, OffsetIn(voice.SBuffer, pcm_cache_data));
		state.Add(copy.data(), copy.size());
	}
	state.AddValue(Spdif);
	state.AddValue(OutPos);
	state.AddValue(InputPos);
	state.AddValue(Cycles);
	state.AddValue(PlayMode);
	state.AddValue(lClocks);

	state.Begin("vu0");
	TransferVU(state, vuRegs[0]);
	if (!split_vu1)
	{
		state.Begin("vu1");
		TransferVU(state, vuRegs[1]);
	}
#ifdef _M_X86
	mVUState(state, 0);
	if (!split_vu1)
		mVUState(state, 1);
#endif

	state.Begin("ba_dve");
	memStateBA(state);

	// What the snapshot holds that savestates leave out.
	state.Begin("iop_event_action");
	state.AddValue(iopEventAction);

	state.Begin("queued_dma");
	dmacStateQueued(state);

	state.Begin("sif1_dma_stall");
	sif1StateStall(state);

	state.Begin("ipu_carried");
	state.Add(g_ipu_indx4, sizeof(g_ipu_indx4));
	ipuStateCarried(state);

	state.Begin("fmv");
	rcntStateFMV(state);
	state.AddValue(FMVstarted);
	state.AddValue(EnableFMV);
	state.AddValue(eecount_on_last_vdec);
	ipuStateFMV(state);

	state.Begin("spu2_irq_dma");
	spu2StateIrqDMA(state);

	// Decoded samples can still be in use after their cache entry was invalidated.
	// Discard the cache keys before putting those active samples back through SBuffer.
	if (state.Restoring())
	{
		for (PcmCacheEntry& entry : pcm_cache_data)
			entry.Validated = false;
	}
	state.Begin("spu2_voice_blocks");
	for (V_Core& core : Cores)
	{
		for (V_Voice& voice : core.Voices)
		{
			if (voice.SBuffer)
				state.Add(voice.SBuffer, pcm_DecodedSamplesPerBlock * sizeof(s16));
		}
	}

	state.Begin("nvram");
	cdvdStateNVRAM(state);

	state.Begin("pad_inputs");
	for (u32 slot = 0; slot < Pad::NUM_CONTROLLER_PORTS; slot++)
	{
		if (PadBase* pad = Pad::GetPad(static_cast<u8>(slot)))
			pad->StateInputs(state);
	}
}

void DigestConsole(StateDigest& digest)
{
	RollbackState state(digest);
	TransferConsole(state);
}
