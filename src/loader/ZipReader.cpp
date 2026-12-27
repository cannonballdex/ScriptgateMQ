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

// Supports what PHP's ZipArchive writes: stored and deflated files, no encryption, no ZIP64.

#include "ZipReader.h"

#include <zlib.h>

#include <algorithm>

namespace {

constexpr size_t MaxFiles = 20000;

uint32_t Read16(const std::string& s, size_t at)
{
	return static_cast<uint8_t>(s[at]) | static_cast<uint8_t>(s[at + 1]) << 8;
}

uint32_t Read32(const std::string& s, size_t at)
{
	return Read16(s, at) | Read16(s, at + 2) << 16;
}

bool Inflate(const char* in, uint32_t inSize, std::string& out)
{
	z_stream z{};
	if (inflateInit2(&z, -MAX_WBITS) != Z_OK)
		return false;
	Bytef none = 0;
	z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in));
	z.avail_in = inSize;
	z.next_out = out.empty() ? &none : reinterpret_cast<Bytef*>(out.data());
	z.avail_out = static_cast<uInt>(out.size());
	const int result = inflate(&z, Z_FINISH);
	const bool ok = result == Z_STREAM_END && z.total_out == out.size();
	inflateEnd(&z);
	return ok;
}

} // namespace

std::string ReadZip(const std::string& zip, uint64_t maxTotalSize, std::vector<ZipFile>& files)
{
	const std::string damaged = "the download was damaged; try again";
	files.clear();

	constexpr size_t EndSize = 22, EntrySize = 46, LocalSize = 30;
	if (zip.size() < EndSize || zip.size() > 0xFFFFFFF0u)
		return damaged;

	// the end record is last, followed only by an optional comment
	size_t end = std::string::npos;
	const size_t lowest = zip.size() - std::min<size_t>(zip.size(), EndSize + 0xFFFF);
	for (size_t at = zip.size() - EndSize; ; --at)
	{
		if (Read32(zip, at) == 0x06054b50 && at + EndSize + Read16(zip, at + 20) == zip.size())
		{
			end = at;
			break;
		}
		if (at == lowest)
			break;
	}
	if (end == std::string::npos)
		return damaged;

	const uint32_t count = Read16(zip, end + 10);
	size_t at = Read32(zip, end + 16);
	if (count > MaxFiles)
		return "the script has too many files";

	uint64_t total = 0;
	for (uint32_t i = 0; i < count; ++i)
	{
		if (at > end || end - at < EntrySize || Read32(zip, at) != 0x02014b50)
			return damaged;
		const uint32_t flags = Read16(zip, at + 8), method = Read16(zip, at + 10), crc = Read32(zip, at + 16);
		const uint32_t packed = Read32(zip, at + 20), size = Read32(zip, at + 24);
		const uint32_t nameLen = Read16(zip, at + 28), rest = Read16(zip, at + 30) + Read16(zip, at + 32);
		const size_t local = Read32(zip, at + 42);
		if (end - at - EntrySize < static_cast<size_t>(nameLen) + rest)
			return damaged;
		ZipFile file;
		file.name = zip.substr(at + EntrySize, nameLen);
		at += EntrySize + nameLen + rest;

		if (file.name.empty())
			return damaged;
		if (file.name.back() == '/')
			continue;
		if ((flags & 1) || (method != 0 && method != 8))
			return "the script uses a ZIP type that can't be read";
		total += size;
		if (total > maxTotalSize)
			return "the script is too big";

		if (local > end || end - local < LocalSize || Read32(zip, local) != 0x04034b50)
			return damaged;
		const size_t start = local + LocalSize + Read16(zip, local + 26) + Read16(zip, local + 28);
		if (start > end || end - start < packed)
			return damaged;

		if (method == 0)
		{
			if (packed != size)
				return damaged;
			file.data = zip.substr(start, size);
		}
		else
		{
			file.data.resize(size);
			if (!Inflate(zip.data() + start, packed, file.data))
				return damaged;
		}
		if (crc32(0, reinterpret_cast<const Bytef*>(file.data.data()), static_cast<uInt>(file.data.size())) != crc)
			return damaged;
		files.push_back(std::move(file));
	}
	return files.empty() ? damaged : std::string();
}
