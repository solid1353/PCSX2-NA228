// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "common/Pcsx2Defs.h"

#ifdef ARCH_X86

#include "x86/BaseblockEx.h"

#include <gtest/gtest.h>

#include <array>
#include <vector>

namespace
{
	// A list of blocks as a recompiler keeps it, each given by where its code starts and how many instructions it
	// was compiled from. Removing a block writes to its host code in development builds, so each has a byte of it.
	class BlockList
	{
	public:
		BlockList()
		{
			m_blocks.SetJITCompile(&m_compiler);
		}

		void Add(u32 startpc, u32 instructions)
		{
			m_blocks.New(startpc, reinterpret_cast<uptr>(&m_code[m_count++]));
			m_blocks.Current().size = instructions;
			m_blocks.Finish(1);
			m_max_bytes = std::max(m_max_bytes, instructions * 4);
		}

		// The starts of the blocks that are left, in order.
		std::vector<u32> Starts()
		{
			std::vector<u32> starts;
			for (int index = 0; BASEBLOCKEX* block = m_blocks[index]; index++)
				starts.push_back(block->startpc);
			return starts;
		}

		BaseBlocks m_blocks;
		u32 m_max_bytes = 0;

	private:
		std::array<u8, 64> m_code{};
		u32 m_count = 0;
		u8 m_compiler = 0;
	};

	bool KeepNone(u32)
	{
		return false;
	}
} // namespace

// A long block reaches the range although a shorter one, which starts after it and ends before the range, lies
// between it and the range in the list.
TEST(BlockList, RemovesALongBlockBehindAShortOne)
{
	BlockList list;
	list.Add(0x100, 0x40); // [0x100, 0x200)
	list.Add(0x150, 4);    // [0x150, 0x160)
	list.Add(0x180, 0x20); // [0x180, 0x200)
	list.Add(0x200, 4);    // [0x200, 0x210)

	std::vector<u32> removed;
	list.m_blocks.RemoveOverlapping(0x1b8, 0x1bc, list.m_max_bytes, false, KeepNone, [&](u32 startpc) { removed.push_back(startpc); });

	EXPECT_EQ(removed, (std::vector<u32>{0x180, 0x100}));
	EXPECT_EQ(list.Starts(), (std::vector<u32>{0x150, 0x200}));
}

TEST(BlockList, RemovesOnlyBlocksWithCodeInTheRange)
{
	BlockList list;
	list.Add(0x100, 4); // ends where the range starts
	list.Add(0x110, 4);
	list.Add(0x11c, 4); // starts inside the range
	list.Add(0x120, 4); // starts where the range ends

	list.m_blocks.RemoveOverlapping(0x110, 0x120, list.m_max_bytes, false, KeepNone, [](u32) {});

	EXPECT_EQ(list.Starts(), (std::vector<u32>{0x100, 0x120}));
}

TEST(BlockList, KeepsTheBlockItIsToldToKeep)
{
	BlockList list;
	list.Add(0x100, 8);
	list.Add(0x104, 8);
	list.Add(0x108, 8);

	list.m_blocks.RemoveOverlapping(0x100, 0x200, list.m_max_bytes, false, [](u32 startpc) { return startpc == 0x104; }, [](u32) {});

	EXPECT_EQ(list.Starts(), (std::vector<u32>{0x104}));
}

TEST(BlockList, RemovesEveryBlockOverTheWholeAddressSpace)
{
	BlockList list;
	list.Add(0x00000100, 4);
	list.Add(0x00200000, 4);
	list.Add(0x1fc00000, 4);

	list.m_blocks.RemoveOverlapping(0, u64(1) << 32, 0xffffffffu, false, KeepNone, [](u32) {});

	EXPECT_TRUE(list.Starts().empty());
}

// The group around an instruction is every block that overlaps one compiled from it, directly or through others,
// and no block that only touches the group.
TEST(BlockList, RemovesTheGroupOfOverlappingBlocks)
{
	BlockList list;
	list.Add(0x0f0, 4);    // [0x0f0, 0x100) ends where the group starts
	list.Add(0x100, 0x80); // [0x100, 0x300)
	list.Add(0x120, 4);    // [0x120, 0x130) inside the first
	list.Add(0x200, 0x14); // [0x200, 0x250) inside the first
	list.Add(0x2f0, 8);    // [0x2f0, 0x310) overlaps the first's end
	list.Add(0x310, 4);    // [0x310, 0x320) starts where the group ends

	u32 lower = 0, upper = 0;
	list.m_blocks.RemoveGroup(0x260, list.m_max_bytes, false, lower, upper);

	EXPECT_EQ(lower, 0x100u);
	EXPECT_EQ(upper, 0x310u);
	EXPECT_EQ(list.Starts(), (std::vector<u32>{0x0f0, 0x310}));
}

TEST(BlockList, AGroupIsOneInstructionWhereNoBlockWasCompiled)
{
	BlockList list;
	list.Add(0x100, 4);
	list.Add(0x120, 4);

	u32 lower = 0, upper = 0;
	list.m_blocks.RemoveGroup(0x110, list.m_max_bytes, false, lower, upper);

	EXPECT_EQ(lower, 0x110u);
	EXPECT_EQ(upper, 0x114u);
	EXPECT_EQ(list.Starts(), (std::vector<u32>{0x100, 0x120}));
}

#endif // ARCH_X86
