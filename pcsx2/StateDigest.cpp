// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "StateDigest.h"

#include "Common.h"
#include "CDVD/CDVD.h"
#include "CDVD/Ps1CD.h"
#include "Counters.h"
#include "GS.h"
#include "Gif.h"
#include "Gif_Unit.h"
#include "IopCounters.h"
#include "IPU/IPU.h"
#include "IPU/IPU_Fifo.h"
#include "IPU/IPU_MultiISA.h"
#include "IPU/IPUdma.h"
#include "R3000A.h"
#include "R5900.h"
#include "Sif.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Pad/PadBase.h"
#include "SIO/Sio0.h"
#include "SIO/Sio2.h"
#include "SPU2/defs.h"
#include "SPU2/spu2.h"
#include "Vif_Dma.h"
#include "Vif_Dynarec.h"
#include "VUmicro.h"

#include "common/Assertions.h"

#include "fmt/format.h"

#define XXH_STATIC_LINKING_ONLY 1
#define XXH_INLINE_ALL 1
#include <xxhash.h>

#include <cstring>
#include <vector>

extern bool hBlanking;
extern bool vBlanking;

StateDigest::StateDigest()
	: m_state(XXH3_createState())
{
}

StateDigest::~StateDigest()
{
	XXH3_freeState(static_cast<XXH3_state_t*>(m_state));
}

void StateDigest::Begin(const char* name)
{
	EndPart();
	m_part = name;
	XXH3_64bits_reset(static_cast<XXH3_state_t*>(m_state));
}

void StateDigest::Add(const void* data, size_t size)
{
	pxAssert(m_part);
	XXH3_64bits_update(static_cast<XXH3_state_t*>(m_state), data, size);
}

void StateDigest::AddPatched(const void* data, size_t size, std::initializer_list<std::pair<const void*, u64>> fields)
{
	std::vector<u8> copy(static_cast<const u8*>(data), static_cast<const u8*>(data) + size);
	for (const auto& [field, value] : fields)
	{
		const size_t offset = static_cast<size_t>(static_cast<const u8*>(field) - static_cast<const u8*>(data));
		pxAssert(offset + sizeof(void*) <= size);
		std::memset(&copy[offset], 0, sizeof(void*));
		std::memcpy(&copy[offset], &value, std::min(sizeof(value), sizeof(void*)));
	}
	Add(copy.data(), copy.size());
}

void StateDigest::Part(const char* name, const void* data, size_t size)
{
	Begin(name);
	Add(data, size);
}

void StateDigest::EndPart()
{
	if (!m_part)
		return;
	if (!m_line.empty())
		m_line += ' ';
	fmt::format_to(std::back_inserter(m_line), "{}={:016x}", m_part, XXH3_64bits_digest(static_cast<XXH3_state_t*>(m_state)));
	m_part = nullptr;
}

std::string StateDigest::TakeLine()
{
	EndPart();
	return std::exchange(m_line, std::string());
}

// A host pointer into a block, as an offset from the block's start, or all ones when it is null.
static u64 OffsetIn(const void* pointer, const void* block)
{
	return pointer ? static_cast<u64>(static_cast<const u8*>(pointer) - static_cast<const u8*>(block)) : ~u64(0);
}

static void DigestGifPath(StateDigest& digest, const Gif_Path& path)
{
	// The path's parse state and the packet bytes the CPU still owns, from the start of the packet being assembled:
	// what it queued to the GS thread before that, how far the GS thread has read (readAmount) and where the host
	// buffer lies are not the console's.
	digest.AddValue(path.buffSize);
	digest.AddValue(path.buffLimit);
	digest.AddValue(path.curSize);
	digest.AddValue(path.curOffset);
	digest.AddValue(path.dmaRewind);
	digest.AddValue(path.gifTag);
	digest.AddValue(path.gsPack.offset);
	digest.AddValue(path.gsPack.size);
	digest.AddValue(path.gsPack.cycles);
	digest.AddValue(path.idx);
	digest.AddValue(path.state);
	const u32 start = std::min(path.gsPack.offset, path.curSize);
	digest.Add(path.buffer + start, path.curSize - start);
}

