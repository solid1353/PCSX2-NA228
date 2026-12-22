// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "NetplayChat.h"
#include "Host.h"
#include "IconsFontAwesome.h"
#include "Input/InputManager.h"
#include "common/StringUtil.h"
#include "common/Timer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>

namespace NetplayChat
{
	using Timer = Common::Timer;
	static constexpr size_t HISTORY = 1000;
	static constexpr size_t VISIBLE = 16;
	static constexpr size_t MAX_PENDING = 4;
	static constexpr const char* OSD_KEY = "NetplayChatNotifications";

	struct Rate
	{
		double allowance = 0;
		u64 last = 0;
		bool Take(u64 now, double per_second = 2, double burst = 3)
		{
			allowance = last ? std::min(burst, allowance + Timer::ConvertValueToSeconds(now - last) * per_second) : burst;
			last = now;
			if (allowance < 1)
				return false;
			allowance--;
			return true;
		}
	};

	struct Entry : Line
	{
		u32 id;
	};
	struct Pending
	{
		u32 id;
		std::string text;
		u64 first = 0;
		size_t attempts = 0;
	};
	struct Conversation
	{
		std::string names[2];
		std::deque<Entry> history;
		std::deque<Pending> pending;
		std::u32string draft;
		size_t caret = 0, anchor = 0, scroll = 0;
		u32 sent = 0, received = 0;
		u64 preview = 0, busy = 0;
		bool notifications = true;
		Rate outgoing, incoming;
	};
	static Conversation s_chat;
	static std::atomic<bool> s_enabled{false}, s_open{false};
	static std::mutex s_view_mutex;
	static std::shared_ptr<const View> s_view;

	struct Datagram
	{
		u32 id;
		size_t length;
		char text[MAX_BYTES];
	};
	static std::mutex s_mutex;
	static std::array<Datagram, 8> s_inbox;
	static size_t s_count = 0;
	static Rate s_packets;
	static std::atomic<bool> s_live{false};

	static std::string Encode(std::u32string_view text)
	{
		std::string result;
		for (char32_t c : text)
			StringUtil::EncodeAndAppendUTF8(result, c);
		return result;
	}

	static bool Visible(std::u32string_view text)
	{
		return std::any_of(text.begin(), text.end(), [](char32_t c) {
			return c != ' ' && c != 0xa0 && c != 0x1680 && !(c >= 0x2000 && c <= 0x200f) &&
			       c != 0x202f && c != 0x205f && c != 0x3000 && c != 0xfeff;
		});
	}

	// Normalize local paste only. Round-trip untrusted bytes to reject overlong encodings
	// and invalid continuations (DecodeUTF8 alone is permissive).
	static std::u32string Decode(std::string_view text, bool incoming)
	{
		std::u32string result;
		for (size_t i = 0; i < text.size() && result.size() < MAX_CHARACTERS;)
		{
			char32_t c;
			i += StringUtil::DecodeUTF8(text, i, &c);
			if (c == '\r' || c == '\n' || c == '\t' || c == 0x2028 || c == 0x2029)
			{
				if (c == '\r' && i < text.size() && text[i] == '\n')
					i++;
				c = ' ';
			}
			if (c < 0x20 || (c >= 0x7f && c <= 0x9f) || (c >= 0xd800 && c <= 0xdfff) ||
				(c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069) || c > 0x10ffff)
				continue;
			result.push_back(c);
		}
		if (incoming && (!Visible(result) || Encode(result) != text))
			return {};
		return result;
	}

	bool Enabled() { return s_enabled.load(std::memory_order_acquire); }
	bool Open() { return s_open.load(std::memory_order_acquire); }

	std::shared_ptr<const View> GetView()
	{
		std::lock_guard lock(s_view_mutex);
		return s_view;
	}

	static void SetView(std::shared_ptr<const View> view)
	{
		std::shared_ptr<const View> old;
		{
			std::lock_guard lock(s_view_mutex);
			old = std::move(s_view);
			s_view = std::move(view);
		}
	}

	static void Publish()
	{
		auto& c = s_chat;
		if (!Open() && !c.preview)
		{
			SetView(nullptr);
			return;
		}
		auto view = std::make_shared<View>();
		view->open = Open();
		view->names[0] = c.names[0];
		view->names[1] = c.names[1];
		if (view->open)
		{
			view->busy = c.busy != 0;
			view->scrolled = c.scroll != 0;
			view->draft = Encode(c.draft);
			view->characters = c.draft.size();
			view->caret = Encode(std::u32string_view(c.draft).substr(0, c.caret)).size();
			view->anchor = Encode(std::u32string_view(c.draft).substr(0, c.anchor)).size();
			for (size_t end = c.history.size() - c.scroll; end && view->lines.size() < VISIBLE; end--)
				view->lines.push_back(c.history[end - 1]);
		}
		else
		{
			view->preview_start = c.preview;
			view->lines.push_back(c.history.back());
		}
		SetView(std::move(view));
	}

