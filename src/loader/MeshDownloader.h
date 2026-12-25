/*
 * Scriptgate MQ: navigation mesh downloads for the launcher.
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
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

enum class MeshStatus
{
	Missing,       // not on this PC
	Current,       // same as the published one
	Update,        // downloaded by this launcher and not changed since; a newer one is published
	Different,     // differs, and did not come from this launcher: may be the player's own work
};

struct MeshEntry
{
	std::string zone;          // short name
	std::string name;          // long name
	std::string file;
	std::string sha256;
	std::string updated;
	uint64_t size = 0;
	MeshStatus status = MeshStatus::Missing;
	bool selected = false;
	std::string error;         // why the last download failed
};

struct MeshPaths
{
	std::string listUrl;                // meshes.json, written by the publish script
	std::filesystem::path meshes;       // resources\MQ2Nav
	std::filesystem::path backups;      // replaced files are saved in a dated folder in here
	std::filesystem::path record;       // checksums of the files this launcher downloaded
};

// Compares the published meshes with the ones on this PC and downloads the selected ones. No UI code in here.
// All work is done on one worker thread. A file is checked against the published checksum before it replaces
// anything, and a replaced file is always backed up first.
class MeshDownloader
{
public:
	enum class Phase { Idle, Loading, Downloading, Failed };

	struct Progress
	{
		Phase phase = Phase::Idle;
		std::string message;      // what it is doing, or the result
		bool success = true;      // whether message is good news
		uint64_t bytesDone = 0;
		uint64_t bytesTotal = 0;
	};

	explicit MeshDownloader(MeshPaths paths);
	~MeshDownloader();

	MeshDownloader(const MeshDownloader&) = delete;
	MeshDownloader& operator=(const MeshDownloader&) = delete;

	void Refresh();             // read the list and compare; ignored while busy
	void DownloadSelected();    // ignored while busy
	void Cancel() { m_cancel = true; }

	bool Busy() const { return m_busy; }
	Progress GetProgress() const;

	// Call fn(std::vector<MeshEntry>&) with the entries locked. Keep it short.
	template <typename Fn>
	void WithEntries(Fn&& fn)
	{
		std::scoped_lock lock(m_mutex);
		fn(m_entries);
	}

private:
	template <typename Fn> void Run(Phase phase, Fn&& fn);
	void DoRefresh();
	void DoDownload();
	std::string DownloadOne(const MeshEntry& entry, const std::filesystem::path& backupDir);   // returns an error, or empty
	void SetProgress(Phase phase, std::string message, bool success = true);
	void LoadRecord();
	void SaveRecord();

	const MeshPaths m_paths;
	std::string m_baseUrl;                          // worker thread only
	std::map<std::string, std::string> m_record;    // worker thread only: file -> sha256

	mutable std::mutex m_mutex;                     // m_entries, m_progress
	std::vector<MeshEntry> m_entries;
	Progress m_progress;

	std::thread m_thread;
	std::atomic<bool> m_busy{ false };
	std::atomic<bool> m_cancel{ false };
};
