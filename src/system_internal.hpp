#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>


namespace rack {
namespace system {


/** Reads a single regular entry from a tar(.zst) archive without extracting
the archive to disk. Path matching ignores leading "./" components.
Fails safely if the entry is missing, is not a regular file, or exceeds
`maxBytes`. Never throws; returns false and sets `error` on failure.
*/
bool extractArchiveEntry(const std::string& archivePath, const std::string& entryName,
                         std::vector<uint8_t>* out, size_t maxBytes, std::string* error = NULL);
bool extractArchiveEntry(const std::vector<uint8_t>& archiveData, const std::string& entryName,
                         std::vector<uint8_t>* out, size_t maxBytes, std::string* error = NULL);


} // namespace system
} // namespace rack
