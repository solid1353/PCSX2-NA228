// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "StateDigest.h"

#include "common/Assertions.h"

#include "fmt/format.h"

#define XXH_STATIC_LINKING_ONLY 1
#define XXH_INLINE_ALL 1
#include <xxhash.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <vector>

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
