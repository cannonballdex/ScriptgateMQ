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

// The list (meshes.json) is written by the publish script:
//   {"format":1, "updated":"2026-12-23", "baseUrl":"https://.../", "meshes":[{"zone", "name", "file", "size",
//    "sha256", "updated"}]}
// Everything in it is treated as untrusted: file names can't contain a path, and only https is followed.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include "MeshDownloader.h"

#include <cpr/cpr.h>
#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <set>

#pragma comment(lib, "bcrypt.lib")

namespace fs = std::filesystem;

namespace {

constexpr uint64_t MaxMeshSize = 2ull * 1024 * 1024 * 1024;
constexpr uint64_t SpareDiskSpace = 200ull * 1024 * 1024;

// SHA-256 of a file in lower case hex; empty if it can't be read or cancel is set.
std::string HashFile(const fs::path& path, const std::atomic<bool>& cancel)
{
	std::ifstream file(path, std::ios::binary);
	if (!file)
		return {};

	BCRYPT_ALG_HANDLE algorithm = nullptr;
	BCRYPT_HASH_HANDLE hash = nullptr;
	if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
		return {};
	if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) != 0)
	{
		BCryptCloseAlgorithmProvider(algorithm, 0);
		return {};
	}

	std::vector<char> buffer(1 << 20);
	bool ok = true;
	while (ok && file)
	{
		file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
		const auto count = file.gcount();
		if (count > 0)
			ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()), static_cast<ULONG>(count), 0) == 0;
		if (cancel)
			ok = false;
	}
	ok = ok && file.eof();

	UCHAR digest[32]{};
	ok = ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
	BCryptDestroyHash(hash);
	BCryptCloseAlgorithmProvider(algorithm, 0);
	if (!ok)
		return {};

	std::string hex;
	for (const UCHAR b : digest)
		hex += fmt::format("{:02x}", b);
	return hex;
}

bool IsSafeFileName(const std::string& name)
{
	constexpr std::string_view ext = ".navmesh";
	if (name.size() <= ext.size() || name.size() > 100 || name.compare(name.size() - ext.size(), ext.size(), ext) != 0)
		return false;
	return std::all_of(name.begin(), name.end() - ext.size(),
		[](unsigned char c) { return c < 128 && (std::isalnum(c) || c == '_' || c == '-'); });
}

