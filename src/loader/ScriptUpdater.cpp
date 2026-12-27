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

// The site's API is in the site plugin (launcher.php). Everything it sends is treated as untrusted: folder and file
// names are checked before use, and nothing outside the script's own folder is written.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>

#include "ScriptUpdater.h"
#include "ZipReader.h"

#include <cpr/cpr.h>
#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <regex>
#include <set>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr uint64_t MaxListSize = 4ull * 1024 * 1024;
constexpr uint64_t MaxZipSize = 110ull * 1024 * 1024;
constexpr uint64_t MaxScriptSize = 200ull * 1024 * 1024;
constexpr const char* TempExtension = ".sgmqtmp";

std::string ToHex(const unsigned char* bytes, size_t count)
{
	std::string hex;
	for (size_t i = 0; i < count; ++i)
		hex += fmt::format("{:02x}", bytes[i]);
	return hex;
}

std::string Sha256(const std::string& data)
{
	UCHAR digest[32]{};
	BCRYPT_ALG_HANDLE algorithm = nullptr;
	BCRYPT_HASH_HANDLE hash = nullptr;
	const bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0
		&& BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0
		&& BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()), 0) == 0
		&& BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
	if (hash)
		BCryptDestroyHash(hash);
	if (algorithm)
		BCryptCloseAlgorithmProvider(algorithm, 0);
	if (!ok)
		throw std::runtime_error("Windows could not make a checksum");
	return ToHex(digest, sizeof(digest));
}

bool ReadFile(const fs::path& path, std::string& data)
{
	std::ifstream file(path, std::ios::binary);
	if (!file)
		return false;
	data.assign(std::istreambuf_iterator<char>(file), {});
	return !file.bad();
}

bool WriteFile(const fs::path& path, const std::string& data)
{
	std::ofstream file(path, std::ios::binary | std::ios::trunc);
	file.write(data.data(), static_cast<std::streamsize>(data.size()));
	file.close();
	return !file.fail();
}