	void Start(bool host, const NA228Detection::PlayerNames& players)
	{
		for (size_t i = 0; i < 2; i++)
		{
			auto& name = s_chat.names[host ? i : 1 - i];
			name = i == 0 ? "1P" : "2P";
			const auto* field = players.data() + i * NA228Detection::PLAYER_NAME_SIZE;
			if (field[0])
				name += " ";
			for (size_t j = 0; j + 1 < NA228Detection::PLAYER_NAME_SIZE && field[j]; j++)
			{
				const u8 ch = field[j];
				if ((ch >= 32 && ch < 127) || ch >= 160)
					StringUtil::EncodeAndAppendUTF8(name, ch);
			}
		}
		s_enabled.store(Host::GetBaseBoolSettingValue("Netplay", "EnableChat", true));
		s_live.store(true, std::memory_order_release);
	}

	void Stop()
	{
		if (!s_live.exchange(false))
			return;
		s_enabled.store(false);
		s_open.store(false);
		InputManager::ResetChatBindings();
		SetView(nullptr);
		s_chat = {};
		Host::RemoveKeyedOSDMessage(OSD_KEY);
		std::lock_guard lock(s_mutex);
		s_count = 0;
		s_packets = {};
		s_inbox = {};
	}

	static void ClearDraft()
	{
		s_chat.draft.clear();
		s_chat.caret = s_chat.anchor = s_chat.busy = 0;
	}

	void Activate(Action action)
	{
		if (!Enabled())
			return;
		auto& c = s_chat;
		if (action == Action::Notifications)
		{
			c.notifications = !c.notifications;
			c.preview = 0;
			Host::AddIconOSDMessage(OSD_KEY, c.notifications ? ICON_FA_BELL : ICON_FA_BELL_SLASH,
				c.notifications ? TRANSLATE_SV("Netplay", "Chat notifications enabled") : TRANSLATE_SV("Netplay", "Chat notifications disabled"));
		}
		else
		{
			s_open.store(action == Action::Open || (action == Action::Toggle && !Open()));
			c.preview = 0;
			c.scroll = 0;
		}
		Publish();
	}

	static void Append(u32 id, std::string text, bool local)
	{
		auto& c = s_chat;
		if (c.history.size() == HISTORY)
			c.history.pop_front();
		c.history.push_back({{std::move(text), local}, id});
		if (c.scroll)
			c.scroll = std::min(c.scroll + 1, c.history.size() - 1);
		if (!local && !Open() && c.notifications)
			c.preview = Timer::GetCurrentValue();
	}

	static void Submit(bool stay)
	{
		auto& c = s_chat;
		if (Visible(c.draft))
		{
			const u64 now = Timer::GetCurrentValue();
			if (c.pending.size() >= MAX_PENDING || !c.outgoing.Take(now))
			{
				c.busy = now;
				return;
			}
			c.pending.push_back({++c.sent, Encode(c.draft)});
			Append(c.sent, c.pending.back().text, true);
		}
		ClearDraft();
		c.scroll = 0;
		s_open.store(stay);
	}

	static void Scroll(int lines)
	{
		if (!Open() || s_chat.history.empty())
			return;
		s_chat.scroll = std::clamp(static_cast<int>(s_chat.scroll) + lines, 0, static_cast<int>(s_chat.history.size()) - 1);
		Publish();
	}

