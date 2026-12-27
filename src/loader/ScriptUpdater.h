/*
 * Scriptgate MQ: Lua script updates for the launcher.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License, version 2, as published by
 * the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

enum class ScriptStatus
{
	Missing,       // not on this PC
	Current,       // the approved version, installed by this launcher
	Update,        // installed by this launcher; a newer version is approved
	Different,     // the folder exists but was not installed here
	Protected,     // a git checkout or a link to another folder: never touched
};

struct ScriptEntry
{
	int id = 0;
	std::string title;
	std::string folder;
	std::string version;
	std::string commit;
	std::string command;
	std::string plugins;
	ScriptStatus status = ScriptStatus::Missing;
	bool selected = false;
	std::string error;         // why the last install failed
};

struct ScriptPaths
{
	std::string siteUrl;                // ends with a slash
	std::filesystem::path lua;          // the folder /lua run starts scripts from
	std::filesystem::path backups;      // replaced files are saved in a dated folder in here
	std::filesystem::path record;       // checksums of the files this launcher installed
	std::filesystem::path account;      // this PC's key for the site, encrypted for the Windows user
	std::function<void(const std::string&)> openUrl;
};

// The scripts folder named in the text of MQ2Lua.yaml, or "lua" when it names none.
std::string FindLuaDir(const std::string& yaml);

// Installs and updates Lua scripts from the site. No UI code in here; all work is done on one worker thread.
//
// The site gives scripts to members only. Connect() opens the site in the browser, where the member approves this
// PC; the launcher then collects a key that can list and download scripts and nothing else.
//
// Files are replaced with care: a file the player changed is kept, a replaced file is backed up first, nothing is
// deleted, and if a script can't be installed completely the old files are put back.
class ScriptUpdater
{
public:
	enum class Phase { Idle, Connecting, Loading, Installing, Failed };

	struct Progress
	{
		Phase phase = Phase::Idle;
		std::string message;      // what it is doing, or the result
		bool success = true;      // whether message is good news
		int done = 0;
		int total = 0;
	};

	explicit ScriptUpdater(ScriptPaths paths);
	~ScriptUpdater();

	ScriptUpdater(const ScriptUpdater&) = delete;
	ScriptUpdater& operator=(const ScriptUpdater&) = delete;

	// Each of these is ignored while busy.
	void Connect();
	void Disconnect();
	void Refresh();
	void InstallSelected();
	void Cancel() { m_cancel = true; }

	bool Busy() const { return m_busy; }
	bool Connected() const { return m_connected; }
	Progress GetProgress() const;
	std::string GetName() const;      // the member's display name
	std::string GetCode() const;      // shown here and in the browser while connecting

	// Call fn(std::vector<ScriptEntry>&) with the entries locked. Keep it short.
	template <typename Fn>
	void WithEntries(Fn&& fn)
	{
		std::scoped_lock lock(m_mutex);
		fn(m_entries);
	}

private:
	struct Installed
	{
		std::string commit;
		std::map<std::string, std::string> files;     // path inside the script's folder -> sha256 as published
	};
	struct Reply
	{
		long status = 0;
		std::string body;
		std::string commit;
		std::string error;        // empty when the server answered 200
	};

	template <typename Fn> void Run(Phase phase, Fn&& fn);
	void DoConnect();
	void DoDisconnect();
	void DoRefresh();
	void DoInstall();
	std::string InstallOne(const ScriptEntry& entry, const std::filesystem::path& backupDir, int& kept);   // returns an error, or empty
	Reply Post(const std::string& action, const std::vector<std::pair<std::string, std::string>>& fields, uint64_t maxSize);
	ScriptStatus GetStatus(const ScriptEntry& entry) const;
	void SetProgress(Phase phase, std::string message, bool success = true);
	void LoadKey();
	bool SaveKey();
	void ForgetKey();
	void LoadRecord();
	bool SaveRecord();

	const ScriptPaths m_paths;
	std::string m_key;                                // worker thread only, after the constructor
	std::map<std::string, Installed> m_record;        // worker thread only: folder in lower case -> what was installed

	mutable std::mutex m_mutex;                       // m_entries, m_progress, m_name, m_code
	std::vector<ScriptEntry> m_entries;
	Progress m_progress;
	std::string m_name;
	std::string m_code;

	std::thread m_thread;
	std::atomic<bool> m_busy{ false };
	std::atomic<bool> m_cancel{ false };
	std::atomic<bool> m_connected{ false };
};
