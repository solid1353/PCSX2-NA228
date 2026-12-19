// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "PINEDebugger.h"
#include "DebugTools/DebugInterface.h"
#include "R5900OpcodeTables.h"

#include <gtest/gtest.h>

namespace
{
	using namespace PINEServer::Debugger;

	TEST(PINEDebugger, ParsesOneCommandAtATime)
	{
		const std::vector<u8> data{1, 2, 4, 0x10, 0x20, 0x30, 0x40, 4, 0, 0, 0, 2, 0, 'r', '1', 0x28, 1};
		u32 consumed = 0;
		const auto point = ParseRequest(0x26, data, consumed);
		ASSERT_TRUE(point);
		EXPECT_EQ(consumed, 15u);
		EXPECT_EQ(point->cpu, 2);
		EXPECT_EQ(point->kind, 4);
		EXPECT_EQ(point->argument, 0x40302010u);
		EXPECT_EQ(point->size, 4u);
		EXPECT_EQ(point->expression, "r1");
		for (u32 n = 0; n < 15; ++n)
			EXPECT_FALSE(ParseRequest(0x26, std::span(data).first(n), consumed));
		ASSERT_TRUE(ParseRequest(0x28, std::span(data).subspan(16), consumed));
		EXPECT_EQ(consumed, 1u);
	}

	TEST(PINEDebugger, RejectsInvalidPointsAndUnboundedRuns)
	{
		u32 consumed = 0;
		std::vector<u8> point{1, 1, 1, 0xfc, 0xff, 0xff, 0xff, 4, 0, 0, 0, 0, 0};
		EXPECT_TRUE(ParseRequest(0x26, point, consumed));
		point[3] = 0xfd;
		EXPECT_FALSE(ParseRequest(0x26, point, consumed));
		point[3] = 1;
		EXPECT_FALSE(ParseRequest(0x26, point, consumed));
		point[2] = 3;
		point[7] = 0;
		EXPECT_FALSE(ParseRequest(0x26, point, consumed));

		std::vector<u8> run{1, 1, 0, 5, 0, 0, 0, 2, 0, 'p', 'c'};
		EXPECT_TRUE(ParseRequest(0x29, run, consumed));
		run[2] = 1;
		EXPECT_FALSE(ParseRequest(0x29, run, consumed));
		run[2] = 0;
		run[3] = 0;
		EXPECT_FALSE(ParseRequest(0x29, run, consumed));
		run[3] = 1;
		run[10] = 0;
		EXPECT_FALSE(ParseRequest(0x29, run, consumed));
		run[1] = 3;
		EXPECT_FALSE(ParseRequest(0x22, run, consumed));
	}

	TEST(PINEDebugger, DistinguishesIOPTransfersFromEEInstructions)
	{
		const u32 load = DebugInterface::GetInstructionFlags(BREAKPOINT_IOP, 50u << 26);
		const u32 store = DebugInterface::GetInstructionFlags(BREAKPOINT_IOP, 58u << 26);
		EXPECT_EQ(load, IS_MEMORY | IS_LOAD | MEMTYPE_WORD);
		EXPECT_EQ(store, IS_MEMORY | IS_STORE | MEMTYPE_WORD);
		EXPECT_EQ(DebugInterface::GetInstructionFlags(BREAKPOINT_IOP, 55u << 26) & IS_MEMORY, 0u);
		EXPECT_NE(DebugInterface::GetInstructionFlags(BREAKPOINT_EE, 55u << 26) & IS_MEMORY, 0u);
	}

	TEST(PINEDebugger, RejectsInvalidConditionsWithoutReadingUnmappedMemory)
	{
		auto& debug = DebugInterface::get(BREAKPOINT_IOP);
		u64 result = 0;
		std::string error;
		EXPECT_TRUE(debug.evaluateExpression("1 + 1 == 2", result, error));
		EXPECT_EQ(result, 1u);
		for (const char* text : {"[0x1c000000,4]", "[1", "1,2", "1?2", "1:2", "1 << 40"})
			EXPECT_FALSE(debug.evaluateExpression(text, result, error)) << text;
	}

	TEST(PINEDebugger, ComputesSignedAndPartialMemoryRanges)
	{
		const Access negative = GetAccess(0x1000, 0xfffc, MEMTYPE_WORD);
		EXPECT_EQ(negative.address, 0xffcu);
		EXPECT_EQ(negative.size, 4u);
		const Access left = GetAccess(0x1000, 5, MEMTYPE_WORD | IS_LEFT);
		EXPECT_EQ(left.address, 0x1004u);
		EXPECT_EQ(left.size, 2u);
		const Access right = GetAccess(0x1000, 5, MEMTYPE_DWORD | IS_RIGHT);
		EXPECT_EQ(right.address, 0x1005u);
		EXPECT_EQ(right.size, 3u);
		const Access quad = GetAccess(0x1000, 15, MEMTYPE_QWORD);
		EXPECT_EQ(quad.address, 0x1000u);
		EXPECT_EQ(quad.size, 16u);
	}
}