bool IsSha256(const std::string& s)
{
	return s.size() == 64 && std::all_of(s.begin(), s.end(),
		[](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool StartsWith(const std::string& s, std::string_view prefix)
{
	return s.compare(0, prefix.size(), prefix) == 0;
}

std::string DescribeFailure(const cpr::Response& r)
{
	if (r.error)
		return r.error.message.empty() ? "the connection failed" : r.error.message;
	return fmt::format("the server answered {}", r.status_code);
}

std::string TimeStamp()
{
	const std::time_t now = std::time(nullptr);
	std::tm local{};
	localtime_s(&local, &now);
	char text[32]{};
	std::strftime(text, sizeof(text), "%Y%m%d-%H%M%S", &local);
	return text;
}

} // namespace

MeshDownloader::MeshDownloader(MeshPaths paths)
	: m_paths(std::move(paths))
{
}

MeshDownloader::~MeshDownloader()
{
	m_cancel = true;
	if (m_thread.joinable())
		m_thread.join();
}

MeshDownloader::Progress MeshDownloader::GetProgress() const
{
	std::scoped_lock lock(m_mutex);
	return m_progress;
}

void MeshDownloader::SetProgress(Phase phase, std::string message, bool success)
{
	std::scoped_lock lock(m_mutex);
	m_progress.phase = phase;
	m_progress.message = std::move(message);
	m_progress.success = success;
}

template <typename Fn>
void MeshDownloader::Run(Phase phase, Fn&& fn)
{
	if (m_busy)
		return;
	if (m_thread.joinable())
		m_thread.join();

	m_cancel = false;
	m_busy = true;
	{
		std::scoped_lock lock(m_mutex);
		m_progress = {};
		m_progress.phase = phase;
	}
	m_thread = std::thread([this, fn = std::forward<Fn>(fn)]
	{
		try
		{
			fn();
		}
		catch (const std::exception& e)
		{
			SetProgress(Phase::Failed, fmt::format("Stopped: {}", e.what()), false);
		}
		m_busy = false;
	});
}

void MeshDownloader::Refresh()
{
	Run(Phase::Loading, [this] { DoRefresh(); });
}

void MeshDownloader::DownloadSelected()
{
	Run(Phase::Downloading, [this] { DoDownload(); });
}

void MeshDownloader::DoRefresh()
{
	SetProgress(Phase::Loading, "Reading the mesh list...");

	const cpr::Response r = cpr::Get(cpr::Url{ m_paths.listUrl }, cpr::ConnectTimeout{ std::chrono::seconds(15) },
		cpr::Timeout{ std::chrono::seconds(60) },
		cpr::ProgressCallback([this](auto, auto, auto, auto, intptr_t) { return !m_cancel; }));
	if (r.status_code == 404)
	{
		SetProgress(Phase::Failed, "No navigation meshes have been published yet.", false);
		return;
	}
	if (r.error || r.status_code != 200)
	{
		SetProgress(Phase::Failed, m_cancel ? "Cancelled." : fmt::format("Could not read the mesh list: {}.", DescribeFailure(r)), false);
		return;
	}

	const auto doc = nlohmann::json::parse(r.text, nullptr, false);
	if (doc.is_discarded() || !doc.is_object() || !doc.contains("meshes") || !doc["meshes"].is_array())
	{
		SetProgress(Phase::Failed, "The mesh list could not be read.", false);
		return;
	}
	if (doc.value("format", 0) != 1)
	{
		SetProgress(Phase::Failed, "The mesh list needs a newer Scriptgate MQ. Download the latest release.", false);
		return;
	}

	// https only; plain http is allowed just for a local test server that also served the list
	const std::string baseUrl = doc.value("baseUrl", "");
	constexpr std::string_view local = "http://127.0.0.1:";
	if (baseUrl.empty() || baseUrl.back() != '/'
		|| !(StartsWith(baseUrl, "https://") || (StartsWith(baseUrl, local) && StartsWith(m_paths.listUrl, local))))
	{
		SetProgress(Phase::Failed, "The mesh list has an address that can't be used.", false);
		return;
	}

	std::vector<MeshEntry> entries;
	std::set<std::string> seen;
	for (const auto& m : doc["meshes"])
	{
		if (!m.is_object())
			continue;
		MeshEntry e;
		e.zone = m.value("zone", "");
		e.name = m.value("name", "");
		e.file = m.value("file", "");
		e.sha256 = m.value("sha256", "");
		e.updated = m.value("updated", "");
		e.size = m.value("size", uint64_t{ 0 });
		if (e.zone.empty() || !IsSafeFileName(e.file) || !IsSha256(e.sha256) || e.size == 0 || e.size > MaxMeshSize
			|| !seen.insert(e.file).second)
			continue;
		entries.push_back(std::move(e));
	}

	LoadRecord();
	int count = 0;
	for (auto& e : entries)
	{
		if (m_cancel)
		{
			SetProgress(Phase::Failed, "Cancelled.", false);
			return;
		}
		if (++count % 10 == 1)
			SetProgress(Phase::Loading, fmt::format("Checking your meshes... {} of {}", count, entries.size()));

		const fs::path path = m_paths.meshes / e.file;
		std::error_code ec;
		if (!fs::exists(path, ec))
		{
			e.status = MeshStatus::Missing;
			continue;
		}

		const auto recorded = m_record.find(e.file);
		const bool sameSize = fs::file_size(path, ec) == e.size;
		// the checksum is only needed when the size matches, or to see whether a file we downloaded was edited
		const std::string sha = sameSize || recorded != m_record.end() ? HashFile(path, m_cancel) : std::string();
		if (sha == e.sha256)
			e.status = MeshStatus::Current;
		else if (!sha.empty() && recorded != m_record.end() && recorded->second == sha)
			e.status = MeshStatus::Update;
		else
			e.status = MeshStatus::Different;
	}
	std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.name < b.name; });

	std::scoped_lock lock(m_mutex);
	m_baseUrl = baseUrl;
	m_entries = std::move(entries);
	m_progress = {};
}

