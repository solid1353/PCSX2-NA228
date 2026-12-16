// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <algorithm>
#include <cstring>
#include <map>
#include <type_traits>
#include <utility>
#include <vector>

#include "common/Assertions.h"

// Every potential jump point in the PS2's addressable memory has a BASEBLOCK
// associated with it. So that means a BASEBLOCK for every 4 bytes of PS2
// addressable memory.  Yay!
struct BASEBLOCK
{
	uptr m_pFnptr;

	__inline uptr GetFnptr() const { return m_pFnptr; }
	void __inline SetFnptr(uptr ptr) { m_pFnptr = ptr; }
};

// extra block info (only valid for start of fn)
struct BASEBLOCKEX
{
	uptr fnptr;
	u32 startpc;
	u32 size;    // The size in dwords (equivalent to the number of instructions)
	u32 x86size; // The size in byte of the translated x86 instructions
	u32 first_link; // Outgoing jumps emitted by this generation. Zero ends the list.

#ifdef PCSX2_DEVBUILD
	// Could be useful to instrument the block
	//u32 visited; // number of times called
	//u64 ltime; // regs it assumes to have set already
#endif
};

static_assert(std::is_trivially_copyable_v<BASEBLOCKEX>);

class BaseBlockArray
{
	s32 _Reserved;
	s32 _Size;
	BASEBLOCKEX* blocks;

	__fi void resize(s32 size)
	{
		pxAssert(size > 0);
		BASEBLOCKEX* newMem = new BASEBLOCKEX[size];
		if (blocks)
		{
			memcpy(newMem, blocks, _Reserved * sizeof(BASEBLOCKEX));
			delete[] blocks;
		}
		blocks = newMem;
		pxAssert(blocks != NULL);
	}

	void reserve(u32 size)
	{
		resize(size);
		_Reserved = size;
	}

public:
	~BaseBlockArray()
	{
		if (blocks)
			delete[] blocks;
	}

	BaseBlockArray(s32 size)
		: _Reserved(0)
		, _Size(0)
		, blocks(NULL)
	{
		reserve(size);
	}

	int insert(u32 startpc, uptr fnptr)
	{
		if (_Size + 1 >= _Reserved)
		{
			reserve(_Reserved + 0x2000); // some games requires even more!
		}

		// Insert the the new BASEBLOCKEX by startpc order
		int imin = 0, imax = _Size, imid;

		while (imin < imax)
		{
			imid = (imin + imax) >> 1;

			if (blocks[imid].startpc > startpc)
				imax = imid;
			else
				imin = imid + 1;
		}

		pxAssert(imin == _Size || blocks[imin].startpc > startpc);

		if (imin < _Size)
		{
			// make a hole for a new block.
			memmove(blocks + imin + 1, blocks + imin, (_Size - imin) * sizeof(BASEBLOCKEX));
		}

		memset((blocks + imin), 0, sizeof(BASEBLOCKEX));
		blocks[imin].startpc = startpc;
		blocks[imin].fnptr = fnptr;

		_Size++;
		return imin;
	}

	__fi BASEBLOCKEX& operator[](int idx) const
	{
		return *(blocks + idx);
	}

	void clear()
	{
		_Size = 0;
	}

	__fi u32 size() const
	{
		return _Size;
	}

	__fi void erase(s32 first, s32 last)
	{
		int range = last - first;

		if (last < _Size)
		{
			memmove(blocks + first, blocks + last, (_Size - last) * sizeof(BASEBLOCKEX));
		}

		_Size -= range;
	}
};

class BaseBlocks
{
protected:
	typedef std::multimap<u32, uptr>::iterator linkiter_t;

	// switch to a hash map later?
	std::multimap<u32, uptr> links;
	uptr recompiler;
	BaseBlockArray blocks;

	// The block array moves on insertion and erasure. Only keep indices across those
	// operations. Each one-based handle identifies exactly one entry in links.
	struct LinkHandle
	{
		linkiter_t site;
		u32 next;
	};
	std::vector<LinkHandle> link_handles;
	u32 free_link = 0;
	u32 deferred_links = 0;
	int current = -1;

	void RetireLinks(u32 head, bool defer);
	void Remove(int first, int last, bool defer_links);

public:
	BaseBlocks()
		: recompiler(0)
		, blocks(0x4000)
	{
	}

	void SetJITCompile(const void *recompiler_)
	{
		recompiler = reinterpret_cast<uptr>(recompiler_);
	}

	void New(u32 startpc, uptr fnptr);

	BASEBLOCKEX& Current()
	{
		pxAssert(current >= 0);
		return blocks[current];
	}

	const BASEBLOCKEX& Finish(u32 x86size)
	{
		BASEBLOCKEX& block = Current();
		block.x86size = x86size;
		current = -1;
		return block;
	}

	// A callback can return into removed code and still take its outgoing jumps.
	// Call this only once no such code can resume.
	void FlushDeferredLinks()
	{
		if (deferred_links)
			RetireLinks(std::exchange(deferred_links, 0), false);
	}

