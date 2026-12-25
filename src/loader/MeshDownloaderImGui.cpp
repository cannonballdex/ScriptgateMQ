/*
 * Scriptgate MQ: navigation mesh window for the launcher.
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

// The window lets the player download navigation meshes for MQ2Nav. The work is done by MeshDownloader.

#include "MacroQuest.h"
#include "MeshDownloader.h"
#include "loader/ImGui.h"
#include "mq/base/Config.h"

#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#include <fmt/format.h>

#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

namespace {

constexpr const char* WindowTitle = "Navigation Meshes";
constexpr const char* DefaultListUrl = "https://github.com/cannonballdex/ScriptgateMQ-Meshes/releases/download/meshes/meshes.json";

MeshDownloader& Downloader()
{
	static MeshDownloader s_downloader({
		mq::GetPrivateProfileString("Navigation Meshes", "ListURL", DefaultListUrl, internal_paths::MQini),
		fs::path(internal_paths::Resources) / "MQ2Nav",
		fs::path(internal_paths::MQRoot) / "backup",
		fs::path(internal_paths::Config) / "ScriptgateMQ_Meshes.json" });
	return s_downloader;
}

std::string SizeText(uint64_t bytes)
{
	if (bytes >= 1024ull * 1024 * 1024)
		return fmt::format("{:.2f} GB", static_cast<double>(bytes) / (1024.0 * 1024 * 1024));
	return fmt::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024));
}

bool ContainsNoCase(const std::string& text, const std::string& lowerPart)
{
	return std::search(text.begin(), text.end(), lowerPart.begin(), lowerPart.end(),
		[](unsigned char a, unsigned char b) { return std::tolower(a) == b; }) != text.end();
}

bool DrawWindow()
{
	auto& dl = Downloader();
	const auto progress = dl.GetProgress();
	const bool busy = dl.Busy();

	bool open = true;
	ImGui::SetNextWindowSize(ImVec2(720.f, 620.f), ImGuiCond_FirstUseEver);
	const auto monitor = ImGui::GetViewportPlatformMonitor(ImGui::GetMainViewport());
	ImGui::SetNextWindowPos(monitor->WorkPos + monitor->WorkSize * 0.5f, ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));

	if (ImGui::Begin(WindowTitle, &open, ImGuiWindowFlags_NoCollapse))
	{
		const ImVec4 gold(0.69f, 0.55f, 0.26f, 1.f);
		const ImVec4 green(0.40f, 0.80f, 0.40f, 1.f);
		const ImVec4 red(0.90f, 0.40f, 0.40f, 1.f);

		ImGui::TextColored(gold, "Navigation meshes for MQ2Nav");
		ImGui::TextWrapped("A mesh tells /nav where your character can walk in a zone. Pick the zones you want; files that are "
			"replaced are backed up first. Meshes marked \"different\" may be your own work, so they are never picked for you.");
		ImGui::Separator();

		if (progress.phase == MeshDownloader::Phase::Downloading)
		{
			const float fraction = progress.bytesTotal ? static_cast<float>(static_cast<double>(progress.bytesDone) / static_cast<double>(progress.bytesTotal)) : 0.f;
			ImGui::ProgressBar(fraction, ImVec2(-1.f, 0.f), progress.message.c_str());
			ImGui::Text("%s of %s", SizeText(progress.bytesDone).c_str(), SizeText(progress.bytesTotal).c_str());
			ImGui::SameLine();
			if (ImGui::Button("Cancel"))
				dl.Cancel();
			ImGui::SameLine();
			ImGui::TextDisabled("You can close this window; the download keeps going.");
		}
		else if (progress.phase == MeshDownloader::Phase::Loading)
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
			if (ImGui::Button("Check Again"))
				dl.Refresh();
		}

		bool startDownload = false;
		dl.WithEntries([&](std::vector<MeshEntry>& entries)
		{
			if (entries.empty())
				return;

			int missing = 0, updates = 0, selected = 0;
			uint64_t selectedBytes = 0;
			for (const auto& e : entries)
			{
				missing += e.status == MeshStatus::Missing;
				updates += e.status == MeshStatus::Update;
				if (e.selected && e.status != MeshStatus::Current)
				{
					++selected;
					selectedBytes += e.size;
				}
			}
			ImGui::Text("%d zones: %d missing, %d with an update", static_cast<int>(entries.size()), missing, updates);

			static char s_filter[64] = "";
			std::string filter = s_filter;
			std::transform(filter.begin(), filter.end(), filter.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

			ImGui::BeginDisabled(busy);
			if (ImGui::Button("Pick Updates"))
				for (auto& e : entries) e.selected = e.status == MeshStatus::Update;
			ImGui::SameLine();
			if (ImGui::Button("Pick Missing and Updates"))
				for (auto& e : entries) e.selected = e.status == MeshStatus::Missing || e.status == MeshStatus::Update;
			ImGui::SameLine();
			if (ImGui::Button("None"))
				for (auto& e : entries) e.selected = false;
			ImGui::SameLine();
			ImGui::BeginDisabled(selected == 0);
			const std::string label = fmt::format("Download {} ({})###Download", selected, SizeText(selectedBytes));
			startDownload = ImGui::Button(label.c_str());
			ImGui::EndDisabled();
			ImGui::EndDisabled();

			ImGui::SetNextItemWidth(260.f);
			ImGui::InputTextWithHint("##filter", "Find a zone", s_filter, sizeof(s_filter));

			if (ImGui::BeginTable("##meshes", 4, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter))
			{
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableSetupColumn("Zone", ImGuiTableColumnFlags_WidthStretch);
				ImGui::TableSetupColumn("Short name", ImGuiTableColumnFlags_WidthFixed, 140.f);
				ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 70.f);
				ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 130.f);
				ImGui::TableHeadersRow();

				for (auto& e : entries)
				{
					if (!filter.empty() && !ContainsNoCase(e.name, filter) && !ContainsNoCase(e.zone, filter))
						continue;

					ImGui::PushID(e.file.c_str());
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::BeginDisabled(busy || e.status == MeshStatus::Current);
					ImGui::Checkbox(e.name.c_str(), &e.selected);
					ImGui::EndDisabled();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(e.zone.c_str());
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(SizeText(e.size).c_str());
					ImGui::TableNextColumn();
					if (!e.error.empty())
					{
						ImGui::TextColored(red, "failed");
						ImGui::SetItemTooltip("%s", e.error.c_str());
					}
					else if (e.status == MeshStatus::Current)
						ImGui::TextColored(green, "up to date");
					else if (e.status == MeshStatus::Update)
						ImGui::TextColored(gold, "update available");
					else if (e.status == MeshStatus::Different)
					{
						ImGui::TextUnformatted("different");
						ImGui::SetItemTooltip("Your file is not the published one and was not downloaded here.\n"
							"Pick it only if you want to replace yours.");
					}
					else
						ImGui::TextDisabled("missing");
					ImGui::PopID();
				}
				ImGui::EndTable();
			}
		});
		if (startDownload)
			dl.DownloadSelected();
	}
	ImGui::End();

	return open;
}

} // namespace

void OpenMeshDownloader()
{
	auto& dl = Downloader();
	if (!dl.Busy())
		dl.Refresh();

	LauncherImGui::OpenWindow(DrawWindow, WindowTitle);
}
