// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "StateDigest.h"

#include <gtest/gtest.h>

#define XXH_STATIC_LINKING_ONLY 1
#define XXH_INLINE_ALL 1
#include <xxhash.h>

#include <cstdio>
#include <string>

namespace
{
	std::string Hex(u64 hash)
	{
		char text[17];
		std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(hash));
		return text;
	}

	struct WithPointer
	{
		u32 before;
		u8* pointer;
		u32 after;
	};
} // namespace

TEST(StateDigest, LineNamesEachPartWithItsHash)
{
	const u8 first[] = {1, 2, 3};
	const u32 second = 0x12345678;
	StateDigest digest;
	digest.Part("first", first, sizeof(first));
	digest.Begin("second");
	digest.AddValue(second);
	EXPECT_EQ(digest.TakeLine(),
		"first=" + Hex(XXH3_64bits(first, sizeof(first))) + " second=" + Hex(XXH3_64bits(&second, sizeof(second))));
}

TEST(StateDigest, PieceByPieceHashesAsOneBlock)
{
	const u8 bytes[] = {9, 8, 7, 6, 5, 4};
	StateDigest digest;
	digest.Begin("part");
	digest.Add(bytes, 2);
	digest.Add(bytes + 2, 4);
	EXPECT_EQ(digest.TakeLine(), "part=" + Hex(XXH3_64bits(bytes, sizeof(bytes))));
}

TEST(StateDigest, TakingTheLineStartsOver)
{
	const u8 byte = 1;
	StateDigest digest;
	digest.Part("a", &byte, 1);
	digest.TakeLine();
	digest.Part("b", &byte, 1);
	EXPECT_EQ(digest.TakeLine(), "b=" + Hex(XXH3_64bits(&byte, 1)));
	EXPECT_EQ(digest.TakeLine(), "");
}

TEST(StateDigest, PatchedPointersLeaveTheHostAddressOut)
{
	u8 one = 0, two = 0;
	WithPointer a{};
	a.before = 5;
	a.pointer = &one;
	a.after = 6;
	WithPointer b = a;
	b.pointer = &two;

	StateDigest digest;
	digest.Begin("a");
	digest.AddPatched(&a, sizeof(a), {{&a.pointer, 7}});
	digest.Begin("b");
	digest.AddPatched(&b, sizeof(b), {{&b.pointer, 7}});
	const std::string line = digest.TakeLine();
	EXPECT_EQ(line.substr(2, 16), line.substr(21, 16));

	// The source keeps its pointer.
	EXPECT_EQ(a.pointer, &one);
}

#include "common/Threading.h"
#include <atomic>
#include <thread>

TEST(WorkSemaTimeout, HandlesTimeoutConcurrentNotifyAndWaitForEmpty)
{
	Threading::WorkSema sema;

	// Timeout returns false when idle, and a subsequent CheckForWork sees no leaked token.
	EXPECT_FALSE(sema.WaitForWorkTimeout(5));
	EXPECT_FALSE(sema.CheckForWork());

	// WaitForEmpty returns promptly while the worker is sleeping in WaitForWorkTimeout,
	// and concurrent NotifyOfWork never loses a wakeup or leaks a semaphore token.
	std::atomic<bool> stop{false};
	std::atomic<u32> produced{0};
	std::atomic<u32> consumed{0};
	std::thread worker([&]() {
		while (!stop.load(std::memory_order_acquire))
		{
			sema.WaitForWorkTimeout(2);
			consumed.store(produced.load(std::memory_order_acquire), std::memory_order_release);
		}
		consumed.store(produced.load(std::memory_order_acquire), std::memory_order_release);
		sema.CheckForWork();
	});

	for (u32 i = 1; i <= 200; i++)
	{
		produced.store(i, std::memory_order_release);
		sema.NotifyOfWork();
		if (i % 7 == 0)
			ASSERT_TRUE(sema.WaitForEmpty());
	}
	ASSERT_TRUE(sema.WaitForEmpty());
	EXPECT_EQ(consumed.load(std::memory_order_acquire), 200u);

	stop.store(true, std::memory_order_release);
	sema.NotifyOfWork();
	worker.join();
	EXPECT_FALSE(sema.WaitForWorkTimeout(2));
}