	int LastIndex(u32 startpc) const;
	//BASEBLOCKEX* GetByX86(uptr ip);

	__fi int Index(u32 startpc) const
	{
		int idx = LastIndex(startpc);

		if ((idx == -1) || (startpc < blocks[idx].startpc) ||
			((blocks[idx].size) && (startpc >= blocks[idx].startpc + blocks[idx].size * 4)))
			return -1;
		else
			return idx;
	}

	__fi BASEBLOCKEX* operator[](int idx)
	{
		if (idx < 0 || idx >= (int)blocks.size())
			return 0;

		return &blocks[idx];
	}

	__fi BASEBLOCKEX* Get(u32 startpc)
	{
		return (*this)[Index(startpc)];
	}

	void Link(u32 pc, s32* jumpptr);

	// Blocks overlap: a block runs from its first instruction to where its own code ends, whatever was compiled before
	// it, so code reached at two places is in two blocks. Among blocks sorted by where they start, one further down
	// can still reach an address when it is longer than those above it. So the two walks below go down until even
	// the longest block would end before what they look for: max_block_bytes, the most code any block here was
	// compiled from.

	// Removes every block compiled from code in [addr, end), in whole or in part, except those keep(startpc) says to
	// keep, after calling removed(startpc) for each.
	template <typename Keep, typename Removed>
	void RemoveOverlapping(u32 addr, u64 end, u32 max_block_bytes, bool defer_links, Keep keep, Removed removed)
	{
		if (end <= addr || blocks.size() == 0)
			return;

		// The blocks to remove come in runs of neighbours, [blockidx + 1, last], each removed as it ends.
		int last = -1;
		int blockidx = LastIndex(static_cast<u32>(std::min<u64>(end - 4, 0xffffffffu)));

		for (; BASEBLOCKEX* block = (*this)[blockidx]; blockidx--)
		{
			const u64 blockstart = block->startpc;
			if (blockstart + max_block_bytes <= addr)
				break;

			const u64 blockend = blockstart + static_cast<u64>(block->size) * 4;
			if (blockstart < end && blockend > addr && !keep(block->startpc))
			{
				removed(block->startpc);
				if (last < 0)
					last = blockidx;
			}
			else if (last >= 0)
			{
				Remove(blockidx + 1, last, defer_links);
				last = -1;
			}
		}

		if (last >= 0)
			Remove(blockidx + 1, last, defer_links);
	}

	// Removes the group of blocks around the instruction at pc: those compiled from it, those that overlap them, and
	// so on, until no block left overlaps the group. Gives the stretch of code the group was compiled from,
	// [lowerextent, upperextent), which is [pc, pc + 4) when no block was compiled from pc.
	void RemoveGroup(u32 pc, u32 max_block_bytes, bool defer_links, u32& lowerextent, u32& upperextent)
	{
		lowerextent = pc;
		upperextent = pc + 4;

		// Every block between the lowest one found and pc starts inside the group, so belongs to it.
		const int lastidx = LastIndex(pc);
		int first = lastidx + 1;

		for (int blockidx = lastidx; BASEBLOCKEX* block = (*this)[blockidx]; blockidx--)
		{
			if (static_cast<u64>(block->startpc) + max_block_bytes <= lowerextent)
				break;

			if (block->startpc < upperextent && static_cast<u64>(block->startpc) + static_cast<u64>(block->size) * 4 > lowerextent)
			{
				lowerextent = std::min(lowerextent, block->startpc);
				first = blockidx;
			}
		}

		int last = first - 1;

		for (int blockidx = first; BASEBLOCKEX* block = (*this)[blockidx]; blockidx++)
		{
			if (block->startpc >= upperextent)
				break;

			upperextent = std::max(upperextent, block->startpc + block->size * 4);
			last = blockidx;
		}

		if (last >= first)
			Remove(first, last, defer_links);
	}

	__fi void Reset()
	{
		current = -1;
		deferred_links = 0;
		free_link = 0;
		link_handles.clear();
		blocks.clear();
		links.clear();
	}
};

#define PC_GETBLOCK_(x, reclut) ((BASEBLOCK*)(reclut[((u32)(x)) >> 16] + (x) * (sizeof(BASEBLOCK) / 4)))

/**
 * Add a page to the recompiler lookup table
 *
 * Will associate `reclut[pagebase + pageidx]` with `mapbase[mappage << 14]`
 * Will associate `hwlut[pagebase + pageidx]` with `pageidx << 16`
 */
static inline void recLUT_SetPage(uptr reclut[0x10000], u32 hwlut[0x10000],
                                  BASEBLOCK* mapbase, uint pagebase, uint pageidx, uint mappage)
{
	// this value is in 64k pages!
	uint page = pagebase + pageidx;

	pxAssert(page < 0x10000);
	reclut[page] = (uptr)&mapbase[((s32)mappage - (s32)page) << 14];
	if (hwlut)
		hwlut[page] = 0u - (pagebase << 16);
}

static_assert(sizeof(BASEBLOCK) == 8, "BASEBLOCK is not 8 bytes");
