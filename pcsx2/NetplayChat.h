// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "NA228Detection.h"
#include "common/Pcsx2Types.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace NetplayChat
{
	inline constexpr size_t MAX_CHARACTERS = 160;
	inline constexpr size_t MAX_BYTES = MAX_CHARACTERS * 4;
	enum class Action : u8
	{
		Open,
		Close,
		Toggle,
		Notifications
	};
	enum class Edit : u8
	{
		Text,
		Send,
		Backspace,
		Delete,
		Left,
		Right,
		Home,
		End,
		SelectAll,
		Copy,
		Cut,
		Paste,
		Older,
		Newer
	};
	struct Key
	{
		std::string text;
		Edit edit = Edit::Text;
		bool shift = false;
		bool control = false;
		bool alt = false;
		bool repeat = false;
	};

	// Only the CPU thread edits a conversation. The GS thread sees one immutable, bounded window.
	struct Line
	{
		std::string text;
		bool local = false;
		bool unconfirmed = false;
	};
	struct View
	{
		std::string names[2];
		std::vector<Line> lines;
		std::string draft;
		size_t caret = 0, anchor = 0, characters = 0;
		bool open = false, busy = false, scrolled = false;
		u64 preview_start = 0;
	};
	std::shared_ptr<const View> GetView();
	void Start(bool host, const NA228Detection::PlayerNames& players);
	void Stop();
	bool Enabled();
	bool Open();
	void Activate(Action action);
	void Type(const Key& key);

	// Called on the network callback thread, separately from the input inbox.
	void Enqueue(u32 id, std::string_view text);
	// Called once per ordinary frame, after sending and receiving game input.
	using Sender = void (*)(u32 id, std::string_view text);
	void Service(Sender send);
} // namespace NetplayChat
