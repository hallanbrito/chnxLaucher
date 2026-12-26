#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace bedrock {

bool pathExists(const std::string& path);
bool isDirectory(const std::string& path);
bool makeDirs(const std::string& path);
bool readFile(const std::string& path, std::string& out);
bool writeFile(const std::string& path, const std::string& data);
bool copyFile(const std::string& src, const std::string& dst, std::string& error);
bool copyTree(const std::string& src, const std::string& dst, std::string& error);
bool removeTree(const std::string& path);
std::vector<std::string> listDir(const std::string& path); // names only, sorted
uint64_t treeSize(const std::string& path);

std::string joinPath(const std::string& a, const std::string& b);
std::string baseName(const std::string& path);
std::string extensionLower(const std::string& path); // includes dot, e.g. ".mcpack"
std::string stemName(const std::string& path);
std::string sanitizeName(const std::string& name, const std::string& fallback);
std::string toLower(std::string s);
bool endsWithLower(const std::string& s, const std::string& suffix);

} // namespace bedrock