static void DigestVU(StateDigest& digest, const VURegs& vu)
{
	digest.AddPatched(&vu, sizeof(vu), {{&vu.Mem, 0}, {&vu.Micro, 0}});
}

void DigestConsole(StateDigest& digest)
{
	// The memories.
	digest.Part("ee_ram", eeMem->Main, Ps2MemSize::ExposedRam);
	digest.Part("iop_ram", iopMem->Main, Ps2MemSize::ExposedIopRam);
	digest.Part("scratchpad", eeMem->Scratch, Ps2MemSize::Scratch);
	digest.Part("ee_hw", eeHw, Ps2MemSize::Hardware);
	digest.Part("iop_hw", iopHw, Ps2MemSize::IopHardware);
	digest.Part("iop_page", iopMem->P, sizeof(iopMem->P));
	digest.Part("sif_regs", iopMem->Sif, sizeof(iopMem->Sif));
	digest.Part("gs_regs", g_RealGSMem, Ps2MemSize::GSregs);
	digest.Part("vu0_data", vuRegs[0].Mem, VU0_MEMSIZE);
	digest.Part("vu0_code", vuRegs[0].Micro, VU0_PROGSIZE);
	digest.Part("vu1_data", vuRegs[1].Mem, VU1_MEMSIZE);
	digest.Part("vu1_code", vuRegs[1].Micro, VU1_PROGSIZE);
	digest.Part("spu2_ram", _spu2mem, sizeof(_spu2mem));
	digest.Part("spu2_regs", spu2regs, sizeof(spu2regs));

	// What PCSX2's savestates hold besides. The recompilers write each instruction they compile into cpuRegs.code and
	// psxRegs.code, which nothing reads back, so those are left out.
	{
		cpuRegisters cpu = cpuRegs;
		cpu.code = 0;
		digest.Part("cpu", &cpu, sizeof(cpu));
	}
	digest.Part("fpu", &fpuRegs, sizeof(fpuRegs));
	{
		psxRegisters iop = psxRegs;
		iop.code = 0;
		digest.Part("iop", &iop, sizeof(iop));
	}
	digest.Begin("tlb");
	digest.Add(tlb, sizeof(tlb));
	digest.AddValue(cachedTlbs);

	digest.Begin("cycles");
	digest.AddValue(EEsCycle);
	digest.AddValue(EEoCycle);

	digest.Begin("ee_counters");
	rcntDigest(digest);

	digest.Begin("iop_counters");
	digest.Add(psxCounters, sizeof(psxCounters));
	digest.AddValue(psxNextStartCounter);
	digest.AddValue(psxNextDeltaCounter);
	digest.AddValue(hBlanking);
	digest.AddValue(vBlanking);

	digest.Begin("spr_dma");
	sprDigest(digest);

	digest.Begin("vif");
	digest.AddValue(vif0);
	digest.AddValue(vif1);
	digest.AddValue(g_vif0Cycles);
	digest.AddValue(g_vif1Cycles);
	for (const nVifStruct& unpack : nVif)
	{
		// A partial unpack waiting for its next transfer; the rest of the struct is the unpack recompiler's cache.
		digest.AddValue(unpack.bSize);
		digest.Add(unpack.buffer, unpack.bSize);
	}

	digest.Begin("gif");
	digest.AddValue(gifUnit.stat);
	digest.AddValue(gifUnit.gsSIGNAL);
	digest.AddValue(gifUnit.gsFINISH);
	digest.AddValue(gifUnit.lastTranType);
	for (const Gif_Path& path : gifUnit.gifPath)
		DigestGifPath(digest, path);
	digest.AddValue(gif);
	digest.AddValue(gif_fifo);

	digest.Begin("ipu");
	digest.AddValue(ipu_fifo);
	digest.AddValue(g_BP);
	digest.Add(g_ipu_vqclut, sizeof(g_ipu_vqclut));
	digest.Add(g_ipu_thresh, sizeof(g_ipu_thresh));
	digest.AddValue(coded_block_pattern);
	digest.AddValue(decoder);
	digest.AddValue(ipu_cmd);
	digest.AddValue(IPUCoreStatus);
	digest.AddValue(IPU1Status);

	digest.Begin("sif");
	digest.AddValue(sif0);
	digest.AddValue(sif1);

	digest.Part("sio0", &g_Sio0, sizeof(g_Sio0));

	digest.Begin("sio2");
	digest.AddValue(g_Sio2);
	// Heap containers: their bytes, not the container.
	for (const std::deque<u8>* fifo : {&g_Sio2FifoIn, &g_Sio2FifoOut})
	{
		const u64 size = fifo->size();
		digest.AddValue(size);
		for (const u8 byte : *fifo)
			digest.AddValue(byte);
	}

	digest.Begin("pads");
	for (u32 slot = 0; slot < Pad::NUM_CONTROLLER_PORTS; slot++)
	{
		if (const PadBase* pad = Pad::GetPad(static_cast<u8>(slot)))
			pad->DigestSaved(digest);
	}

	digest.Part("cdvd", &cdvd, sizeof(cdvd));
	digest.Begin("cdr");
	digest.AddPatched(&cdr, sizeof(cdr), {{&cdr.pTransfer, OffsetIn(cdr.pTransfer, cdr.Transfer)}});

	digest.Begin("spu2");
	for (const V_Core& core : Cores)
	{
		// Host pointers: DMA positions as offsets into IOP RAM, each voice's decoded block as its cache line.
		std::vector<u8> copy(reinterpret_cast<const u8*>(&core), reinterpret_cast<const u8*>(&core) + sizeof(core));
		const auto patch = [&copy, &core](const void* field, u64 value) {
			std::memcpy(&copy[static_cast<const u8*>(field) - reinterpret_cast<const u8*>(&core)], &value, sizeof(void*));
		};
		patch(&core.DMAPtr, OffsetIn(core.DMAPtr, iopMem->Main));
		patch(&core.DMARPtr, OffsetIn(core.DMARPtr, iopMem->Main));
		for (const V_Voice& voice : core.Voices)
			patch(&voice.SBuffer, OffsetIn(voice.SBuffer, pcm_cache_data));
		digest.Add(copy.data(), copy.size());
	}
	digest.AddValue(Spdif);
	digest.AddValue(OutPos);
	digest.AddValue(InputPos);
	digest.AddValue(Cycles);
	digest.AddValue(PlayMode);
	digest.AddValue(lClocks);

	digest.Begin("vu0");
	DigestVU(digest, vuRegs[0]);
	digest.Begin("vu1");
	DigestVU(digest, vuRegs[1]);
#ifdef _M_X86
	digest.Begin("mvu0_lpstate");
	mVUDigestLpState(digest, 0);
	digest.Begin("mvu1_lpstate");
	mVUDigestLpState(digest, 1);
#endif

	digest.Begin("ba_dve");
	memDigestBA(digest);

	// What the snapshot holds that savestates leave out.
	digest.Begin("iop_event_action");
	digest.AddValue(iopEventAction);

	digest.Begin("queued_dma");
	dmacDigestQueued(digest);

	digest.Begin("sif1_dma_stall");
	sif1DigestStall(digest);

	digest.Begin("ipu_carried");
	digest.Add(g_ipu_indx4, sizeof(g_ipu_indx4));
	ipuDigestCarried(digest);

	digest.Begin("fmv");
	rcntDigestFMV(digest);
	digest.AddValue(FMVstarted);
	digest.AddValue(EnableFMV);
	digest.AddValue(eecount_on_last_vdec);
	ipuDigestFMV(digest);

	digest.Begin("spu2_irq_dma");
	spu2DigestIrqDMA(digest);

	digest.Begin("spu2_voice_blocks");
	for (const V_Core& core : Cores)
	{
		for (const V_Voice& voice : core.Voices)
		{
			if (voice.SBuffer)
				digest.Add(voice.SBuffer, pcm_DecodedSamplesPerBlock * sizeof(s16));
		}
	}

	digest.Begin("nvram");
	cdvdDigestNVRAM(digest);

	digest.Begin("pad_inputs");
	for (u32 slot = 0; slot < Pad::NUM_CONTROLLER_PORTS; slot++)
	{
		if (const PadBase* pad = Pad::GetPad(static_cast<u8>(slot)))
			pad->DigestInputs(digest);
	}
}
