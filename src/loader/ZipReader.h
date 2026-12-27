/*
 * Scriptgate MQ: reading of downloaded ZIP files for the launcher.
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

#include <cstdint>
#include <string>
#include <vector>

struct ZipFile
{
	std::string name;     // path inside the ZIP, with forward slashes
	std::string data;
};

// Unpack a ZIP in memory. Folders are left out. Every file's checksum is checked. Returns an error, or empty.
// Names are returned as they are in the ZIP: check them before using them as paths.
std::string ReadZip(const std::string& zip, uint64_t maxTotalSize, std::vector<ZipFile>& files);