bool Replace(const fs::path& from, const fs::path& to)
{
	return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

fs::path FromUtf8(const std::string& s)
{
	return fs::path(std::u8string(s.begin(), s.end()));
}

std::string Lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

bool IsHex(const std::string& s, size_t length)
{
	return s.size() == length && std::all_of(s.begin(), s.end(),
		[](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

// Names Windows treats as devices, with or without an extension.
bool IsDeviceName(const std::string& part)
{
	static const std::set<std::string> names = { "con", "prn", "aux", "nul", "conin$", "conout$" };
	std::string stem = Lower(part.substr(0, part.find('.')));
	while (!stem.empty() && stem.back() == ' ')
		stem.pop_back();
	if (names.count(stem))
		return true;
	return stem.size() == 4 && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) && std::isdigit(static_cast<unsigned char>(stem[3]));
}

bool IsSafeFolder(const std::string& name)
{
	return !name.empty() && name.size() <= 64 && !IsDeviceName(name) && Lower(name) != "mq"
		&& std::all_of(name.begin(), name.end(), [](unsigned char c) { return c < 128 && (std::isalnum(c) || c == '_' || c == '-'); });
}

// A relative path that stays inside the folder it is added to.
bool IsSafePath(const std::string& path)
{
	if (path.empty() || path.size() > 200)
		return false;
	size_t start = 0;
	while (start <= path.size())
	{
		const size_t slash = std::min(path.find('/', start), path.size());
		const std::string part = path.substr(start, slash - start);
		if (part.empty() || part.back() == '.' || part.back() == ' ' || IsDeviceName(part) || Lower(part) == ".git")
			return false;
		for (const unsigned char c : part)
			if (c < 32 || std::string_view("\\:*?\"<>|").find(static_cast<char>(c)) != std::string_view::npos)
				return false;
		start = slash + 1;
	}
	return true;
}

bool IsLink(const fs::path& path)
{
	const DWORD attributes = GetFileAttributesW(path.c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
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

std::string GetText(const json& object, const char* name, size_t maxLength = 300)
{
	const auto it = object.find(name);
	if (it == object.end() || !it->is_string())
		return {};
	std::string text = it->get<std::string>();
	return text.size() > maxLength ? std::string() : text;
}

// Encrypt or decrypt for the current Windows user.
bool Protect(const std::string& in, std::string& out, bool encrypt)
{
	DATA_BLOB source{ static_cast<DWORD>(in.size()), reinterpret_cast<BYTE*>(const_cast<char*>(in.data())) };
	DATA_BLOB result{};
	const BOOL ok = encrypt
		? CryptProtectData(&source, L"Scriptgate MQ", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &result)
		: CryptUnprotectData(&source, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &result);
	if (!ok)
		return false;
	out.assign(reinterpret_cast<char*>(result.pbData), result.cbData);
	SecureZeroMemory(result.pbData, result.cbData);
	LocalFree(result.pbData);
	return true;
}

} // namespace

std::string FindLuaDir(const std::string& yaml)
{
	// MQ2Lua saves its settings one per line, or all together as {luaDir: lua, turboNum: 500}
	const size_t begin = yaml.find_first_not_of(" \t\r\n");
	const bool together = begin != std::string::npos && yaml[begin] == '{';
	static const std::regex key(R"re((?:^|[\n{,])[ \t\r\n]*["']?luaDir["']?[ \t]*:[ \t]*)re");
	std::string dir;
	std::smatch match;
	if (std::regex_search(yaml, match, key))
	{
		std::string rest = match.suffix();
		if (!rest.empty() && rest[0] == '"')
		{
			for (size_t i = 1; i < rest.size() && rest[i] != '"'; ++i)
			{
				if (rest[i] == '\\' && i + 1 < rest.size())
					++i;
				dir += rest[i];
			}
		}
		else if (!rest.empty() && rest[0] == '\'')
			dir = rest.substr(1, rest.find('\'', 1) - 1);
		else
		{
			dir = rest.substr(0, rest.find_first_of(together ? ",}\r\n" : "\r\n"));
			dir = dir.substr(0, dir.find(" #"));
			dir.erase(dir.find_last_not_of(" \t") + 1);
		}
	}
	return dir.empty() || dir == "~" || dir == "null" ? "lua" : dir;
}

ScriptUpdater::ScriptUpdater(ScriptPaths paths)
	: m_paths(std::move(paths))
{
	LoadKey();
}

ScriptUpdater::~ScriptUpdater()
{
	m_cancel = true;
	if (m_thread.joinable())
		m_thread.join();
}

ScriptUpdater::Progress ScriptUpdater::GetProgress() const
{
	std::scoped_lock lock(m_mutex);
	return m_progress;
}

std::string ScriptUpdater::GetName() const
{
	std::scoped_lock lock(m_mutex);
	return m_name;
}

std::string ScriptUpdater::GetCode() const
{
	std::scoped_lock lock(m_mutex);
	return m_code;
}

void ScriptUpdater::SetProgress(Phase phase, std::string message, bool success)
{
	std::scoped_lock lock(m_mutex);
	m_progress.phase = phase;
	m_progress.message = std::move(message);
	m_progress.success = success;
}

template <typename Fn>
void ScriptUpdater::Run(Phase phase, Fn&& fn)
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

void ScriptUpdater::Connect() { Run(Phase::Connecting, [this] { DoConnect(); }); }
void ScriptUpdater::Disconnect() { Run(Phase::Loading, [this] { DoDisconnect(); }); }
void ScriptUpdater::Refresh() { Run(Phase::Loading, [this] { DoRefresh(); }); }
void ScriptUpdater::InstallSelected() { Run(Phase::Installing, [this] { DoInstall(); }); }

ScriptUpdater::Reply ScriptUpdater::Post(const std::string& action,
	const std::vector<std::pair<std::string, std::string>>& fields, uint64_t maxSize)
{
	// https only; plain http is allowed just for a local test server
	const auto startsWith = [this](std::string_view s) { return m_paths.siteUrl.compare(0, s.size(), s) == 0; };
	if (m_paths.siteUrl.empty() || m_paths.siteUrl.back() != '/' || !(startsWith("https://") || startsWith("http://127.0.0.1:")))
		return { 0, {}, {}, "the site address can't be used" };

	cpr::Header header{ { "User-Agent", "ScriptgateMQ-Launcher" } };
	if (!m_key.empty())
		header["X-Scriptgate-Key"] = m_key;
	std::vector<cpr::Pair> pairs;
	for (const auto& [name, value] : fields)
		pairs.emplace_back(name, value);

	bool tooBig = false;
	// redirects are not followed, so the key can't be passed on to another site
	const cpr::Response r = cpr::Post(cpr::Url{ m_paths.siteUrl + "wp-json/pos-scripts/v1/" + action }, header,
		cpr::Payload(pairs.begin(), pairs.end()), cpr::Redirect{ false }, cpr::ConnectTimeout{ std::chrono::seconds(15) },
		cpr::LowSpeed{ 1, std::chrono::seconds(90) },
		cpr::ProgressCallback([&](auto, auto now, auto, auto, intptr_t)
		{
			tooBig = static_cast<uint64_t>(now) > maxSize;
			return !m_cancel && !tooBig;
		}));

	Reply reply;
	reply.status = r.status_code;
	reply.body = r.text;
	if (const auto it = r.header.find("X-Script-Commit"); it != r.header.end())
		reply.commit = it->second;
	if (m_cancel)
		reply.error = "cancelled";
	else if (tooBig)
		reply.error = "the download is too big";
	else if (r.error)
		reply.error = r.error.message.empty() ? "the connection failed" : r.error.message;
	else if (r.status_code != 200)
	{
		const auto doc = json::parse(r.text, nullptr, false);
		reply.error = doc.is_object() ? GetText(doc, "message") : std::string();
		if (reply.error.empty())
			reply.error = fmt::format("the site answered {}", r.status_code);
	}
	if (reply.status == 401 && !m_key.empty())
		ForgetKey();
	return reply;
}

void ScriptUpdater::DoConnect()
{
	UCHAR random[32]{};
	if (BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
		throw std::runtime_error("Windows could not make a random number");
	const std::string secret = ToHex(random, sizeof(random));
	const std::string challenge = Sha256(secret);
	std::string code = challenge.substr(0, 4) + "-" + challenge.substr(4, 4);
	std::transform(code.begin(), code.end(), code.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
	{
		std::scoped_lock lock(m_mutex);
		m_code = code;
	}

	m_key.clear();
	SetProgress(Phase::Connecting, "Waiting for you to click Connect in the browser...");
	m_paths.openUrl(m_paths.siteUrl + "?pos_link=" + challenge);

	std::string lastError;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(10);
	while (std::chrono::steady_clock::now() < deadline)
	{
		for (int i = 0; i < 30 && !m_cancel; ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		if (m_cancel)
		{
			SetProgress(Phase::Idle, "");
			return;
		}

		const Reply r = Post("link", { { "secret", secret } }, MaxListSize);
		lastError = r.error;
		if (r.status == 403 || r.status == 404)
		{
			SetProgress(Phase::Failed, r.status == 404 ? "The site doesn't offer script downloads to the launcher yet."
				: "The site did not accept this account.", false);
			return;
		}
		if (!r.error.empty())
			continue;     // the connection may come back
		const auto doc = json::parse(r.body, nullptr, false);
		if (!doc.is_object() || GetText(doc, "status") != "linked")
			continue;

		m_key = GetText(doc, "key");
		if (m_key.empty())
			break;
		m_connected = true;
		const bool saved = SaveKey();
		DoRefresh();
		if (!saved)
			SetProgress(Phase::Failed, "Connected, but this could not be saved. You will need to connect again next time.", false);
		return;
	}
	SetProgress(Phase::Failed, lastError.empty() ? "Nothing was approved in the browser. Click Connect to try again."
		: fmt::format("Could not connect: {}.", lastError), false);
}

void ScriptUpdater::DoDisconnect()
{
	const Reply r = Post("unlink", {}, MaxListSize);
	const bool gone = r.error.empty() || r.status == 401;
	ForgetKey();
	SetProgress(gone ? Phase::Idle : Phase::Failed, gone ? "Disconnected. Your installed scripts stay as they are."
		: "Disconnected on this PC, but the site could not be reached. You can remove this launcher on the site too.", gone);
}

ScriptStatus ScriptUpdater::GetStatus(const ScriptEntry& entry) const
{
	const fs::path folder = m_paths.lua / entry.folder;
	std::error_code ec;
	if (!fs::exists(fs::symlink_status(folder, ec)))
		return ScriptStatus::Missing;
	if (IsLink(folder) || fs::exists(folder / ".git", ec) || !fs::is_directory(folder, ec))
		return ScriptStatus::Protected;
	const auto it = m_record.find(Lower(entry.folder));
	if (it == m_record.end())
		return ScriptStatus::Different;
	if (it->second.commit != entry.commit)
		return ScriptStatus::Update;
	for (const auto& [file, sha] : it->second.files)
		if (!fs::exists(folder / FromUtf8(file), ec))
			return ScriptStatus::Update;     // something is missing: offer to put it back
	return ScriptStatus::Current;
}

void ScriptUpdater::DoRefresh()
{
	if (m_key.empty())
	{
		SetProgress(Phase::Idle, "");
		return;
	}
	SetProgress(Phase::Loading, "Reading the script list...");
	const Reply r = Post("scripts", {}, MaxListSize);
	if (!r.error.empty())
	{
		SetProgress(Phase::Failed, r.status == 401 ? "This PC is no longer connected to your account. Click Connect to link it again."
			: m_cancel ? "Cancelled." : fmt::format("Could not read the script list: {}.", r.error), false);
		return;
	}
	const auto doc = json::parse(r.body, nullptr, false);
	if (!doc.is_object() || !doc.contains("scripts") || !doc["scripts"].is_array())
	{
		SetProgress(Phase::Failed, "The script list could not be read.", false);
		return;
	}
	if (!doc.contains("format") || doc["format"] != 1)
	{
		SetProgress(Phase::Failed, "The script list needs a newer Scriptgate MQ. Download the latest release.", false);
		return;
	}

	LoadRecord();
	std::vector<ScriptEntry> entries;
	std::set<std::string> seen;
	for (const auto& s : doc["scripts"])
	{
		if (!s.is_object() || !s.contains("id") || !s["id"].is_number_integer())
			continue;
		ScriptEntry e;
		e.id = s["id"].get<int>();
		e.title = GetText(s, "title");
		e.folder = GetText(s, "folder");
		e.version = GetText(s, "version");
		e.commit = GetText(s, "commit");
		e.command = GetText(s, "command");
		e.plugins = GetText(s, "plugins");
		if (e.id <= 0 || !IsSafeFolder(e.folder) || !IsHex(e.commit, 40) || !seen.insert(Lower(e.folder)).second)
			continue;
		if (e.title.empty())
			e.title = e.folder;
		e.status = GetStatus(e);
		entries.push_back(std::move(e));
	}
	std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return Lower(a.title) < Lower(b.title); });

	std::scoped_lock lock(m_mutex);
	m_name = GetText(doc, "name");
	m_entries = std::move(entries);
	m_progress = {};
}

void ScriptUpdater::DoInstall()
{
	std::vector<ScriptEntry> todo;
	WithEntries([&](auto& entries)
	{
		for (auto& e : entries)
		{
			e.error.clear();
			if (e.selected && e.status != ScriptStatus::Current && e.status != ScriptStatus::Protected)
				todo.push_back(e);
		}
		m_progress.total = static_cast<int>(todo.size());
	});
	if (todo.empty())
	{
		SetProgress(Phase::Idle, "");
		return;
	}

	LoadRecord();
	const fs::path backupDir = m_paths.backups / ("scripts-" + TimeStamp());
	int installed = 0, failed = 0, kept = 0;
	for (const auto& e : todo)
	{
		if (m_cancel)
			break;
		SetProgress(Phase::Installing, fmt::format("{} ({} of {})", e.folder, installed + failed + 1, todo.size()));
		const std::string error = InstallOne(e, backupDir / e.folder, kept);
		if (m_cancel && !error.empty())
			break;
		error.empty() ? ++installed : ++failed;
		WithEntries([&](auto& entries)
		{
			m_progress.done = installed + failed;
			for (auto& entry : entries)
			{
				if (entry.id != e.id)
					continue;
				entry.error = error;
				if (error.empty())
				{
					entry.status = GetStatus(entry);
					entry.selected = false;
				}
			}
		});
		if (!m_connected)
			break;
	}

	std::string result = fmt::format("{} script{} installed", installed, installed == 1 ? "" : "s");
	if (failed) result += fmt::format(", {} failed", failed);
	if (m_cancel) result += ", then cancelled";
	result += ".";
	if (!m_connected)
		result += " This PC is no longer connected to your account. Click Connect to link it again.";
	if (installed)
		result += " Restart any of them that are running.";
	if (kept)
		result += fmt::format(" {} file{} you changed {} kept; the new version is in the backup folder with .new added.",
			kept, kept == 1 ? "" : "s", kept == 1 ? "was" : "were");
	std::error_code ec;
	if (fs::exists(backupDir, ec))
		result += fmt::format(" Backup folder: {}", backupDir.string());
	SetProgress(failed || m_cancel || !m_connected ? Phase::Failed : Phase::Idle, result, !failed && !m_cancel && m_connected);
}

std::string ScriptUpdater::InstallOne(const ScriptEntry& entry, const fs::path& backupDir, int& keptTotal)
{
	const Reply r = Post("zip", { { "id", std::to_string(entry.id) } }, MaxZipSize);
	if (!r.error.empty())
		return r.error;
	if (!IsHex(r.commit, 40))
		return "the site's answer could not be read";

	std::vector<ZipFile> files;
	if (std::string error = ReadZip(r.body, MaxScriptSize, files); !error.empty())
		return error;
	const std::string prefix = Lower(entry.folder) + "/";
	std::set<std::string> seen;
	for (auto& f : files)
	{
		if (Lower(f.name.substr(0, prefix.size())) != prefix)
			return "the script has files outside its own folder";
		f.name.erase(0, prefix.size());
		if (!IsSafePath(f.name) || !seen.insert(Lower(f.name)).second)
			return fmt::format("the script has a file name that can't be used: {}", f.name);
	}

	const ScriptStatus status = GetStatus(entry);     // look again: it may have changed since the list was read
	if (status == ScriptStatus::Protected)
		return "the folder is a git folder or a link, so it was not touched";

	const fs::path folder = m_paths.lua / entry.folder;
	const auto recorded = status == ScriptStatus::Missing ? m_record.end() : m_record.find(Lower(entry.folder));
	const bool ours = recorded != m_record.end();

	struct Step
	{
		fs::path target, temp, backup;
		bool existed = false;
	};
	std::vector<Step> steps;
	Installed now;
	now.commit = r.commit;
	int kept = 0;
	std::error_code ec;

	const auto cleanUp = [&]
	{
		for (const auto& s : steps)
			fs::remove(s.temp, ec);
	};

	for (const auto& f : files)
	{
		const std::string sha = Sha256(f.data);
		now.files[f.name] = sha;

		// a link inside the folder could lead anywhere
		const fs::path relative = FromUtf8(f.name).make_preferred();
		fs::path walk = folder;
		for (const auto& part : relative)
		{
			walk /= part;
			if (IsLink(walk))
			{
				cleanUp();
				return fmt::format("{} is a link, so nothing was changed", f.name);
			}
		}

		Step step;
		step.target = folder / relative;
		step.existed = fs::exists(step.target, ec);
		if (step.existed)
		{
			std::string old;
			if (!fs::is_regular_file(step.target, ec) || !ReadFile(step.target, old))
			{
				cleanUp();
				return fmt::format("{} could not be read, so nothing was changed", f.name);
			}
			const std::string oldSha = Sha256(old);
			if (oldSha == sha)
				continue;
			if (ours)
			{
				const auto known = recorded->second.files.find(f.name);
				const std::string published = known == recorded->second.files.end() ? std::string() : known->second;
				if (oldSha != published)
				{
					// The player changed it: keep theirs. If the script changed it too, save the new one beside the backups.
					if (sha != published)
					{
						fs::path copy = backupDir / relative;
						copy += ".new";
						fs::create_directories(copy.parent_path(), ec);
						WriteFile(copy, f.data);
						++kept;
					}
					continue;
				}
			}
		}

		step.temp = step.target;
		step.temp += TempExtension;
		step.backup = backupDir / relative;
		fs::create_directories(step.target.parent_path(), ec);
		steps.push_back(step);
		if (!WriteFile(step.temp, f.data))
		{
			cleanUp();
			return "could not write to the lua folder";
		}
	}
	if (m_cancel)
	{
		cleanUp();
		return "cancelled";
	}

	// back everything up before anything is replaced
	for (const auto& s : steps)
	{
		if (!s.existed)
			continue;
		fs::create_directories(s.backup.parent_path(), ec);
		if (!fs::copy_file(s.target, s.backup, fs::copy_options::overwrite_existing, ec))
		{
			cleanUp();
			return "could not back up the old files, so nothing was changed";
		}
	}
	for (size_t i = 0; i < steps.size(); ++i)
	{
		if (Replace(steps[i].temp, steps[i].target))
			continue;
		bool restored = true;
		for (size_t j = 0; j < i; ++j)
		{
			if (steps[j].existed)
				restored &= fs::copy_file(steps[j].backup, steps[j].target, fs::copy_options::overwrite_existing, ec);
			else
				restored &= fs::remove(steps[j].target, ec);
		}
		const std::string name = steps[i].target.filename().string();
		cleanUp();
		return restored ? fmt::format("{} could not be replaced; it may be in use. The old version was put back", name)
			: fmt::format("{} could not be replaced; it may be in use. The old files are in {}", name, backupDir.string());
	}

	keptTotal += kept;
	m_record[Lower(entry.folder)] = std::move(now);
	if (!SaveRecord())
		return "the script was installed, but the list of installed scripts could not be saved";
	if (r.commit != entry.commit)
		WithEntries([&](auto& entries)     // a newer version was approved after the list was read
		{
			for (auto& e : entries)
				if (e.id == entry.id)
					e.commit = r.commit;
		});
	return {};
}

void ScriptUpdater::LoadKey()
{
	std::string sealed, text;
	if (!ReadFile(m_paths.account, sealed) || !Protect(sealed, text, false))
		return;
	const auto doc = json::parse(text, nullptr, false);
	if (!doc.is_object() || GetText(doc, "site") != m_paths.siteUrl)     // never send the key to another site
		return;
	m_key = GetText(doc, "key");
	m_connected = !m_key.empty();
}

bool ScriptUpdater::SaveKey()
{
	std::string sealed;
	return Protect(json{ { "site", m_paths.siteUrl }, { "key", m_key } }.dump(), sealed, true) && WriteFile(m_paths.account, sealed);
}

void ScriptUpdater::ForgetKey()
{
	m_key.clear();
	m_connected = false;
	std::error_code ec;
	fs::remove(m_paths.account, ec);
	std::scoped_lock lock(m_mutex);
	m_name.clear();
	m_entries.clear();
}

void ScriptUpdater::LoadRecord()
{
	m_record.clear();
	std::ifstream file(m_paths.record);
	if (!file)
		return;
	const auto doc = json::parse(file, nullptr, false);
	if (!doc.is_object())
		return;
	for (const auto& [folder, value] : doc.items())
	{
		if (!value.is_object() || !value.contains("files") || !value["files"].is_object())
			continue;
		Installed installed;
		installed.commit = GetText(value, "commit");
		for (const auto& [name, sha] : value["files"].items())
			if (sha.is_string() && IsSafePath(name))
				installed.files[name] = sha.get<std::string>();
		m_record[folder] = std::move(installed);
	}
}

bool ScriptUpdater::SaveRecord()
{
	json doc = json::object();
	for (const auto& [folder, installed] : m_record)
		doc[folder] = { { "commit", installed.commit }, { "files", installed.files } };
	fs::path temp = m_paths.record;
	temp += ".tmp";
	return WriteFile(temp, doc.dump(1)) && Replace(temp, m_paths.record);
}
