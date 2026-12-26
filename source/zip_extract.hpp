#pragma once
#include <string>

namespace bedrock {

// Extracts a ZIP archive (.mcpack/.mcaddon/.mcworld are ZIP files) into
// destDir. Rejects path traversal (zip-slip), encrypted entries and
// absurd sizes. Supports stored + deflate entries.
bool extractZip(const std::string& zipPath, const std::string& destDir, std::string& error);

} // namespace bedrock
