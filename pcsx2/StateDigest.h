// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <initializer_list>
#include <string>
#include <utility>

/// A digest of the console's state at a netplay frame boundary (-netplay-digest): one XXH3 64-bit hash for each named
/// part of the state, so two runs of one recorded match can be compared frame by frame and the first difference
/// names its part. It only reads the state.
class StateDigest
{
public:
	StateDigest();
	~StateDigest();

	StateDigest(const StateDigest&) = delete;
	StateDigest& operator=(const StateDigest&) = delete;

	/// Starts a part, which hashes everything added until the next part starts or the line is taken.
	void Begin(const char* name);
	void Add(const void* data, size_t size);
	template <typename T>
	void AddValue(const T& value) { Add(&value, sizeof(value)); }

	/// Adds a copy of `size` bytes at `data` in which each pointer-sized field given, which lies inside them, holds
	/// the value given instead, so a host address never reaches the hash.
	void AddPatched(const void* data, size_t size, std::initializer_list<std::pair<const void*, u64>> fields);

	/// A part made of one block of memory.
	void Part(const char* name, const void* data, size_t size);

	/// Ends the last part and gives every part as "name=hash", 16 hex digits, separated by spaces; then starts over.
	std::string TakeLine();

private:
	void EndPart();

	// An XXH3_state_t, which the project's xxHash, inlined where it is used, can't name here.
	void* m_state;
	const char* m_part = nullptr;
	std::string m_line;
};

/// Every part of the console's CPU side that the rollback design's snapshot holds, in a fixed order.
void DigestConsole(StateDigest& digest);

// Add the state that only their own files can reach to the current part.
void rcntDigest(StateDigest& digest);
void rcntDigestFMV(StateDigest& digest);
void sprDigest(StateDigest& digest);
void dmacDigestQueued(StateDigest& digest);
void sif1DigestStall(StateDigest& digest);
void ipuDigestCarried(StateDigest& digest);
void ipuDigestFMV(StateDigest& digest);
void memDigestBA(StateDigest& digest);
void cdvdDigestNVRAM(StateDigest& digest);
void spu2DigestIrqDMA(StateDigest& digest);
void mVUDigestLpState(StateDigest& digest, int vu);
