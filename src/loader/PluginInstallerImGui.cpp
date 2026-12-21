/*
 * Scriptgate MQ: plugin installer window for the launcher.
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

// The window lets the player pick the extra plugins and builds them on this PC. The work itself is done by
// tools\Install-Plugins.ps1 (shipped in the release), run hidden; this window reads its output.
//
// Script contract:
//   -ListJson                  prints {"version", "saved", "plugins":[{name, description, recommended,
//                              installed, selected}]} and exits 0
//   -Only a,b -SaveChoice      builds those plugins and saves the choice
//   -Yes                       allowed to install Git and the Build Tools
//   exit 0 ok, 3 some plugins failed, 4 tools missing ("MISSING-TOOLS: Git,BuildTools; winget=yes"),
//   5 plugins loaded in game ("LOCKED-PLUGINS: a,b"), anything else: stopped ("STOPPED: reason")

#include "MacroQuest.h"
#include "loader/ImGui.h"

#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <shellapi.h>

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr const char* WindowTitle = "Scriptgate MQ Plugins";
constexpr const char* SourceFolder = "C:\\ScriptgateMQ-Source";

// Runs PowerShell hidden, collects its output lines on a reader thread. Everything it starts (git, msbuild,
// compilers) is in a job, so Cancel or closing the launcher stops all of it.
class ScriptRunner
{
public:
	~ScriptRunner()
	{
		Cancel();
		if (m_thread.joinable())
			m_thread.join();
		if (m_job) CloseHandle(m_job);
	}

	bool Start(const std::wstring& commandLine, const std::wstring& workingDir)
	{
		if (m_running)
			return false;
		if (m_thread.joinable())
			m_thread.join();
		if (m_job) { CloseHandle(m_job); m_job = nullptr; }

		SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
		HANDLE readPipe = nullptr, writePipe = nullptr;
		if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
			return false;
		SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

		// No input: the script then reports instead of asking.
		HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

		STARTUPINFOW si{ sizeof(si) };
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdInput = nul;
		si.hStdOutput = writePipe;
		si.hStdError = writePipe;

		PROCESS_INFORMATION pi{};
		std::wstring cmd = commandLine;   // CreateProcessW may modify the buffer
		const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
			CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, workingDir.c_str(), &si, &pi);

		CloseHandle(writePipe);
		if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
		if (!ok)
		{
			CloseHandle(readPipe);
			return false;
		}

		m_job = CreateJobObjectW(nullptr, nullptr);
		if (m_job)
		{
			JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
			limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
			SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
			AssignProcessToJobObject(m_job, pi.hProcess);
		}
		ResumeThread(pi.hThread);
		CloseHandle(pi.hThread);

		{
			std::scoped_lock lock(m_mutex);
			m_pending.clear();
		}
		m_exitCode = -1;
		m_running = true;
		m_thread = std::thread([this, readPipe, process = pi.hProcess] { ReadLoop(readPipe, process); });
		return true;
	}

	void Cancel()
	{
		if (m_running && m_job)
			TerminateJobObject(m_job, 1);
	}

	bool Running() const { return m_running; }
	int ExitCode() const { return m_exitCode; }

	std::vector<std::string> TakeLines()
	{
		std::scoped_lock lock(m_mutex);
		std::vector<std::string> lines;
		lines.swap(m_pending);
		return lines;
	}

private:
	void ReadLoop(HANDLE readPipe, HANDLE process)
	{
		std::string partial;
		char buffer[4096];
		DWORD read = 0;
		while (ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) && read > 0)
		{
			partial.append(buffer, read);
			size_t pos;
			while ((pos = partial.find('\n')) != std::string::npos)
			{
				std::string line = partial.substr(0, pos);
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				partial.erase(0, pos + 1);
				std::scoped_lock lock(m_mutex);
				m_pending.push_back(std::move(line));
			}
		}
		if (!partial.empty())
		{
			std::scoped_lock lock(m_mutex);
			m_pending.push_back(partial);
		}
		CloseHandle(readPipe);

		WaitForSingleObject(process, INFINITE);
		DWORD code = 1;
		GetExitCodeProcess(process, &code);
		CloseHandle(process);
		m_exitCode = static_cast<int>(code);
		m_running = false;
	}

	HANDLE m_job = nullptr;
	std::thread m_thread;
	std::mutex m_mutex;
	std::vector<std::string> m_pending;
	std::atomic<bool> m_running{ false };
	std::atomic<int> m_exitCode{ -1 };
};

struct PluginEntry
{
	std::string name;
	std::string description;
	bool recommended = false;
	bool installed = false;
	bool selected = false;
};

enum class Phase { Loading, Ready, Building, NeedTools, Locked, Done, Failed };
enum class Job { None, List, Build };

struct InstallerState
{
	ScriptRunner runner;
	Job job = Job::None;
	Phase phase = Phase::Loading;

	std::string version;
	std::vector<PluginEntry> plugins;

	std::vector<std::string> log;
	bool scrollLog = false;
	std::string status;
	std::string summary;        // last result line, shown above the list
	int stepsDone = 0;
	int stepsTotal = 0;

	std::string missingTools;   // "Git,BuildTools"
	bool haveWinget = true;
	std::string lockedPlugins;
	std::vector<std::string> building;   // the plugins of the current build
	bool cancelled = false;
};

InstallerState& State()
{
	static InstallerState s_state;
	return s_state;
}

fs::path ScriptPath()
{
	return fs::path(internal_paths::MQRoot) / "tools" / "Install-Plugins.ps1";
}

bool RunScript(Job job, const std::wstring& args)
{
	auto& st = State();
	const std::wstring cmd = L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \""
		+ ScriptPath().wstring() + L"\" " + args;
	if (!st.runner.Start(cmd, fs::path(internal_paths::MQRoot).wstring()))
	{
		st.summary = "Could not start PowerShell.";
		st.phase = Phase::Failed;
		return false;
	}
	st.job = job;
	return true;
}

void LoadList()
{
	auto& st = State();
	st.phase = Phase::Loading;
	st.log.clear();
	RunScript(Job::List, L"-ListJson");
}

void StartBuild(bool allowToolInstall)
{
	auto& st = State();
	st.building.clear();
	for (const auto& p : st.plugins)
		if (p.selected) st.building.push_back(p.name);
	if (st.building.empty())
		return;

	std::wstring names;
	for (const auto& n : st.building)
	{
		if (!names.empty()) names += L",";
		names += std::wstring(n.begin(), n.end());
	}

	st.log.clear();
	st.summary.clear();
	st.missingTools.clear();
	st.lockedPlugins.clear();
	st.stepsDone = 0;
	st.stepsTotal = static_cast<int>(st.building.size()) + 1;   // + MQ2Main
	st.status = "Starting...";
	st.cancelled = false;
	st.phase = Phase::Building;
	RunScript(Job::Build, L"-Only " + names + L" -SaveChoice" + (allowToolInstall ? L" -Yes" : L""));
}

void ParseList()
{
	auto& st = State();
	for (const auto& line : st.log)
	{
		if (line.empty() || line[0] != '{')
			continue;
		try
		{
			const auto doc = nlohmann::json::parse(line);
			st.version = doc.value("version", "");
			st.plugins.clear();
			for (const auto& p : doc.at("plugins"))
			{
				PluginEntry e;
				e.name = p.value("name", "");
				e.description = p.value("description", "");
				e.recommended = p.value("recommended", false);
				e.installed = p.value("installed", false);
				e.selected = p.value("selected", false);
				st.plugins.push_back(std::move(e));
			}
			st.phase = Phase::Ready;
			return;
		}
		catch (const std::exception&)
		{
		}
	}
	st.summary = "Could not read the plugin list. Details are below.";
	st.phase = Phase::Failed;
}

// Read new output: progress, markers and the result line.
void Pump()
{
	auto& st = State();
	for (auto& line : st.runner.TakeLines())
	{
		if (st.job == Job::Build)
		{
			if (line.rfind("Building ", 0) == 0)
			{
				++st.stepsDone;
				st.status = line;
			}
			else if (line.rfind("Downloading", 0) == 0 || line.rfind("Checking tools", 0) == 0 || line.rfind("Installing into", 0) == 0)
				st.status = line;
			else if (line.rfind("MISSING-TOOLS: ", 0) == 0)
			{
				const std::string rest = line.substr(15);
				st.missingTools = rest.substr(0, rest.find(';'));
				st.haveWinget = rest.find("winget=no") == std::string::npos;
			}
			else if (line.rfind("LOCKED-PLUGINS: ", 0) == 0)
				st.lockedPlugins = line.substr(16);
			else if (line.rfind("Installed ", 0) == 0 || line.rfind("STOPPED: ", 0) == 0 || line.rfind("Not installed: ", 0) == 0)
				st.summary = line;
		}

		if (st.log.size() > 20000)
			st.log.erase(st.log.begin(), st.log.begin() + 5000);
		st.log.push_back(std::move(line));
		st.scrollLog = true;
	}

	if (st.job == Job::None || st.runner.Running())
		return;

	const Job finished = st.job;
	st.job = Job::None;
	const int code = st.runner.ExitCode();

	if (finished == Job::List)
	{
		ParseList();
		return;
	}

	switch (code)
	{
	case 0:
	case 3:
		for (auto& p : st.plugins)
			if (std::find(st.building.begin(), st.building.end(), p.name) != st.building.end()
				&& fs::exists(fs::path(internal_paths::MQRoot) / "plugins" / (p.name + ".dll")))
				p.installed = true;
		st.phase = code == 0 ? Phase::Done : Phase::Failed;
		if (st.summary.empty())
			st.summary = code == 0 ? "Done." : "Some plugins were not installed. Details are below.";
		break;
	case 4: st.phase = Phase::NeedTools; break;
	case 5: st.phase = Phase::Locked; break;
	default:
		st.phase = Phase::Failed;
		if (st.cancelled)
			st.summary = "Cancelled. The build was stopped.";
		else if (st.summary.empty())
			st.summary = "Stopped. Details are below.";
		break;
	}
}

void OpenFolder(const std::string& path)
{
	ShellExecuteA(nullptr, "explore", path.c_str(), nullptr, nullptr, SW_SHOW);
}

void DrawToolsPrompt()
{
	auto& st = State();
	const bool needGit = st.missingTools.find("Git") != std::string::npos;
	const bool needBuild = st.missingTools.find("BuildTools") != std::string::npos;

	ImGui::TextWrapped("Building plugins needs free tools that are not on this PC yet:");
	if (needGit) ImGui::BulletText("Git, to download the source code");
	if (needBuild) ImGui::BulletText("Microsoft C++ Build Tools for Visual Studio 2022, to compile (about 6 GB)");
	ImGui::Spacing();

	if (st.haveWinget)
	{
		ImGui::TextWrapped("Install them now? This accepts their licenses. The Build Tools installer shows its own "
			"window and can take 20 minutes or more; Windows may ask for permission.");
		if (ImGui::Button("Install and Build"))
			StartBuild(true);
		ImGui::SameLine();
		if (ImGui::Button("Not Now"))
			st.phase = Phase::Ready;
	}
	else
	{
		ImGui::TextWrapped("Install them, then click Build again:");
		if (needGit && ImGui::Button("Get Git"))
			ShellExecuteA(nullptr, "open", "https://git-scm.com/download/win", nullptr, nullptr, SW_SHOW);
		if (needGit && needBuild) ImGui::SameLine();
		if (needBuild && ImGui::Button("Get the Build Tools"))
			ShellExecuteA(nullptr, "open", "https://visualstudio.microsoft.com/downloads/", nullptr, nullptr, SW_SHOW);
		if (ImGui::Button("Back"))
			st.phase = Phase::Ready;
	}
}

bool DrawWindow()
{
	auto& st = State();
	Pump();

	bool open = true;
	ImGui::SetNextWindowSize(ImVec2(720.f, 620.f), ImGuiCond_FirstUseEver);
	const auto monitor = ImGui::GetViewportPlatformMonitor(ImGui::GetMainViewport());
	ImGui::SetNextWindowPos(monitor->WorkPos + monitor->WorkSize * 0.5f, ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));

	if (ImGui::Begin(WindowTitle, &open, ImGuiWindowFlags_NoCollapse))
	{
		const ImVec4 gold(0.69f, 0.55f, 0.26f, 1.f);
		const ImVec4 green(0.40f, 0.80f, 0.40f, 1.f);
		const ImVec4 red(0.90f, 0.40f, 0.40f, 1.f);

		ImGui::TextColored(gold, "Extra plugins for Scriptgate MQ %s", st.version.c_str());
		ImGui::TextWrapped("These plugins are downloaded from their authors' public repositories and built on this PC, "
			"matched to your Scriptgate MQ version. The first build takes 30-60 minutes; later ones are much faster. "
			"Run it again after each new Scriptgate MQ release.");
		ImGui::Separator();

		const bool busy = st.phase == Phase::Loading || st.phase == Phase::Building;

		if (st.phase == Phase::Loading)
		{
			ImGui::TextUnformatted("Reading the plugin list...");
		}
		else if (st.phase == Phase::NeedTools)
		{
			DrawToolsPrompt();
		}
		else if (st.phase == Phase::Locked)
		{
			ImGui::TextColored(red, "These plugins are loaded in EverQuest: %s", st.lockedPlugins.c_str());
			ImGui::TextWrapped("Windows can't replace a plugin while it is loaded. Close EverQuest, or unload them in game "
				"with /plugin <name> unload, then try again.");
			if (ImGui::Button("Try Again"))
				StartBuild(false);
			ImGui::SameLine();
			if (ImGui::Button("Back"))
				st.phase = Phase::Ready;
		}
		else if (!st.summary.empty() && (st.phase == Phase::Done || st.phase == Phase::Failed))
		{
			ImGui::TextColored(st.phase == Phase::Done ? green : red, "%s", st.summary.c_str());
			if (st.phase == Phase::Done)
				ImGui::TextWrapped("Plugins in the default list load on their own. Load any other one in game with /plugin <name>.");
		}

		if (st.phase == Phase::Building)
		{
			const float fraction = st.stepsTotal > 0 ? static_cast<float>(st.stepsDone) / static_cast<float>(st.stepsTotal + 1) : 0.f;
			ImGui::ProgressBar(fraction, ImVec2(-1.f, 0.f), st.status.c_str());
			if (ImGui::Button("Cancel"))
			{
				st.cancelled = true;
				st.runner.Cancel();
			}
			ImGui::SameLine();
			ImGui::TextDisabled("You can close this window; the build keeps going.");
		}

		// plugin list
		if (!st.plugins.empty() && st.phase != Phase::NeedTools)
		{
			ImGui::Spacing();
			ImGui::BeginDisabled(busy);

			if (ImGui::Button("Recommended"))
				for (auto& p : st.plugins) p.selected = p.recommended;
			ImGui::SameLine();
			if (ImGui::Button("All"))
				for (auto& p : st.plugins) p.selected = true;
			ImGui::SameLine();
			if (ImGui::Button("None"))
				for (auto& p : st.plugins) p.selected = false;

			int count = 0;
			for (const auto& p : st.plugins) count += p.selected ? 1 : 0;
			ImGui::SameLine();
			ImGui::BeginDisabled(count == 0);
			const std::string label = fmt::format("Build and Install ({})", count);
			if (ImGui::Button(label.c_str()))
				StartBuild(false);
			ImGui::EndDisabled();

			const float logHeight = ImGui::GetTextLineHeightWithSpacing() * 8.f;
			const ImVec2 tableSize(0.f, std::max(120.f, ImGui::GetContentRegionAvail().y - logHeight - ImGui::GetFrameHeightWithSpacing() * 2.f));
			if (ImGui::BeginTable("##plugins", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter, tableSize))
			{
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableSetupColumn("Plugin", ImGuiTableColumnFlags_WidthFixed, 170.f);
				ImGui::TableSetupColumn("What it does", ImGuiTableColumnFlags_WidthStretch);
				ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 150.f);
				ImGui::TableHeadersRow();

				for (auto& p : st.plugins)
				{
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::Checkbox(p.name.c_str(), &p.selected);
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(p.description.c_str());
					ImGui::TableNextColumn();
					if (p.installed)
						ImGui::TextColored(green, "installed");
					if (p.recommended)
					{
						if (p.installed) ImGui::SameLine();
						ImGui::TextDisabled("recommended");
					}
				}
				ImGui::EndTable();
			}
			ImGui::EndDisabled();
		}

		// details
		if (!st.log.empty())
		{
			if (ImGui::CollapsingHeader("Details", st.phase == Phase::Failed ? ImGuiTreeNodeFlags_DefaultOpen : 0))
			{
				if (ImGui::BeginChild("##log", ImVec2(0.f, std::max(100.f, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing())), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar))
				{
					for (const auto& line : st.log)
						ImGui::TextUnformatted(line.c_str());
					if (st.scrollLog)
					{
						ImGui::SetScrollHereY(1.f);
						st.scrollLog = false;
					}
				}
				ImGui::EndChild();
				if (ImGui::SmallButton("Open source and log folder"))
					OpenFolder(SourceFolder);
			}
		}
	}
	ImGui::End();

	// Closing the window does not stop a build; reopening it shows the progress.
	return open;
}

} // namespace

void OpenPluginInstaller()
{
	if (!fs::exists(ScriptPath()))
	{
		LauncherImGui::OpenMessageBox(nullptr,
			"The plugin installer (tools\\Install-Plugins.ps1) was not found in your Scriptgate MQ folder. "
			"Download the latest Scriptgate MQ release; the installer comes with it.",
			WindowTitle, ImVec2(420.f, 200.f));
		return;
	}

	auto& st = State();
	if (st.job == Job::None && st.phase != Phase::Building)
		LoadList();

	LauncherImGui::OpenWindow(DrawWindow, WindowTitle);
}
