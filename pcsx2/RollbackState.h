// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "StateDigest.h"

#include <cstring>
#include <span>
#include <vector>

// One traversal describes what can survive a boundary. A snapshot is local to this VM and its
// memory mappings. Only the digest needs a host-independent representation of pointers.
class RollbackState
{
public:
	enum class Mode { Capture, Restore };

	explicit RollbackState(StateDigest& digest) : m_digest(&digest) {}
	RollbackState(Mode mode, std::span<u8> bytes) : m_mode(mode), m_bytes(bytes) {}

	bool Restoring() const { return m_mode == Mode::Restore; }
	StateDigest* Digest() const { return m_digest; }
	bool Good() const { return m_ok; }
	size_t Size() const { return m_size; }

	void Begin(const char* name)
	{
		if (m_digest)
			m_digest->Begin(name);
	}

	// For large memories restored page by page.
	u8* Take(size_t size)
	{
		if (size > m_bytes.size())
		{
			m_ok = false;
			return nullptr;
		}
		u8* ptr = m_bytes.data();
		m_bytes = m_bytes.subspan(size);
		m_size += size;
		return ptr;
	}

	void Add(void* data, size_t size)
	{
		if (size == 0)
			return;
		if (m_digest)
			m_digest->Add(data, size);
		else if (u8* bytes = Take(size))
		{
			if (Restoring())
				std::memcpy(data, bytes, size);
			else
				std::memcpy(bytes, data, size);
		}
	}

	template <typename T>
	void AddValue(T& value) { Add(&value, sizeof(value)); }

	void Part(const char* name, void* data, size_t size)
	{
		Begin(name);
		Add(data, size);
	}

private:
	StateDigest* m_digest = nullptr;
	Mode m_mode = Mode::Capture;
	std::span<u8> m_bytes;
	size_t m_size = 0;
	bool m_ok = true;
};

void TransferConsole(RollbackState& state);
void TransferVU1(RollbackState& state);

#ifdef _M_X86
struct IopRestoreRange
{
	u32 start;
	u32 end;
};

void iopRecClearRollback(const u8* saved, std::vector<IopRestoreRange>& ranges);
#endif

// State owned by individual devices.
void rcntState(RollbackState& state);
void rcntStateFMV(RollbackState& state);
void sprState(RollbackState& state);
void dmacStateQueued(RollbackState& state);
void sif1StateStall(RollbackState& state);
void ipuStateCarried(RollbackState& state);
void ipuStateFMV(RollbackState& state);
void memStateBA(RollbackState& state);
void cdvdStateNVRAM(RollbackState& state);
void spu2StateIrqDMA(RollbackState& state);
void mVUState(RollbackState& state, int vu);
void gsStateWritten(RollbackState& state);
void vmBootState(RollbackState& state);
void deci2State(RollbackState& state);
void firewireState(RollbackState& state);