void MeshDownloader::DoDownload()
{
	std::vector<MeshEntry> todo;
	uint64_t total = 0;
	WithEntries([&](auto& entries)
	{
		for (auto& e : entries)
		{
			e.error.clear();
			if (e.selected && e.status != MeshStatus::Current)
			{
				todo.push_back(e);
				total += e.size;
			}
		}
		m_progress.bytesTotal = total;
	});
	if (todo.empty())
	{
		SetProgress(Phase::Idle, "");
		return;
	}

	fs::create_directories(m_paths.meshes);
	const auto space = fs::space(m_paths.meshes);
	if (space.available < total + SpareDiskSpace)
	{
		SetProgress(Phase::Failed, fmt::format("Not enough free disk space: {} MB needed.", (total + SpareDiskSpace) >> 20), false);
		return;
	}

	const fs::path backupDir = m_paths.backups / ("meshes-" + TimeStamp());
	uint64_t done = 0;
	int installed = 0, failed = 0;
	for (const auto& e : todo)
	{
		if (m_cancel)
			break;
		SetProgress(Phase::Downloading, fmt::format("{} ({} of {})", e.name, installed + failed + 1, todo.size()));
		const std::string error = DownloadOne(e, backupDir);
		if (m_cancel && !error.empty())
			break;

		done += e.size;
		error.empty() ? ++installed : ++failed;
		WithEntries([&](auto& entries)
		{
			m_progress.bytesDone = done;
			for (auto& entry : entries)
			{
				if (entry.file != e.file)
					continue;
				entry.error = error;
				if (error.empty())
				{
					entry.status = MeshStatus::Current;
					entry.selected = false;
				}
			}
		});
	}

	std::string result = fmt::format("{} mesh{} installed", installed, installed == 1 ? "" : "es");
	if (failed) result += fmt::format(", {} failed", failed);
	if (m_cancel) result += ", then cancelled";
	result += ".";
	std::error_code ec;
	if (fs::exists(backupDir, ec))
		result += fmt::format(" Replaced files were saved in {}.", backupDir.string());
	SetProgress(failed || m_cancel ? Phase::Failed : Phase::Idle, result, !failed && !m_cancel);
}

std::string MeshDownloader::DownloadOne(const MeshEntry& entry, const fs::path& backupDir)
{
	const fs::path target = m_paths.meshes / entry.file;
	fs::path part = target;
	part += ".part";     // MQ2Nav ignores this extension

	uint64_t before = 0;
	WithEntries([&](auto&) { before = m_progress.bytesDone; });

	std::error_code ec;
	cpr::Response r;
	{
		std::ofstream out(part, std::ios::binary | std::ios::trunc);
		if (!out)
			return "could not write to the mesh folder";
		r = cpr::Download(out, cpr::Url{ m_baseUrl + entry.file }, cpr::ConnectTimeout{ std::chrono::seconds(15) },
			cpr::LowSpeed{ 1000, std::chrono::seconds(30) },
			cpr::ProgressCallback([&](auto, auto now, auto, auto, intptr_t)
			{
				if (static_cast<uint64_t>(now) > entry.size)
					return false;     // bigger than the list says: stop
				std::scoped_lock lock(m_mutex);
				m_progress.bytesDone = before + static_cast<uint64_t>(now);
				return !m_cancel;
			}));
		out.close();
		if (!out && !r.error && r.status_code == 200)
		{
			fs::remove(part, ec);
			return "could not write to the mesh folder";
		}
	}
	if (r.error || r.status_code != 200)
	{
		fs::remove(part, ec);
		return DescribeFailure(r);
	}
	if (fs::file_size(part, ec) != entry.size || HashFile(part, m_cancel) != entry.sha256)
	{
		fs::remove(part, ec);
		return "the download was damaged; try again";
	}

	if (fs::exists(target, ec))
	{
		fs::create_directories(backupDir, ec);
		if (!fs::copy_file(target, backupDir / entry.file, fs::copy_options::overwrite_existing, ec))
		{
			fs::remove(part, ec);
			return "could not back up the old file, so it was kept";
		}
	}
	if (!MoveFileExW(part.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		fs::remove(part, ec);
		return "could not replace the old file; it may be in use";
	}

	m_record[entry.file] = entry.sha256;
	SaveRecord();
	return {};
}

void MeshDownloader::LoadRecord()
{
	m_record.clear();
	std::ifstream file(m_paths.record);
	if (!file)
		return;
	const auto doc = nlohmann::json::parse(file, nullptr, false);
	if (!doc.is_object())
		return;
	for (const auto& [name, sha] : doc.items())
		if (sha.is_string())
			m_record[name] = sha.get<std::string>();
}

void MeshDownloader::SaveRecord()
{
	// without the record a mesh only loses its "update" status and shows as "different", so errors are ignored
	fs::path temp = m_paths.record;
	temp += ".tmp";
	{
		std::ofstream file(temp, std::ios::trunc);
		file << nlohmann::json(m_record).dump(1);
		if (!file)
			return;
	}
	MoveFileExW(temp.c_str(), m_paths.record.c_str(), MOVEFILE_REPLACE_EXISTING);
}
