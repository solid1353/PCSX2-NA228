// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <QtCore/QThread>
#include <QtCore/QSemaphore>

#include "common/ProgressCallback.h"
#include "common/Timer.h"
#include "pcsx2/GameList.h"

#include <atomic>

class GameListRefreshThread;

class AsyncRefreshProgressCallback : public BaseProgressCallback
{
public:
	AsyncRefreshProgressCallback(bool popup_on_error, GameListRefreshThread* parent);

	void Cancel();
	bool IsCancelled() const override;

	void SetStatusText(const char* text) override;
	void SetProgressRange(u32 range) override;
	void SetProgressValue(u32 value) override;
	void SetTitle(const char* title) override;
	void DisplayError(const char* message) override;
	void DisplayWarning(const char* message) override;
	void DisplayInformation(const char* message) override;
	void DisplayDebugMessage(const char* message) override;
	void ModalError(const char* message) override;
	bool ModalConfirmation(const char* message) override;
	void ModalInformation(const char* message) override;

private:
	void fireUpdate();

	GameListRefreshThread* m_parent;
	std::atomic_bool m_cancel_requested{false};
	Common::Timer m_last_update_time;
	QString m_status_text;
	int m_last_range = 1;
	int m_last_value = 0;
	bool m_popup_on_error = false;
};

class GameListRefreshThread final : public QThread
{
	Q_OBJECT

public:
	GameListRefreshThread(bool invalidate_cache, bool popup_on_error, bool idle);
	~GameListRefreshThread();

	void cancel();
	bool isIdleRefresh() const { return m_idle; }
	bool completed() const { return m_complete && !m_progress.IsCancelled(); }
	const std::vector<std::string>& directories() const { return m_directories; }
	std::vector<GameList::Entry> takeEntries() { return std::move(m_entries); }

Q_SIGNALS:
	void refreshProgress(const QString& status, int current, int total);
	void refreshComplete();

protected:
	void run();

private:
	AsyncRefreshProgressCallback m_progress;
	bool m_invalidate_cache;
	bool m_idle;
	bool m_complete = false;
	std::vector<std::string> m_directories;
	std::vector<GameList::Entry> m_entries;
};
