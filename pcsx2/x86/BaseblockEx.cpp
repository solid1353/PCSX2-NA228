// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "BaseblockEx.h"

void BaseBlocks::New(u32 startpc, uptr fnptr)
{
	pxAssert(current == -1);
	pxAssert(!Get(startpc) || Get(startpc)->startpc != startpc);

	std::pair<linkiter_t, linkiter_t> range = links.equal_range(startpc);
	for (linkiter_t i = range.first; i != range.second; ++i)
		*(u32*)i->second = fnptr - (i->second + 4);

	current = blocks.insert(startpc, fnptr);
}

int BaseBlocks::LastIndex(u32 startpc) const
{
	if (0 == blocks.size())
		return -1;

	int imin = 0, imax = blocks.size() - 1;

	while (imin != imax)
	{
		const int imid = (imin + imax + 1) >> 1;

		if (blocks[imid].startpc > startpc)
			imax = imid - 1;
		else
			imin = imid;
	}

	return imin;
}

#if 0
BASEBLOCKEX* BaseBlocks::GetByX86(uptr ip)
{
	if (0 == blocks.size())
		return 0;

	int imin = 0, imax = blocks.size() - 1;

	while(imin != imax) {
		const int imid = (imin+imax+1)>>1;

		if (blocks[imid].fnptr > ip)
			imax = imid - 1;
		else
			imin = imid;
	}

	if (ip < blocks[imin].fnptr ||
		ip >= blocks[imin].fnptr + blocks[imin].x86size)
		return 0;

	return &blocks[imin];
}
#endif

void BaseBlocks::Link(u32 pc, s32* jumpptr)
{
	BASEBLOCKEX* targetblock = Get(pc);
	if (targetblock && targetblock->startpc == pc)
		*jumpptr = (s32)(targetblock->fnptr - (sptr)(jumpptr + 1));
	else
		*jumpptr = (s32)(recompiler - (sptr)(jumpptr + 1));

	BASEBLOCKEX& source = Current();
	const auto site = links.emplace(pc, (uptr)jumpptr);
	if (free_link)
	{
		const u32 index = free_link;
		LinkHandle& handle = link_handles[index - 1];
		free_link = handle.next;
		handle = {site, source.first_link};
		source.first_link = index;
	}
	else
	{
		link_handles.push_back({site, source.first_link});
		source.first_link = static_cast<u32>(link_handles.size());
	}
}

void BaseBlocks::RetireLinks(u32 head, bool defer)
{
	// Reuse the handles themselves for the deferred list, even in a fault handler.
	// Until the next safe boundary, these sites must still follow their targets.
	u32& list = defer ? deferred_links : free_link;
	while (head)
	{
		LinkHandle& handle = link_handles[head - 1];
		if (!defer)
		{
			links.erase(handle.site);
			handle.site = {};
		}
		const u32 next = handle.next;
		handle.next = list;
		list = head;
		head = next;
	}
}

void BaseBlocks::Remove(int first, int last, bool defer_links)
{
	pxAssert(first <= last);
	pxAssert(current < first || current > last);

	// Retire the entire slice before looking up incoming jumps. This includes
	// self-loops and jumps between blocks that are disappearing together.
	for (int idx = first; idx <= last; idx++)
		RetireLinks(blocks[idx].first_link, defer_links);

	for (int idx = first; idx <= last; idx++)
	{
		const auto range = links.equal_range(blocks[idx].startpc);
		for (auto i = range.first; i != range.second; ++i)
			*(u32*)i->second = recompiler - (i->second + 4);

		// Trap an unexpected entry in development builds. A callback can still
		// return inside the block, so keep everything after its first byte intact.
		if (IsDevBuild)
			memset((void*)blocks[idx].fnptr, 0xcc, 1);
	}

	if (current > last)
		current -= last - first + 1;
	blocks.erase(first, last + 1);
}
