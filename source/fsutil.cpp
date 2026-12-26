#include "fsutil.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

namespace bedrock {

bool pathExists(const std::string& path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
}
bool isDirectory(const std::string& path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool makeDirs(const std::string& path) {
    if (path.empty()) return false;
    if (isDirectory(path)) return true;
    std::string cur;
    size_t i = 0;
    // Preserve leading slash (host paths) and device prefixes (sdmc:/, save:/).
    if (!path.empty() && path[0] == '/') { cur = "/"; i = 1; }
    while (i <= path.size()) {
        size_t slash = path.find('/', i);
        std::string part = path.substr(i, slash == std::string::npos ? std::string::npos : slash - i);
        if (!part.empty() && part != ".") {
            if (!cur.empty() && cur.back() != '/') cur += '/';
            cur += part;
            // "sdmc:" / "save:" are mount points, never create them.
            bool isDevice = part.size() > 1 && part.back() == ':';
            if (!isDevice && !isDirectory(cur)) {
                if (::mkdir(cur.c_str(), 0777) != 0 && !isDirectory(cur)) return false;
            }
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return isDirectory(path);
}

bool readFile(const std::string& path, std::string& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    char buf[16384];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok;
}

bool writeFile(const std::string& path, const std::string& data) {
    size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) makeDirs(path.substr(0, slash));
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    size_t written = data.empty() ? 0 : std::fwrite(data.data(), 1, data.size(), f);
    bool ok = written == data.size() && std::fflush(f) == 0;
    std::fclose(f);
    return ok;
}

bool copyFile(const std::string& src, const std::string& dst, std::string& error) {
    size_t slash = dst.find_last_of('/');
    if (slash != std::string::npos && !makeDirs(dst.substr(0, slash))) {
        error = "nao foi possivel criar pasta para " + dst;
        return false;
    }
    FILE* in = std::fopen(src.c_str(), "rb");
    if (!in) { error = "nao foi possivel abrir " + src; return false; }
    FILE* out = std::fopen(dst.c_str(), "wb");
    if (!out) { std::fclose(in); error = "nao foi possivel criar " + dst; return false; }
    char buf[65536];
    size_t n;
    bool ok = true;
    while ((n = std::fread(buf, 1, sizeof(buf), in)) > 0) {
        if (std::fwrite(buf, 1, n, out) != n) { ok = false; break; }
    }
    if (std::ferror(in)) ok = false;
    if (std::fflush(out) != 0) ok = false;
    std::fclose(in);
    std::fclose(out);
    if (!ok) error = "falha ao copiar " + src + " -> " + dst + " (save cheio?)";
    return ok;
}

std::vector<std::string> listDir(const std::string& path) {
    std::vector<std::string> names;
    DIR* d = ::opendir(path.c_str());
    if (!d) return names;
    while (auto* e = ::readdir(d)) {
        std::string name = e->d_name;
        if (name == "." || name == "..") continue;
        names.push_back(name);
    }
    ::closedir(d);
    std::sort(names.begin(), names.end());
    return names;
}

bool copyTree(const std::string& src, const std::string& dst, std::string& error) {
    if (!isDirectory(src)) { error = "pasta de origem nao encontrada: " + src; return false; }
    if (!makeDirs(dst)) { error = "nao foi possivel criar " + dst; return false; }
    for (const auto& name : listDir(src)) {
        std::string s = joinPath(src, name);
        std::string t = joinPath(dst, name);
        if (isDirectory(s)) {
            if (!copyTree(s, t, error)) return false;
        } else {
            if (!copyFile(s, t, error)) return false;
        }
    }
    return true;
}

bool removeTree(const std::string& path) {
    if (!pathExists(path)) return true;
    if (!isDirectory(path)) return ::unlink(path.c_str()) == 0;
    bool ok = true;
    for (const auto& name : listDir(path)) {
        if (!removeTree(joinPath(path, name))) ok = false;
    }
    if (::rmdir(path.c_str()) != 0) ok = false;
    return ok;
}

uint64_t treeSize(const std::string& path) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) return static_cast<uint64_t>(st.st_size);
    uint64_t total = 0;
    for (const auto& name : listDir(path)) total += treeSize(joinPath(path, name));
    return total;
}

std::string joinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

std::string baseName(const std::string& path) {
    std::string p = path;
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    size_t slash = p.find_last_of('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

std::string toLower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

std::string extensionLower(const std::string& path) {
    std::string name = baseName(path);
    size_t dot = name.find_last_of('.');
    if (dot == std::string::npos || dot == 0) return "";
    return toLower(name.substr(dot));
}

std::string stemName(const std::string& path) {
    std::string name = baseName(path);
    size_t dot = name.find_last_of('.');
    return dot == std::string::npos ? name : name.substr(0, dot);
}

bool endsWithLower(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    return toLower(s.substr(s.size() - suffix.size())) == toLower(suffix);
}

std::string sanitizeName(const std::string& name, const std::string& fallback) {
    std::string out;
    for (unsigned char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == ' ' || c == '.' || c >= 0x80) {
            out += static_cast<char>(c);
        } else if (c == '[' || c == ']' || c == '(' || c == ')') {
            out += static_cast<char>(c);
        } else {
            out += '_';
        }
    }
    // Trim leading/trailing spaces and dots (FAT/exFAT and save FS safety).
    while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.empty() || out == "." || out == "..") return fallback;
    if (out.size() > 80) out.resize(80);
    return out;
}

} // namespace bedrock