	void Type(const Key& key)
	{
		if (!Open())
			return;
		auto& c = s_chat;
		auto& text = c.draft;
		const size_t lo = std::min(c.caret, c.anchor);
		const size_t hi = std::max(c.caret, c.anchor);
		const auto move = [&](size_t pos) {
			c.caret = pos;
			if (!key.shift)
				c.anchor = pos;
		};
		const auto replace = [&](std::u32string value) {
			value.resize(std::min(value.size(), MAX_CHARACTERS - text.size() + hi - lo));
			text.replace(lo, hi - lo, value);
			c.anchor = c.caret = lo + value.size();
		};
		switch (key.edit)
		{
			case Edit::Send:
				if (!key.repeat && !key.alt && !key.control)
					Submit(key.shift);
				break;
			case Edit::Left:
				move(!key.shift && hi != lo ? lo : c.caret - (c.caret > 0));
				break;
			case Edit::Right:
				move(!key.shift && hi != lo ? hi : c.caret + (c.caret < text.size()));
				break;
			case Edit::Home:
				move(0);
				break;
			case Edit::End:
				move(text.size());
				break;
			case Edit::SelectAll:
				c.anchor = 0;
				c.caret = text.size();
				break;
			case Edit::Cut:
			case Edit::Copy:
				if (lo != hi)
				{
					Host::CopyTextToClipboard(Encode(std::u32string_view(text).substr(lo, hi - lo)));
					if (key.edit == Edit::Cut)
						replace({});
				}
				break;
			case Edit::Delete:
			case Edit::Backspace:
				if (lo != hi)
					replace({});
				else if (key.edit == Edit::Backspace && c.caret)
				{
					text.erase(--c.caret, 1);
					c.anchor = c.caret;
				}
				else if (key.edit == Edit::Delete && c.caret < text.size())
					text.erase(c.caret, 1);
				break;
			case Edit::Text:
			case Edit::Paste:
			{
				const bool paste = key.edit == Edit::Paste;
				if ((paste && key.repeat) || (!paste && (key.control != key.alt || key.text.empty())))
					return;
				auto value = Decode(paste ? Host::GetTextFromClipboard() : key.text, false);
				if (!value.empty())
					replace(std::move(value));
				break;
			}
			case Edit::Older:
				Scroll(1);
				return;
			case Edit::Newer:
				Scroll(-1);
				return;
		}
		Publish();
	}

	void Enqueue(u32 id, std::string_view text)
	{
		if (!s_live.load(std::memory_order_acquire) || !id || text.size() > MAX_BYTES)
			return;
		// Do not contend with gameplay or allocate on the ICE callback. Floods (including
		// invalid text and duplicate ACKs) consume a separate, bounded processing budget.
		std::unique_lock lock(s_mutex, std::try_to_lock);
		if (!lock || !s_live.load() || s_count == s_inbox.size() ||
			!s_packets.Take(Timer::GetCurrentValue(), 16, 12))
			return;
		auto& packet = s_inbox[s_count++];
		packet.id = id;
		packet.length = text.size();
		if (!text.empty())
			std::memcpy(packet.text, text.data(), text.size());
	}

	static void Receive(const Datagram& packet, Sender send, u64 now)
	{
		auto& c = s_chat;
		if (!packet.length)
		{
			if (!c.pending.empty() && c.pending.front().attempts && c.pending.front().id == packet.id)
				c.pending.pop_front();
			return;
		}
		if (packet.id < c.received)
			return;
		const std::string_view text(packet.text, packet.length);
		if (packet.id != c.received)
		{
			if (Decode(text, true).empty() || !c.incoming.Take(now))
				return;
			c.received = packet.id;
			if (Enabled())
			{
				Append(packet.id, std::string(text), false);
				Publish();
			}
		}
		// A receipt says nothing about display, whether chat is enabled, or game progress.
		send(packet.id, {});
	}

	void Service(Sender send)
	{
		auto& c = s_chat;
		std::array<Datagram, 2> batch;
		size_t count = 0;
		{
			std::unique_lock lock(s_mutex, std::try_to_lock);
			if (lock && s_count)
			{
				count = std::min(s_count, batch.size());
				std::copy_n(s_inbox.begin(), count, batch.begin());
				std::move(s_inbox.begin() + count, s_inbox.begin() + s_count, s_inbox.begin());
				s_count -= count;
			}
		}
		for (size_t i = 0; i < count; i++)
			Receive(batch[i], send, Timer::GetCurrentValue());

		const u64 now = Timer::GetCurrentValue();

		const bool hide_preview = c.preview && Timer::ConvertValueToSeconds(now - c.preview) >= 5;
		const bool hide_busy = c.busy && Timer::ConvertValueToSeconds(now - c.busy) >= 1;
		if (hide_preview || hide_busy)
		{
			if (hide_preview)
				c.preview = 0;
			if (hide_busy)
				c.busy = 0;
			Publish();
		}
		if (c.pending.empty())
			return;
		auto& front = c.pending.front();
		if (!front.first)
			front.first = now;
		const double elapsed = Timer::ConvertValueToMilliseconds(now - front.first);
		static constexpr double ATTEMPTS[] = {0, 250, 500, 1000, 2000};
		if (elapsed >= 4000)
		{
			for (auto it = c.history.rbegin(); it != c.history.rend(); ++it)
			{
				if (it->local && it->id == front.id)
				{
					it->unconfirmed = true;
					break;
				}
			}
			c.pending.pop_front();
			Publish();
		}
		else if (front.attempts < std::size(ATTEMPTS) && elapsed >= ATTEMPTS[front.attempts])
		{
			send(front.id, front.text);
			front.attempts++;
		}
	}
} // namespace NetplayChat
