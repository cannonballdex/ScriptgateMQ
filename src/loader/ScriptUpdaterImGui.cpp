/*
 * Scriptgate MQ: Lua script window for the launcher.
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

// The window lets the player install and update scripts from planeofscripts.com. The work is done by ScriptUpdater.

#include "MacroQuest.h"
#include "ScriptUpdater.h"
#include "loader/ImGui.h"
#include "mq/base/Config.h"

#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#include <fmt/format.h>

#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace {

constexpr const char* WindowTitle = "Lua Scripts";
constexpr const char* DefaultSiteUrl = "https://planeofscripts.com/";

// MQ2Lua's own setting for the scripts folder, relative to the MacroQuest folder.
fs::path GetLuaFolder()
{
	std::ifstream file(fs::path(internal_paths::Config) / "MQ2Lua.yaml", std::ios::binary);
	return fs::path(internal_paths::MQRoot) / FindLuaDir(std::string(std::istreambuf_iterator<char>(file), {}));
}

ScriptUpdater& Updater()
{
	static ScriptUpdater s_updater({
		mq::GetPrivateProfileString("Lua Scripts", "SiteURL", DefaultSiteUrl, internal_paths::MQini),
		GetLuaFolder(),
		fs::path(internal_paths::MQRoot) / "backup",
		fs::path(internal_paths::Config) / "ScriptgateMQ_Scripts.json",
		fs::path(internal_paths::Config) / "ScriptgateMQ_Account.dat",
		[](const std::string& url) { ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL); } });
	return s_updater;
}

bool ContainsNoCase(const std::string& text, const std::string& lowerPart)
{
	return std::search(text.begin(), text.end(), lowerPart.begin(), lowerPart.end(),
		[](unsigned char a, unsigned char b) { return std::tolower(a) == b; }) != text.end();
}

bool DrawWindow()
{
	auto& su = Updater();
	const auto progress = su.GetProgress();
	const bool busy = su.Busy();
	const bool connected = su.Connected();

	bool open = true;
	ImGui::SetNextWindowSize(ImVec2(760.f, 620.f), ImGuiCond_FirstUseEver);
	const auto monitor = ImGui::GetViewportPlatformMonitor(ImGui::GetMainViewport());
	ImGui::SetNextWindowPos(monitor->WorkPos + monitor->WorkSize * 0.5f, ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));

	if (ImGui::Begin(WindowTitle, &open, ImGuiWindowFlags_NoCollapse))
	{
		const ImVec4 gold(0.69f, 0.55f, 0.26f, 1.f);
		const ImVec4 green(0.40f, 0.80f, 0.40f, 1.f);
		const ImVec4 red(0.90f, 0.40f, 0.40f, 1.f);

		ImGui::TextColored(gold, "Lua scripts from Plane of Scripts");
		ImGui::TextWrapped("Pick the scripts you want to install or update. Files that are replaced are backed up first, files you "
			"changed yourself are kept, and nothing is deleted.");
		ImGui::Separator();

		if (progress.phase == ScriptUpdater::Phase::Connecting)
		{
			ImGui::TextUnformatted(progress.message.c_str());
			ImGui::TextUnformatted("The page should show this code:");
			ImGui::SameLine();
			ImGui::TextColored(gold, "%s", su.GetCode().c_str());
			if (ImGui::Button("Cancel"))
				su.Cancel();
		}
		else if (progress.phase == ScriptUpdater::Phase::Installing)
		{
			const float fraction = progress.total ? static_cast<float>(progress.done) / static_cast<float>(progress.total) : 0.f;
			ImGui::ProgressBar(fraction, ImVec2(-1.f, 0.f), progress.message.c_str());
			if (ImGui::Button("Cancel"))
				su.Cancel();
			ImGui::SameLine();
			ImGui::TextDisabled("You can close this window; the scripts keep installing.");
		}
		else if (progress.phase == ScriptUpdater::Phase::Loading)
		{
			ImGui::TextUnformatted(progress.message.c_str());
		}
		else
		{
			if (!progress.message.empty())
			{
				ImGui::PushStyleColor(ImGuiCol_Text, progress.success ? green : red);
				ImGui::TextWrapped("%s", progress.message.c_str());
				ImGui::PopStyleColor();
			}
			if (!connected)
			{
				ImGui::TextWrapped("The scripts are free for members. Click Connect to log in to planeofscripts.com in your browser and "
					"link this PC. You only do this once, and the launcher never sees your password.");
				if (ImGui::Button("Connect"))
					su.Connect();
			}
			else
			{
				if (ImGui::Button("Check Again"))
					su.Refresh();
				ImGui::SameLine();
				if (ImGui::Button("Disconnect"))
					su.Disconnect();
				if (const std::string name = su.GetName(); !name.empty())
				{
					ImGui::SameLine();
					ImGui::TextDisabled("Connected as %s", name.c_str());
				}
			}
		}

		bool startInstall = false;
		su.WithEntries([&](std::vector<ScriptEntry>& entries)
		{
			if (entries.empty())
				return;

			int installed = 0, updates = 0, selected = 0;
			for (const auto& e : entries)
			{
				installed += e.status != ScriptStatus::Missing;
				updates += e.status == ScriptStatus::Update;
				selected += e.selected && e.status != ScriptStatus::Current && e.status != ScriptStatus::Protected;
			}
			ImGui::Text("%d scripts: %d on this PC, %d with an update", static_cast<int>(entries.size()), installed, updates);

			static char s_filter[64] = "";
			std::string filter = s_filter;
			std::transform(filter.begin(), filter.end(), filter.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

			ImGui::BeginDisabled(busy);
			if (ImGui::Button("Pick Updates"))
				for (auto& e : entries) e.selected = e.status == ScriptStatus::Update;
			ImGui::SameLine();
			if (ImGui::Button("None"))
				for (auto& e : entries) e.selected = false;
			ImGui::SameLine();
			ImGui::BeginDisabled(selected == 0);
			const std::string label = fmt::format("Install {}###Install", selected);
			startInstall = ImGui::Button(label.c_str());
			ImGui::EndDisabled();
			ImGui::EndDisabled();

			ImGui::SetNextItemWidth(260.f);
			ImGui::InputTextWithHint("##filter", "Find a script", s_filter, sizeof(s_filter));

			if (ImGui::BeginTable("##scripts", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter))
			{
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableSetupColumn("Script", ImGuiTableColumnFlags_WidthStretch);
				ImGui::TableSetupColumn("Version", ImGuiTableColumnFlags_WidthFixed, 90.f);
				ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 130.f);
				ImGui::TableHeadersRow();

				for (auto& e : entries)
				{
					if (!filter.empty() && !ContainsNoCase(e.title, filter) && !ContainsNoCase(e.folder, filter))
						continue;

					ImGui::PushID(e.id);
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::BeginDisabled(busy || e.status == ScriptStatus::Current || e.status == ScriptStatus::Protected);
					ImGui::Checkbox("##pick", &e.selected);
					ImGui::EndDisabled();
					ImGui::SameLine();
					ImGui::TextUnformatted(e.title.c_str());
					ImGui::SetItemTooltip("%s\nPlugins: %s", e.command.c_str(), e.plugins.empty() ? "none listed" : e.plugins.c_str());
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(e.version.c_str());
					ImGui::TableNextColumn();
					if (!e.error.empty())
					{
						ImGui::TextColored(red, "failed");
						ImGui::SetItemTooltip("%s", e.error.c_str());
					}
					else if (e.status == ScriptStatus::Current)
						ImGui::TextColored(green, "up to date");
					else if (e.status == ScriptStatus::Update)
						ImGui::TextColored(gold, "update available");
					else if (e.status == ScriptStatus::Different)
					{
						ImGui::TextUnformatted("installed by hand");
						ImGui::SetItemTooltip("This folder was not installed here, so its version is not known.\n"
							"Pick it to replace its files with the current version. This includes any settings\n"
							"files the script comes with; your old files are backed up first.");
					}
					else if (e.status == ScriptStatus::Protected)
					{
						ImGui::TextDisabled("git folder or link");
						ImGui::SetItemTooltip("This folder is a git checkout or a link to another folder. It is never changed here.");
					}
					else
						ImGui::TextDisabled("not installed");
					ImGui::PopID();
				}
				ImGui::EndTable();
			}
		});
		if (startInstall)
			su.InstallSelected();
	}
	ImGui::End();

	return open;
}

} // namespace

void OpenScriptUpdater()
{
	auto& su = Updater();
	if (!su.Busy() && su.Connected())
		su.Refresh();

	LauncherImGui::OpenWindow(DrawWindow, WindowTitle);
}
