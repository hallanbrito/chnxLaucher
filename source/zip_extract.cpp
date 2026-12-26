#include "zip_extract.hpp"
#include "fsutil.hpp"

#include <cstdio>
#include <cstring>
#include <vector>
#include <zlib.h>

namespace bedrock {
namespace {

constexpr uint64_t kMaxTotalUncompressed = 512ull * 1024 * 1024;
constexpr uint64_t kMaxSingleFile = 256ull * 1024 * 1024;
constexpr size_t kMaxEntries = 20000;

uint16_t u16(const unsigned char* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t u32(const unsigned char* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool readAt(FILE* f, uint64_t offset, void* buf, size_t len) {
    if (std::fseek(f, static_cast<long>(offset), SEEK_SET) != 0) return false;
    return len == 0 || std::fread(buf, 1, len, f) == len;
}

// Returns a safe relative path or "" if the entry must be rejected/skipped.
std::string safeRelativePath(std::string name) {
    for (char& c : name) if (c == '\\') c = '/';
    if (name.empty()) return "";
    if (name[0] == '/') return "";
    if (name.size() >= 2 && name[1] == ':') return ""; // drive letter
    std::string out;
    size_t i = 0;
    while (i <= name.size()) {
        size_t slash = name.find('/', i);
        std::string part = name.substr(i, slash == std::string::npos ? std::string::npos : slash - i);
        if (part == "..") return "";
        if (!part.empty() && part != ".") {
            if (part == "__MACOSX") return ""; // macOS junk
            if (!out.empty()) out += '/';
            out += part;
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return out;
}

bool writeInflated(FILE* in, uint64_t dataOffset, uint32_t compressedSize,
                   uint32_t expectedSize, uint32_t expectedCrc,
                   const std::string& outPath, std::string& error) {
    size_t slash = outPath.find_last_of('/');
    if (slash != std::string::npos && !makeDirs(outPath.substr(0, slash))) {
        error = "nao foi possivel criar pasta para " + outPath;
        return false;
    }
    FILE* out = std::fopen(outPath.c_str(), "wb");
    if (!out) { error = "nao foi possivel criar " + outPath; return false; }

    if (std::fseek(in, static_cast<long>(dataOffset), SEEK_SET) != 0) {
        std::fclose(out);
        error = "arquivo ZIP truncado";
        return false;
    }

    z_stream zs;
    std::memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        std::fclose(out);
        error = "falha ao iniciar descompressao";
        return false;
    }

    std::vector<unsigned char> inBuf(65536), outBuf(65536);
    uint32_t remaining = compressedSize;
    uint64_t produced = 0;
    uLong crc = crc32(0L, Z_NULL, 0);
    bool ok = true;
    int zret = Z_OK;
    while (zret != Z_STREAM_END) {
        if (zs.avail_in == 0 && remaining > 0) {
            size_t want = remaining < inBuf.size() ? remaining : inBuf.size();
            size_t got = std::fread(inBuf.data(), 1, want, in);
            if (got == 0) { ok = false; error = "arquivo ZIP truncado"; break; }
            remaining -= static_cast<uint32_t>(got);
            zs.next_in = inBuf.data();
            zs.avail_in = static_cast<uInt>(got);
        }
        zs.next_out = outBuf.data();
        zs.avail_out = static_cast<uInt>(outBuf.size());
        zret = inflate(&zs, Z_NO_FLUSH);
        size_t have = outBuf.size() - zs.avail_out;
        if (have > 0) {
            crc = crc32(crc, outBuf.data(), static_cast<uInt>(have));
            produced += have;
            if (produced > kMaxSingleFile) { ok = false; error = "arquivo grande demais dentro do pacote"; break; }
            if (std::fwrite(outBuf.data(), 1, have, out) != have) {
                ok = false; error = "falha ao gravar " + outPath + " (espaco cheio?)"; break;
            }
        }
        if (zret != Z_OK && zret != Z_STREAM_END && zret != Z_BUF_ERROR) {
            ok = false; error = "dados deflate corrompidos no pacote"; break;
        }
        if (zret == Z_BUF_ERROR && remaining == 0 && zs.avail_in == 0) {
            ok = false; error = "arquivo ZIP truncado"; break;
        }
    }
    inflateEnd(&zs);
    if (std::fflush(out) != 0) ok = false;
    std::fclose(out);
    if (ok && produced != expectedSize) { ok = false; error = "tamanho inesperado ao extrair " + outPath; }
    if (ok && static_cast<uint32_t>(crc) != expectedCrc) { ok = false; error = "CRC nao confere em " + baseName(outPath) + " (download corrompido)"; }
    return ok;
}

bool writeStored(FILE* in, uint64_t dataOffset, uint32_t size, uint32_t expectedCrc,
                 const std::string& outPath, std::string& error) {
    size_t slash = outPath.find_last_of('/');
    if (slash != std::string::npos && !makeDirs(outPath.substr(0, slash))) {
        error = "nao foi possivel criar pasta para " + outPath;
        return false;
    }
    FILE* out = std::fopen(outPath.c_str(), "wb");
    if (!out) { error = "nao foi possivel criar " + outPath; return false; }
    if (std::fseek(in, static_cast<long>(dataOffset), SEEK_SET) != 0) {
        std::fclose(out); error = "arquivo ZIP truncado"; return false;
    }
    std::vector<unsigned char> buf(65536);
    uint32_t remaining = size;
    uLong crc = crc32(0L, Z_NULL, 0);
    bool ok = true;
    while (remaining > 0) {
        size_t want = remaining < buf.size() ? remaining : buf.size();
        size_t got = std::fread(buf.data(), 1, want, in);
        if (got == 0) { ok = false; error = "arquivo ZIP truncado"; break; }
        crc = crc32(crc, buf.data(), static_cast<uInt>(got));
        if (std::fwrite(buf.data(), 1, got, out) != got) {
            ok = false; error = "falha ao gravar " + outPath + " (espaco cheio?)"; break;
        }
        remaining -= static_cast<uint32_t>(got);
    }
    if (std::fflush(out) != 0) ok = false;
    std::fclose(out);
    if (ok && static_cast<uint32_t>(crc) != expectedCrc) {
        ok = false; error = "CRC nao confere em " + baseName(outPath) + " (download corrompido)";
    }
    return ok;
}

} // namespace

bool extractZip(const std::string& zipPath, const std::string& destDir, std::string& error) {
    FILE* f = std::fopen(zipPath.c_str(), "rb");
    if (!f) { error = "nao foi possivel abrir " + zipPath; return false; }

    std::fseek(f, 0, SEEK_END);
    long fileSizeL = std::ftell(f);
    if (fileSizeL < 22) { std::fclose(f); error = "arquivo nao e um ZIP valido (muito pequeno)"; return false; }
    uint64_t fileSize = static_cast<uint64_t>(fileSizeL);

    // Find End Of Central Directory.
    uint64_t tailSize = fileSize < 65557 ? fileSize : 65557;
    std::vector<unsigned char> tail(static_cast<size_t>(tailSize));
    if (!readAt(f, fileSize - tailSize, tail.data(), tail.size())) {
        std::fclose(f); error = "falha ao ler o pacote"; return false;
    }
    int64_t eocd = -1;
    for (int64_t i = static_cast<int64_t>(tailSize) - 22; i >= 0; i--) {
        if (u32(&tail[static_cast<size_t>(i)]) == 0x06054b50) { eocd = i; break; }
    }
    if (eocd < 0) { std::fclose(f); error = "arquivo nao e um ZIP/.mcpack/.mcaddon valido"; return false; }
    const unsigned char* e = &tail[static_cast<size_t>(eocd)];
    uint32_t totalEntries = u16(e + 10);
    uint32_t cdSize = u32(e + 12);
    uint32_t cdOffset = u32(e + 16);
    if (totalEntries == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu) {
        std::fclose(f); error = "ZIP64 nao suportado neste MVP"; return false;
    }
    if (totalEntries > kMaxEntries) { std::fclose(f); error = "pacote com arquivos demais"; return false; }
    if (static_cast<uint64_t>(cdOffset) + cdSize > fileSize) {
        std::fclose(f); error = "diretorio do ZIP corrompido"; return false;
    }
    if (!makeDirs(destDir)) { std::fclose(f); error = "nao foi possivel criar " + destDir; return false; }

    uint64_t pos = cdOffset;
    uint64_t totalUncompressed = 0;
    for (uint32_t idx = 0; idx < totalEntries; idx++) {
        unsigned char hdr[46];
        if (!readAt(f, pos, hdr, sizeof(hdr)) || u32(hdr) != 0x02014b50) {
            std::fclose(f); error = "diretorio do ZIP corrompido"; return false;
        }
        uint16_t flags = u16(hdr + 8);
        uint16_t method = u16(hdr + 10);
        uint32_t crc = u32(hdr + 16);
        uint32_t compSize = u32(hdr + 20);
        uint32_t uncompSize = u32(hdr + 24);
        uint16_t nameLen = u16(hdr + 28);
        uint16_t extraLen = u16(hdr + 30);
        uint16_t commentLen = u16(hdr + 32);
        uint32_t localOffset = u32(hdr + 42);
        std::string name(nameLen, '\0');
        if (nameLen > 0 && !readAt(f, pos + 46, &name[0], nameLen)) {
            std::fclose(f); error = "diretorio do ZIP corrompido"; return false;
        }
        pos += 46ull + nameLen + extraLen + commentLen;

        bool isDirEntry = !name.empty() && (name.back() == '/' || name.back() == '\\');
        std::string rel = safeRelativePath(name);
        if (rel.empty()) {
            if (isDirEntry) continue;
            std::fclose(f);
            error = "entrada insegura no pacote: " + name;
            return false;
        }
        if (isDirEntry) { makeDirs(joinPath(destDir, rel)); continue; }
        if (flags & 0x1) { std::fclose(f); error = "pacote criptografado nao suportado"; return false; }
        if (compSize == 0xFFFFFFFFu || uncompSize == 0xFFFFFFFFu || localOffset == 0xFFFFFFFFu) {
            std::fclose(f); error = "ZIP64 nao suportado neste MVP"; return false;
        }
        totalUncompressed += uncompSize;
        if (uncompSize > kMaxSingleFile || totalUncompressed > kMaxTotalUncompressed) {
            std::fclose(f); error = "pacote grande demais para o MVP"; return false;
        }
        // Local header: data starts after its own name/extra fields.
        unsigned char lh[30];
        if (!readAt(f, localOffset, lh, sizeof(lh)) || u32(lh) != 0x04034b50) {
            std::fclose(f); error = "cabecalho local do ZIP corrompido"; return false;
        }
        uint64_t dataOffset = static_cast<uint64_t>(localOffset) + 30 + u16(lh + 26) + u16(lh + 28);
        std::string outPath = joinPath(destDir, rel);
        bool ok = false;
        if (method == 0) ok = writeStored(f, dataOffset, uncompSize, crc, outPath, error);
        else if (method == 8) ok = writeInflated(f, dataOffset, compSize, uncompSize, crc, outPath, error);
        else error = "metodo de compressao ZIP nao suportado: " + std::to_string(method);
        if (!ok) { std::fclose(f); return false; }
    }
    std::fclose(f);
    return true;
}

} // namespace bedrock
