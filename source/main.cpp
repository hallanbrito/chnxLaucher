// chnxLaucher - homebrew para baixar e instalar add-ons do
// Minecraft Bedrock no Nintendo Switch com Atmosphère.
//
// Fluxo: catálogo JSON (online) ou arquivos locais no SD ->
// download para sdmc:/switch/chnxLaucher/downloads/ ->
// backup dos packs atuais -> instalação dentro do save do Minecraft
// (games/com.mojang) -> commit do save. Depois é só ativar o pack
// nas configurações do mundo dentro do jogo.
//
// Interface gráfica em tela cheia (1280x720) com SDL2 + SDL2_ttf,
// usando a fonte compartilhada do sistema (serviço pl do libnx).

#include <switch.h>
#include <curl/curl.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL_image.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "fsutil.hpp"
#include "installer.hpp"
#include "json_min.hpp"
#include "selfupdate.hpp"
#include "sha256.hpp"

namespace {

constexpr u64 kMinecraftTitleId = 0x0100D71004694000ULL;
const char* kAppVersion = "0.3.3";
const char* kUpdateApiUrl =
    "https://api.github.com/repos/hallanbrito/chnxLaucher/releases/latest";
// O temporário da atualização é baixado no MESMO diretório do .nro
// atual (ver performUpdate): rename entre diretórios falhou no
// hardware na v0.3.1. O backup fica na pasta do app.
const char* kUpdateBackupPath = "sdmc:/switch/chnxLaucher/chnxLaucher.bak.nro";
const char* kUpdateLogPath = "sdmc:/switch/chnxLaucher/update.log";
const char* kDefaultSelfPath = "sdmc:/switch/chnxLaucher.nro";
const char* kAppDir = "sdmc:/switch/chnxLaucher";
const char* kDownloadsDir = "sdmc:/switch/chnxLaucher/downloads";
const char* kStagingDir = "sdmc:/switch/chnxLaucher/staging";
const char* kBackupsDir = "sdmc:/switch/chnxLaucher/backups";
const char* kCatalogCache = "sdmc:/switch/chnxLaucher/catalog.json";
const char* kCatalogUrlFile = "sdmc:/switch/chnxLaucher/catalog_url.txt";
const char* kInstalledRegistry = "sdmc:/switch/chnxLaucher/installed.txt";
const char* kImagesDir = "sdmc:/switch/chnxLaucher/images";
const char* kDefaultCatalogUrl =
    "https://raw.githubusercontent.com/hallanbrito/chnxLaucher/main/catalog.json";
const char* kComMojang = "save:/games/com.mojang";

using bedrock::CatalogEntry;
using bedrock::InstalledItem;

struct UserInfo {
    AccountUid uid{};
    std::string nickname;
    bool hasMinecraftSave = false;
};

enum class View { Catalog, Local, Installed };
enum class Pending { None, InstallCatalog, InstallLocal, RemoveInstalled, UpdateApp };

struct App {
    PadState pad{};
    std::vector<UserInfo> users;
    int userIndex = -1;
    bool saveMounted = false;
    bool backupDoneThisSession = false;
    std::string backupPath;

    View view = View::Catalog;
    std::vector<CatalogEntry> catalog;
    std::vector<std::string> localFiles;
    std::vector<InstalledItem> installed;
    std::vector<std::string> recordedInstalledIds;
    int selection = 0;

    Pending pending = Pending::None;
    std::string status = "Pronto.";

    // Progress screen state (download / install / remove).
    bool progressActive = false;
    std::string progressTitle;
    std::vector<std::string> progressLog;
    int downloadPercent = -1;      // -1: unknown total / not downloading
    uint64_t downloadNow = 0;
    uint64_t downloadTotal = 0;

    // Self-update (GitHub Releases).
    std::string selfPath = kDefaultSelfPath;
    bool updateCheckDone = false;
    bool updateAvailable = false;
    std::string updateVersion;     // e.g. "0.3.2" (no leading v)
    std::string updateUrl;         // browser_download_url of chnxLaucher.nro
    std::string updateDoneVersion; // non-empty: show "reopen the app" modal
};

App g;

void setStatus(const std::string& s) { g.status = s; }

// ------------------------------------------------------------------ graphics

constexpr int kScreenW = 1280;
constexpr int kScreenH = 720;
constexpr int kListVisible = 15;

struct Color { Uint8 r, g, b, a; };
constexpr Color kBg{16, 20, 18, 255};
constexpr Color kPanel{28, 34, 31, 255};
constexpr Color kPanelAlt{34, 42, 38, 255};
constexpr Color kBorder{52, 66, 58, 255};
constexpr Color kGreen{92, 184, 64, 255};       // Minecraft grass green
constexpr Color kGreenDark{46, 96, 34, 255};
constexpr Color kGreenSoft{140, 220, 110, 255};
constexpr Color kText{238, 242, 238, 255};
constexpr Color kMuted{160, 172, 162, 255};
constexpr Color kCyan{96, 200, 220, 255};
constexpr Color kYellow{240, 200, 80, 255};
constexpr Color kRed{240, 110, 100, 255};
constexpr Color kWhite{255, 255, 255, 255};

struct Gfx {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    // Fonts by point size, all from the shared system font.
    std::map<int, TTF_Font*> fonts;
    PlFontData fontData{};
    bool plReady = false;
    // Rendered-text cache: key = size|rgba|text
    std::map<std::string, SDL_Texture*> textCache;
    std::map<std::string, std::pair<int, int>> textSize;
    // Add-on images: texture LRU by catalog id + ids already tried this
    // session (so a failed/slow download never repeats every frame).
    std::map<std::string, SDL_Texture*> imageCache;
    std::map<std::string, std::pair<int, int>> imageSize;
    std::vector<std::string> imageLru; // oldest first
    std::map<std::string, bool> imageTried;
    bool imgReady = false;
};

Gfx gfx;

TTF_Font* fontAt(int size) {
    auto it = gfx.fonts.find(size);
    if (it != gfx.fonts.end()) return it->second;
    SDL_RWops* rw = SDL_RWFromConstMem(gfx.fontData.address,
                                       static_cast<int>(gfx.fontData.size));
    if (!rw) return nullptr;
    TTF_Font* font = TTF_OpenFontRW(rw, 1, size);
    if (font) gfx.fonts[size] = font;
    return font;
}

// Strip Minecraft color codes (section sign + code) and replace invalid
// UTF-8 bytes so SDL2_ttf never chokes on pack names/descriptions.
std::string cleanUtf8(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == 0xC2 && i + 1 < s.size() &&
            static_cast<unsigned char>(s[i + 1]) == 0xA7) {
            i += 3; // section sign + code character
            continue;
        }
        if (c < 0x80) {
            if (c >= 0x20 || c == '\n') out += static_cast<char>(c);
            i++;
            continue;
        }
        int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        bool ok = len > 0 && i + static_cast<size_t>(len) <= s.size();
        for (int j = 1; ok && j < len; j++)
            ok = (static_cast<unsigned char>(s[i + j]) & 0xC0) == 0x80;
        if (ok) { out.append(s, i, static_cast<size_t>(len)); i += static_cast<size_t>(len); }
        else { out += "?"; i++; }
    }
    return out;
}

std::pair<int, int> measureText(const std::string& text, int size) {
    TTF_Font* font = fontAt(size);
    if (!font || text.empty()) return {0, size};
    int w = 0, h = 0;
    TTF_SizeUTF8(font, text.c_str(), &w, &h);
    return {w, h};
}

// Truncate with ellipsis to fit maxWidth pixels.
std::string fitText(const std::string& text, int size, int maxWidth) {
    std::string clean = cleanUtf8(text);
    if (measureText(clean, size).first <= maxWidth) return clean;
    while (!clean.empty()) {
        // Drop one UTF-8 codepoint.
        size_t cut = clean.size() - 1;
        while (cut > 0 && (static_cast<unsigned char>(clean[cut]) & 0xC0) == 0x80) cut--;
        clean.erase(cut);
        if (measureText(clean + "...", size).first <= maxWidth) return clean + "...";
    }
    return "...";
}

// Word-wrap to maxWidth pixels, at most maxLines lines.
std::vector<std::string> wrapTextPx(const std::string& text, int size, int maxWidth,
                                    size_t maxLines) {
    std::vector<std::string> lines;
    std::string clean = cleanUtf8(text);
    std::string line;
    size_t pos = 0;
    auto flush = [&]() {
        if (!line.empty()) { lines.push_back(line); line.clear(); }
    };
    while (pos < clean.size() && lines.size() < maxLines) {
        size_t sp = clean.find_first_of(" \n", pos);
        std::string word = clean.substr(pos, sp == std::string::npos ? sp : sp - pos);
        bool newline = sp != std::string::npos && clean[sp] == '\n';
        pos = sp == std::string::npos ? clean.size() : sp + 1;
        if (word.empty()) { if (newline) flush(); continue; }
        std::string candidate = line.empty() ? word : line + " " + word;
        if (measureText(candidate, size).first <= maxWidth) {
            line = candidate;
        } else {
            flush();
            line = fitText(word, size, maxWidth);
        }
        if (newline) flush();
    }
    flush();
    if (lines.empty()) lines.push_back("");
    return lines;
}

void drawText(const std::string& text, int x, int y, int size, Color color) {
    std::string clean = cleanUtf8(text);
    if (clean.empty()) return;
    char keyBuf[64];
    std::snprintf(keyBuf, sizeof(keyBuf), "%d|%u,%u,%u,%u|", size, color.r, color.g,
                  color.b, color.a);
    std::string key = std::string(keyBuf) + clean;
    auto it = gfx.textCache.find(key);
    SDL_Texture* tex = nullptr;
    std::pair<int, int> dims;
    if (it != gfx.textCache.end()) {
        tex = it->second;
        dims = gfx.textSize[key];
    } else {
        TTF_Font* font = fontAt(size);
        if (!font) return;
        SDL_Color sdlColor{color.r, color.g, color.b, color.a};
        SDL_Surface* surf = TTF_RenderUTF8_Blended(font, clean.c_str(), sdlColor);
        if (!surf) return;
        tex = SDL_CreateTextureFromSurface(gfx.renderer, surf);
        dims = {surf->w, surf->h};
        SDL_FreeSurface(surf);
        if (!tex) return;
        if (gfx.textCache.size() > 600) { // simple cache reset
            for (auto& kv : gfx.textCache) SDL_DestroyTexture(kv.second);
            gfx.textCache.clear();
            gfx.textSize.clear();
        }
        gfx.textCache[key] = tex;
        gfx.textSize[key] = dims;
    }
    SDL_Rect dst{x, y, dims.first, dims.second};
    SDL_RenderCopy(gfx.renderer, tex, nullptr, &dst);
}

void fillRect(int x, int y, int w, int h, Color c) {
    SDL_SetRenderDrawColor(gfx.renderer, c.r, c.g, c.b, c.a);
    SDL_Rect r{x, y, w, h};
    SDL_RenderFillRect(gfx.renderer, &r);
}

void fillCircle(int cx, int cy, int radius, Color c) {
    SDL_SetRenderDrawColor(gfx.renderer, c.r, c.g, c.b, c.a);
    for (int dy = -radius; dy <= radius; dy++) {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= radius * radius) dx++;
        SDL_RenderDrawLine(gfx.renderer, cx - dx, cy + dy, cx + dx, cy + dy);
    }
}

void roundedRect(int x, int y, int w, int h, int radius, Color c) {
    if (radius > h / 2) radius = h / 2;
    if (radius > w / 2) radius = w / 2;
    fillRect(x + radius, y, w - 2 * radius, h, c);
    fillRect(x, y + radius, w, h - 2 * radius, c);
    fillCircle(x + radius, y + radius, radius, c);
    fillCircle(x + w - radius - 1, y + radius, radius, c);
    fillCircle(x + radius, y + h - radius - 1, radius, c);
    fillCircle(x + w - radius - 1, y + h - radius - 1, radius, c);
}

void panel(int x, int y, int w, int h) {
    roundedRect(x, y, w, h, 14, kBorder);
    roundedRect(x + 2, y + 2, w - 4, h - 4, 12, kPanel);
}

bool initGraphics(std::string& error) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        error = std::string("SDL_Init falhou: ") + SDL_GetError();
        return false;
    }
    if (TTF_Init() != 0) {
        error = std::string("TTF_Init falhou: ") + TTF_GetError();
        return false;
    }
    // Images are optional: if SDL2_image fails, the app still runs and
    // the details panel shows a placeholder instead.
    gfx.imgReady = (IMG_Init(IMG_INIT_PNG | IMG_INIT_JPG | IMG_INIT_WEBP) != 0);
    if (R_FAILED(plInitialize(PlServiceType_User)) ||
        R_FAILED(plGetSharedFontByType(&gfx.fontData, PlSharedFontType_Standard)) ||
        !gfx.fontData.address || gfx.fontData.size == 0) {
        error = "nao foi possivel carregar a fonte compartilhada do sistema (pl)";
        return false;
    }
    gfx.plReady = true;
    gfx.window = SDL_CreateWindow("chnxLaucher", SDL_WINDOWPOS_CENTERED,
                                  SDL_WINDOWPOS_CENTERED, kScreenW, kScreenH,
                                  SDL_WINDOW_FULLSCREEN);
    if (!gfx.window) {
        error = std::string("SDL_CreateWindow falhou: ") + SDL_GetError();
        return false;
    }
    gfx.renderer = SDL_CreateRenderer(gfx.window, -1,
                                      SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!gfx.renderer)
        gfx.renderer = SDL_CreateRenderer(gfx.window, -1, SDL_RENDERER_SOFTWARE);
    if (!gfx.renderer) {
        error = std::string("SDL_CreateRenderer falhou: ") + SDL_GetError();
        return false;
    }
    SDL_SetRenderDrawBlendMode(gfx.renderer, SDL_BLENDMODE_BLEND);
    if (!fontAt(22)) {
        error = std::string("fonte do sistema nao abriu no SDL2_ttf: ") + TTF_GetError();
        return false;
    }
    return true;
}

void exitGraphics() {
    for (auto& kv : gfx.imageCache) SDL_DestroyTexture(kv.second);
    gfx.imageCache.clear();
    gfx.imageSize.clear();
    gfx.imageLru.clear();
    for (auto& kv : gfx.textCache) SDL_DestroyTexture(kv.second);
    gfx.textCache.clear();
    gfx.textSize.clear();
    for (auto& kv : gfx.fonts) TTF_CloseFont(kv.second);
    gfx.fonts.clear();
    if (gfx.renderer) SDL_DestroyRenderer(gfx.renderer);
    if (gfx.window) SDL_DestroyWindow(gfx.window);
    if (gfx.imgReady) IMG_Quit();
    TTF_Quit();
    SDL_Quit();
    if (gfx.plReady) plExit();
}

std::string formatBytes(uint64_t bytes) {
    char buf[64];
    if (bytes >= 1024ull * 1024)
        std::snprintf(buf, sizeof(buf), "%.1f MiB", bytes / (1024.0 * 1024.0));
    else
        std::snprintf(buf, sizeof(buf), "%llu KiB",
                      static_cast<unsigned long long>(bytes / 1024));
    return buf;
}

void drawFrame(); // defined in the UI section below

void renderProgress() {
    if (gfx.renderer) drawFrame();
}

void printProgressScreen(const std::string& title) {
    g.progressActive = true;
    g.progressTitle = title;
    g.progressLog.clear();
    g.downloadPercent = -1;
    g.downloadNow = 0;
    g.downloadTotal = 0;
    renderProgress();
}

void endProgressScreen() {
    g.progressActive = false;
    g.downloadPercent = -1;
}

void logToScreen(const std::string& line) {
    g.progressLog.push_back(line);
    if (g.progressLog.size() > 9) g.progressLog.erase(g.progressLog.begin());
    renderProgress();
}

// ---------------------------------------------------------------- users/save

bool mountSaveForUser(int index, std::string& error) {
    if (g.saveMounted) {
        fsdevCommitDevice("save");
        fsdevUnmountDevice("save");
        g.saveMounted = false;
    }
    if (index < 0 || index >= static_cast<int>(g.users.size())) {
        error = "nenhum usuário selecionado";
        return false;
    }
    Result rc = fsdevMountSaveData("save", kMinecraftTitleId, g.users[index].uid);
    if (R_FAILED(rc)) {
        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "não foi possível abrir o save do Minecraft (erro 0x%x). "
                      "Abra o hbmenu segurando R ao iniciar um jogo (title takeover) "
                      "e confirme que o Minecraft já foi aberto neste usuário.",
                      static_cast<unsigned>(rc));
        error = buf;
        return false;
    }
    g.saveMounted = true;
    g.userIndex = index;
    g.backupDoneThisSession = false;
    return true;
}

void discoverUsers() {
    g.users.clear();
    s32 count = 0;
    if (R_FAILED(accountGetUserCount(&count)) || count <= 0) return;
    std::vector<AccountUid> uids(static_cast<size_t>(count));
    s32 total = 0;
    if (R_FAILED(accountListAllUsers(uids.data(), count, &total))) return;
    for (s32 i = 0; i < total; i++) {
        UserInfo info;
        info.uid = uids[static_cast<size_t>(i)];
        info.nickname = "Usuário " + std::to_string(i + 1);
        AccountProfile profile;
        if (R_SUCCEEDED(accountGetProfile(&profile, info.uid))) {
            AccountProfileBase base;
            if (R_SUCCEEDED(accountProfileGet(&profile, nullptr, &base)) && base.nickname[0] != '\0')
                info.nickname = base.nickname;
            accountProfileClose(&profile);
        }
        // Probe: does this user have a Minecraft save with com.mojang?
        if (R_SUCCEEDED(fsdevMountSaveData("save", kMinecraftTitleId, info.uid))) {
            info.hasMinecraftSave = bedrock::pathExists(kComMojang) ||
                                    bedrock::pathExists("save:/games");
            fsdevUnmountDevice("save");
        }
        g.users.push_back(info);
    }
}

bool ensureSaveMounted(std::string& error) {
    if (g.saveMounted) return true;
    int preferred = -1;
    for (size_t i = 0; i < g.users.size(); i++) {
        if (g.users[i].hasMinecraftSave) { preferred = static_cast<int>(i); break; }
    }
    if (preferred < 0 && !g.users.empty()) preferred = 0;
    if (preferred < 0) {
        error = "nenhum usuário encontrado no console";
        return false;
    }
    return mountSaveForUser(preferred, error);
}

bool commitSave(std::string& error) {
    if (!g.saveMounted) return true;
    Result rc = fsdevCommitDevice("save");
    if (R_FAILED(rc)) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "falha ao gravar o save (erro 0x%x)", static_cast<unsigned>(rc));
        error = buf;
        return false;
    }
    return true;
}

// Backup of current packs (not worlds) once per session, before modifying.
bool ensureBackup(std::string& error) {
    if (g.backupDoneThisSession) return true;
    std::time_t now = std::time(nullptr);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    std::string userName = g.userIndex >= 0 ? g.users[g.userIndex].nickname : "usuario";
    std::string dest = std::string(kBackupsDir) + "/" +
                       bedrock::sanitizeName(userName, "usuario") + "-" + stamp;
    logToScreen("Fazendo backup dos packs atuais em:");
    logToScreen(dest);
    const char* folders[] = {"behavior_packs", "resource_packs", "skin_packs"};
    for (const char* folder : folders) {
        std::string src = std::string(kComMojang) + "/" + folder;
        if (!bedrock::isDirectory(src)) continue;
        uint64_t size = bedrock::treeSize(src);
        logToScreen(std::string("  ") + folder + " (" +
                    std::to_string(size / (1024 * 1024)) + " MiB)...");
        if (!bedrock::copyTree(src, dest + "/" + folder, error)) {
            error = "backup falhou, instalação cancelada: " + error;
            return false;
        }
    }
    if (!bedrock::makeDirs(dest)) {
        error = "backup falhou: não foi possível criar " + dest;
        return false;
    }
    bedrock::writeFile(dest + "/LEIA-ME.txt",
                       "Backup automático do chnxLaucher antes de modificar os packs.\n"
                       "Para restaurar, copie as pastas de volta para games/com.mojang\n"
                       "dentro do save do Minecraft (ex.: com o JKSV/Checkpoint).\n");
    g.backupDoneThisSession = true;
    g.backupPath = dest;
    logToScreen("Backup concluído.");
    return true;
}

// ------------------------------------------------------------------ download

struct DownloadCtx {
    FILE* file = nullptr;
    std::string* memory = nullptr;
    uint64_t downloaded = 0;
    uint64_t lastShown = 0;
    int lastPercent = -1;
    Uint32 lastRenderMs = 0;
};

int downloadProgress(void* userdata, curl_off_t dltotal, curl_off_t dlnow,
                     curl_off_t, curl_off_t) {
    auto* ctx = static_cast<DownloadCtx*>(userdata);
    if (!ctx->file) return 0;
    if (dltotal > 0) {
        int percent = static_cast<int>(dlnow * 100 / dltotal);
        Uint32 now = SDL_GetTicks();
        if (percent == ctx->lastPercent && now - ctx->lastRenderMs < 250) return 0;
        ctx->lastPercent = percent;
        ctx->lastRenderMs = now;
        g.downloadPercent = percent;
        g.downloadNow = static_cast<uint64_t>(dlnow);
        g.downloadTotal = static_cast<uint64_t>(dltotal);
        renderProgress();
    }
    return 0;
}

size_t writeToFile(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<DownloadCtx*>(userdata);
    size_t bytes = size * nmemb;
    if (ctx->file) {
        if (std::fwrite(ptr, 1, bytes, ctx->file) != bytes) return 0;
    } else if (ctx->memory) {
        ctx->memory->append(static_cast<char*>(ptr), bytes);
        if (ctx->memory->size() > 4 * 1024 * 1024) return 0; // catalog cap
    }
    ctx->downloaded += bytes;
    // Fallback counter when the server does not report a total size
    // (the progress callback draws the bar when it does).
    if (ctx->file && ctx->lastPercent < 0 &&
        ctx->downloaded - ctx->lastShown >= 512 * 1024) {
        ctx->lastShown = ctx->downloaded;
        g.downloadNow = ctx->downloaded;
        g.downloadTotal = 0;
        renderProgress();
    }
    return bytes;
}

bool downloadToFile(const std::string& url, const std::string& destPath, std::string& error) {
    std::string partPath = destPath + ".part";
    bedrock::removeTree(partPath);
    FILE* f = std::fopen(partPath.c_str(), "wb");
    if (!f) { error = "não foi possível criar " + partPath; return false; }

    CURL* curl = curl_easy_init();
    if (!curl) { std::fclose(f); error = "falha ao iniciar o download"; return false; }
    DownloadCtx ctx;
    ctx.file = f;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToFile);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, downloadProgress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
                     (std::string("chnxLaucher/") + kAppVersion +
                      " (Nintendo Switch homebrew)").c_str());
    curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/cacert.pem");
    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);
    std::fflush(f);
    std::fclose(f);
    if (res != CURLE_OK) {
        bedrock::removeTree(partPath);
        error = std::string("download falhou: ") + curl_easy_strerror(res) +
                (httpCode ? " (HTTP " + std::to_string(httpCode) + ")" : "");
        return false;
    }
    bedrock::removeTree(destPath);
    if (std::rename(partPath.c_str(), destPath.c_str()) != 0) {
        error = "não foi possível finalizar o arquivo baixado";
        return false;
    }
    return true;
}

bool downloadToString(const std::string& url, std::string& out, std::string& error,
                      const std::vector<std::string>& headers = {},
                      long timeoutSec = 30) {
    CURL* curl = curl_easy_init();
    if (!curl) { error = "falha ao iniciar o download"; return false; }
    DownloadCtx ctx;
    ctx.memory = &out;
    out.clear();
    curl_slist* headerList = nullptr;
    for (const auto& h : headers)
        headerList = curl_slist_append(headerList, h.c_str());
    if (headerList) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToFile);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, std::min(timeoutSec, 15L));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSec);
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
                     (std::string("chnxLaucher/") + kAppVersion +
                      " (Nintendo Switch homebrew)").c_str());
    curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/cacert.pem");
    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if (headerList) curl_slist_free_all(headerList);
    if (res != CURLE_OK) {
        error = std::string("download falhou: ") + curl_easy_strerror(res);
        return false;
    }
    return true;
}

// ------------------------------------------------------------- add-on images
// Downloaded on demand (first time an item is selected), cached on the SD
// at sdmc:/switch/chnxLaucher/images/<id>.img and as an LRU of textures.
// Short timeout and one attempt per item per session: a slow or dead
// image host must never stall navigation. Failures show a placeholder.

constexpr uint64_t kMaxImageBytes = 2 * 1024 * 1024;
constexpr size_t kMaxImageTextures = 12;

std::string imageCachePath(const std::string& id) {
    std::string safe;
    for (char c : id) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_';
        safe += ok ? c : '_';
    }
    if (safe.empty()) safe = "addon";
    return std::string(kImagesDir) + "/" + safe + ".img";
}

bool downloadImageFile(const std::string& url, const std::string& destPath) {
    std::string partPath = destPath + ".part";
    bedrock::removeTree(partPath);
    FILE* f = std::fopen(partPath.c_str(), "wb");
    if (!f) return false;
    CURL* curl = curl_easy_init();
    if (!curl) { std::fclose(f); bedrock::removeTree(partPath); return false; }
    DownloadCtx ctx;
    ctx.file = f;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToFile);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 4L);
    curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE,
                     static_cast<curl_off_t>(kMaxImageBytes));
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
                     (std::string("chnxLaucher/") + kAppVersion +
                      " (Nintendo Switch homebrew)").c_str());
    curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/cacert.pem");
    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    std::fflush(f);
    std::fclose(f);
    uint64_t size = bedrock::treeSize(partPath);
    if (res != CURLE_OK || size == 0 || size > kMaxImageBytes) {
        bedrock::removeTree(partPath);
        return false;
    }
    bedrock::removeTree(destPath);
    return std::rename(partPath.c_str(), destPath.c_str()) == 0;
}

// Returns the texture for a catalog entry image, or nullptr for the
// placeholder. Called from drawDetails; only the first call per item
// can block (bounded by the download timeout), the rest are cache hits.
SDL_Texture* catalogImageTexture(const CatalogEntry& entry) {
    if (!gfx.imgReady || entry.image.empty()) return nullptr;
    auto it = gfx.imageCache.find(entry.id);
    if (it != gfx.imageCache.end()) {
        // Refresh LRU position.
        auto& lru = gfx.imageLru;
        lru.erase(std::remove(lru.begin(), lru.end(), entry.id), lru.end());
        lru.push_back(entry.id);
        return it->second;
    }
    if (gfx.imageTried[entry.id]) return nullptr;
    gfx.imageTried[entry.id] = true;

    std::string path = imageCachePath(entry.id);
    uint64_t size = bedrock::treeSize(path);
    if (size == 0 || size > kMaxImageBytes) {
        bedrock::makeDirs(kImagesDir);
        if (!downloadImageFile(entry.image, path)) return nullptr;
    }
    SDL_Surface* surf = IMG_Load(path.c_str());
    if (!surf) {
        // Corrupt/unsupported cache file: drop it so a later session retries.
        bedrock::removeTree(path);
        return nullptr;
    }
    SDL_Texture* tex = SDL_CreateTextureFromSurface(gfx.renderer, surf);
    std::pair<int, int> dims{surf->w, surf->h};
    SDL_FreeSurface(surf);
    if (!tex) return nullptr;
    gfx.imageCache[entry.id] = tex;
    gfx.imageSize[entry.id] = dims;
    gfx.imageLru.push_back(entry.id);
    while (gfx.imageLru.size() > kMaxImageTextures) {
        const std::string oldest = gfx.imageLru.front();
        gfx.imageLru.erase(gfx.imageLru.begin());
        auto old = gfx.imageCache.find(oldest);
        if (old != gfx.imageCache.end()) {
            SDL_DestroyTexture(old->second);
            gfx.imageCache.erase(old);
            gfx.imageSize.erase(oldest);
            gfx.imageTried.erase(oldest); // reload from disk cache if revisited
        }
    }
    return tex;
}

// --------------------------------------------------------------- self-update
// Fonte: GitHub Releases de hallanbrito/chnxLaucher. A checagem roda uma
// vez ao abrir, com timeout curto e falha silenciosa (sem rede = sem
// aviso). Só oferece se a versão da release for maior que a atual e
// houver um asset chamado exatamente chnxLaucher.nro.

bool parseSemver(const std::string& text, int parts[3]) {
    std::string s = text;
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(s.begin());
    parts[0] = parts[1] = parts[2] = 0;
    size_t pos = 0;
    for (int i = 0; i < 3; i++) {
        if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return i > 0;
        int value = 0;
        while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9')
            value = value * 10 + (s[pos++] - '0');
        parts[i] = value;
        if (pos < s.size() && s[pos] == '.') pos++;
        else break; // ignores "-beta" etc. after the numbers
    }
    return true;
}

bool versionIsNewer(const std::string& remote, const std::string& current) {
    int r[3], c[3];
    if (!parseSemver(remote, r) || !parseSemver(current, c)) return false;
    for (int i = 0; i < 3; i++) {
        if (r[i] != c[i]) return r[i] > c[i];
    }
    return false;
}

std::string stripLeadingV(const std::string& s) {
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) return s.substr(1);
    return s;
}

void checkForUpdate() {
    g.updateCheckDone = true;
    std::string text, error;
    std::vector<std::string> headers = {
        "Accept: application/vnd.github+json",
        "X-GitHub-Api-Version: 2022-11-28",
    };
    // Timeout curto: não pode travar a abertura do app.
    if (!downloadToString(kUpdateApiUrl, text, error, headers, 5)) return;
    jsonmin::Value root;
    if (!jsonmin::parse(text, root, error) || !root.isObject()) return;
    std::string tag = root.getString("tag_name");
    if (tag.empty() || !versionIsNewer(tag, kAppVersion)) return;
    const jsonmin::Value* assets = root.find("assets");
    if (!assets || !assets->isArray()) return;
    for (const auto& asset : assets->array) {
        if (asset.getString("name") == "chnxLaucher.nro") {
            std::string url = asset.getString("browser_download_url");
            if (url.rfind("https://", 0) != 0) return;
            g.updateVersion = stripLeadingV(tag);
            g.updateUrl = url;
            g.updateAvailable = true;
            return;
        }
    }
}

void performUpdate() {
    std::string version = g.updateVersion;
    printProgressScreen("Atualizando chnxLaucher para v" + version);
    std::vector<std::string> logLines;
    logLines.push_back("chnxLaucher auto-update: v" + std::string(kAppVersion) +
                       " -> v" + version);
    auto stepLog = [&](const std::string& line) {
        logLines.push_back(line);
        logToScreen(line);
    };
    auto finishLog = [&]() {
        std::string text;
        for (const auto& line : logLines) text += line + "\n";
        bedrock::writeFile(kUpdateLogPath, text);
    };

    // Destino primeiro: o temporário precisa nascer no mesmo diretório
    // dele para o rename final não cruzar diretórios.
    std::string dest = g.selfPath;
    if (!bedrock::pathExists(dest) && bedrock::pathExists(kDefaultSelfPath))
        dest = kDefaultSelfPath;
    if (!bedrock::pathExists(dest)) {
        setStatus("Atualização falhou (localizar o .nro atual): não achei " + dest);
        logLines.push_back("FALHOU localizar destino: " + dest);
        finishLog();
        endProgressScreen();
        return;
    }
    std::string destDir = selfupdate::dirOf(dest);
    std::string tmpPath = destDir + "/.chnxLaucher-update.tmp";
    std::string sameDirBackup = destDir + "/.chnxLaucher-backup.nro";
    bedrock::removeTree(tmpPath);
    bedrock::removeTree(tmpPath + ".part");

    std::string error;
    stepLog("Baixando chnxLaucher.nro da release v" + version + "...");
    if (!downloadToFile(g.updateUrl, tmpPath, error)) {
        setStatus("Atualização falhou (download): " + error);
        logLines.push_back("FALHOU download: " + error);
        bedrock::removeTree(tmpPath);
        finishLog();
        endProgressScreen();
        return;
    }
    uint64_t size = 0;
    if (!selfupdate::looksLikeNro(tmpPath, size)) {
        setStatus("Atualização falhou (validação): arquivo baixado não "
                  "parece um .nro válido.");
        logLines.push_back("FALHOU validacao do temporario: " + tmpPath);
        bedrock::removeTree(tmpPath);
        finishLog();
        endProgressScreen();
        return;
    }
    stepLog("Download conferido (" + formatBytes(size) + ").");

    // Backup antes de qualquer substituição, conferido byte a byte
    // pelo tamanho: sem backup válido, não mexe no destino.
    uint64_t destSize = bedrock::treeSize(dest);
    stepLog("Guardando backup da versão atual...");
    uint64_t backupSize = 0;
    if (!bedrock::copyFile(dest, kUpdateBackupPath, error) ||
        !selfupdate::looksLikeNro(kUpdateBackupPath, backupSize, destSize)) {
        setStatus("Atualização falhou (backup): " +
                  (error.empty() ? std::string("backup não confere com o atual")
                                 : error));
        logLines.push_back("FALHOU backup: " + error);
        bedrock::removeTree(tmpPath);
        finishLog();
        endProgressScreen();
        return;
    }
    stepLog("Backup conferido em " + std::string(kUpdateBackupPath) + ".");

    stepLog("Substituindo " + dest + "...");
    selfupdate::Result result =
        selfupdate::replaceNro(tmpPath, dest, kUpdateBackupPath, sameDirBackup);
    for (const auto& line : result.log) stepLog(line);
    bedrock::removeTree(tmpPath);
    finishLog();
    endProgressScreen();

    if (result.ok) {
        g.updateAvailable = false;
        g.updateDoneVersion = version;
        setStatus("Atualizado para v" + version + " (via " + result.method +
                  "). Feche o app (+) e abra de novo.");
    } else if (result.restored) {
        setStatus("Atualização falhou (" + result.error +
                  "); versão atual restaurada do backup. Log: " +
                  kUpdateLogPath);
    } else {
        setStatus("Atualização falhou (" + result.error +
                  ") e a restauração automática não conferiu. Backup em " +
                  kUpdateBackupPath + "; log em " + kUpdateLogPath);
    }
}

// ------------------------------------------------------------------- catalog

std::string catalogUrl() {
    std::string text;
    if (bedrock::readFile(kCatalogUrlFile, text)) {
        std::string line;
        for (char c : text) {
            if (c == '\n' || c == '\r') break;
            line += c;
        }
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.erase(line.begin());
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (line.rfind("http://", 0) == 0 || line.rfind("https://", 0) == 0) return line;
    }
    return kDefaultCatalogUrl;
}

void loadCatalogOffline() {
    std::string text, error;
    std::vector<CatalogEntry> entries;
    if (bedrock::readFile(kCatalogCache, text) && bedrock::parseCatalog(text, entries, error)) {
        g.catalog = entries;
        setStatus("Catálogo carregado do cache local (" + std::to_string(entries.size()) +
                  " itens). X atualiza online.");
        return;
    }
    if (bedrock::readFile("romfs:/catalog.json", text) &&
        bedrock::parseCatalog(text, entries, error)) {
        g.catalog = entries;
        setStatus("Catálogo embutido carregado. X atualiza online.");
        return;
    }
    g.catalog.clear();
    setStatus("Sem catálogo. Aperte X para baixar ou use a aba Locais.");
}

void refreshCatalogOnline() {
    printProgressScreen("Atualizando catálogo...");
    std::string url = catalogUrl();
    logToScreen(url);
    std::string text, error;
    if (!downloadToString(url, text, error)) {
        setStatus("Falha ao atualizar catálogo: " + error);
        endProgressScreen();
        return;
    }
    std::vector<CatalogEntry> entries;
    if (!bedrock::parseCatalog(text, entries, error)) {
        setStatus("Catálogo online inválido: " + error);
        endProgressScreen();
        return;
    }
    bedrock::writeFile(kCatalogCache, text);
    g.catalog = entries;
    g.selection = 0;
    setStatus("Catálogo atualizado: " + std::to_string(entries.size()) + " add-ons.");
    endProgressScreen();
}

void scanLocalFiles() {
    g.localFiles.clear();
    for (const auto& name : bedrock::listDir(kDownloadsDir)) {
        if (bedrock::isSupportedPackageName(name) &&
            !bedrock::isDirectory(std::string(kDownloadsDir) + "/" + name))
            g.localFiles.push_back(name);
    }
}

// ------------------------------------------------- installed detection
// Two signals: (1) ids recorded in installed.txt when installing from the
// catalog; (2) name matching against packs/worlds already in the save
// (covers installs from before this version and from the Local tab).

std::string stripBracketed(const std::string& s) {
    std::string out;
    int depth = 0;
    for (char c : s) {
        if (c == '(' || c == '[') depth++;
        else if (c == ')' || c == ']') { if (depth > 0) depth--; }
        else if (depth == 0) out += c;
    }
    return out;
}

// Lowercase, drop Minecraft color codes (section sign + code) and every
// non-alphanumeric character, so "Mini Blocks [BP]" -> "miniblocks".
std::string normalizeName(const std::string& s) {
    std::string clean = stripBracketed(s);
    std::string out;
    for (size_t i = 0; i < clean.size(); i++) {
        unsigned char c = static_cast<unsigned char>(clean[i]);
        if (c == 0xC2 && i + 1 < clean.size() &&
            static_cast<unsigned char>(clean[i + 1]) == 0xA7) {
            i += 2; // skip section sign and its code character
            continue;
        }
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            out += static_cast<char>(c);
    }
    return out;
}

std::vector<std::string> nameWords(const std::string& s) {
    std::string clean = bedrock::toLower(stripBracketed(s));
    std::vector<std::string> words;
    std::string cur;
    for (char c : clean) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) cur += c;
        else {
            if (cur.size() >= 3 && cur != "and" && cur != "the") words.push_back(cur);
            cur.clear();
        }
    }
    if (cur.size() >= 3 && cur != "and" && cur != "the") words.push_back(cur);
    return words;
}

bool namesMatch(const std::string& catalogName, const std::string& installedName) {
    std::string cat = normalizeName(catalogName);
    std::string inst = normalizeName(installedName);
    // Short pack names that are the catalog name's first word ("QoF").
    std::vector<std::string> firstWords = nameWords(catalogName);
    if (inst.size() >= 3 && !firstWords.empty() && firstWords[0] == inst)
        return true;
    if (cat.size() < 4 || inst.size() < 4) return false;
    if (cat == inst) return true;
    // Containment either way, with the shorter side long enough to be
    // distinctive (avoids "No Fog" matching unrelated short names).
    const std::string& shorter = cat.size() < inst.size() ? cat : inst;
    const std::string& longer = cat.size() < inst.size() ? inst : cat;
    if (shorter.size() >= 6 && longer.find(shorter) != std::string::npos) return true;
    // Word overlap: most significant catalog words appear in the installed
    // name (e.g. "Cobblemon: Radical Gyms" vs "Radical Gyms & Structures").
    std::vector<std::string> words = nameWords(catalogName);
    if (words.size() >= 2) {
        int matched = 0;
        for (const auto& w : words)
            if (inst.find(w) != std::string::npos) matched++;
        if (matched >= 2 && matched * 2 >= static_cast<int>(words.size()) + 1)
            return true;
    }
    return false;
}

void loadInstalledRegistry() {
    g.recordedInstalledIds.clear();
    std::string text;
    if (!bedrock::readFile(kInstalledRegistry, text)) return;
    std::string line;
    for (char c : text) {
        if (c == '\n' || c == '\r') {
            if (!line.empty()) g.recordedInstalledIds.push_back(line);
            line.clear();
        } else line += c;
    }
    if (!line.empty()) g.recordedInstalledIds.push_back(line);
}

void saveInstalledRegistry() {
    std::string text;
    for (const auto& id : g.recordedInstalledIds) text += id + "\n";
    bedrock::writeFile(kInstalledRegistry, text);
}

void recordInstalledId(const std::string& id) {
    if (id.empty()) return;
    for (const auto& existing : g.recordedInstalledIds)
        if (existing == id) return;
    g.recordedInstalledIds.push_back(id);
    saveInstalledRegistry();
}

bool isCatalogEntryInstalled(const CatalogEntry& entry) {
    for (const auto& id : g.recordedInstalledIds)
        if (!entry.id.empty() && id == entry.id) return true;
    for (const auto& item : g.installed)
        if (namesMatch(entry.name, item.name)) return true;
    return false;
}

// After removing a pack/world, drop recorded ids that referred to it and
// no longer match anything left in the save (e.g. both BP and RP removed).
void pruneRegistryAfterRemoval(const std::string& removedName) {
    bool changed = false;
    std::vector<std::string> kept;
    for (const auto& id : g.recordedInstalledIds) {
        bool drop = false;
        for (const auto& entry : g.catalog) {
            if (entry.id == id && namesMatch(entry.name, removedName)) {
                bool stillThere = false;
                for (const auto& item : g.installed)
                    if (namesMatch(entry.name, item.name)) stillThere = true;
                drop = !stillThere;
            }
        }
        if (drop) changed = true;
        else kept.push_back(id);
    }
    if (changed) {
        g.recordedInstalledIds = kept;
        saveInstalledRegistry();
    }
}

void refreshInstalled() {
    g.installed.clear();
    std::string error;
    if (ensureSaveMounted(error))
        g.installed = bedrock::listInstalled(kComMojang);
}

// -------------------------------------------------------------------- actions

bool installFromPackageFile(const std::string& packagePath, const std::string& expectedSha256) {
    printProgressScreen("Instalando " + bedrock::baseName(packagePath));
    std::string error;
    bool ok = false;
    do {
        if (!expectedSha256.empty()) {
            bool hashOk = false;
            std::string actual = bedrock::sha256FileHex(packagePath, hashOk);
            if (!hashOk || bedrock::toLower(actual) != bedrock::toLower(expectedSha256)) {
                setStatus("SHA-256 não confere. Instalação cancelada por segurança.");
                break;
            }
            logToScreen("SHA-256 conferido.");
        }
        if (!ensureSaveMounted(error)) { setStatus(error); break; }
        if (!bedrock::pathExists(kComMojang)) {
            // First run: create the structure Minecraft expects.
            bedrock::makeDirs(kComMojang);
        }
        if (!ensureBackup(error)) { setStatus(error); break; }

        std::vector<InstalledItem> installed;
        if (!bedrock::installPackage(packagePath, kComMojang, kStagingDir, installed, error,
                                     [](const std::string& line) { logToScreen(line); })) {
            setStatus("Instalação falhou: " + error);
            break;
        }
        if (!commitSave(error)) {
            setStatus("Instalado, mas " + error);
            break;
        }
        std::string names;
        for (size_t i = 0; i < installed.size(); i++) {
            if (i) names += ", ";
            names += installed[i].name + " (" + installed[i].kind + ")";
        }
        setStatus("Instalado: " + names +
                  ". Abra o Minecraft e ative o pack nas configurações do mundo.");
        refreshInstalled();
        ok = true;
    } while (false);
    endProgressScreen();
    return ok;
}

void installCatalogEntry(const CatalogEntry& entry) {
    printProgressScreen("Baixando " + entry.name);
    logToScreen(entry.url);
    bedrock::makeDirs(kDownloadsDir);
    std::string dest = std::string(kDownloadsDir) + "/" + entry.fileName;
    std::string error;
    if (!downloadToFile(entry.url, dest, error)) {
        setStatus(error);
        endProgressScreen();
        return;
    }
    logToScreen("Download concluído: " + entry.fileName);
    endProgressScreen();
    if (installFromPackageFile(dest, entry.sha256))
        recordInstalledId(entry.id);
    scanLocalFiles();
}

void installByUrl(const std::string& url) {
    std::string path = url;
    size_t q = path.find_first_of("?#");
    if (q != std::string::npos) path = path.substr(0, q);
    std::string fileName = bedrock::sanitizeName(bedrock::baseName(path), "addon.mcaddon");
    if (!bedrock::isSupportedPackageName(fileName)) {
        setStatus("A URL precisa terminar em .mcaddon, .mcpack, .mcworld ou .zip");
        return;
    }
    CatalogEntry entry;
    entry.name = fileName;
    entry.url = url;
    entry.fileName = fileName;
    installCatalogEntry(entry);
}

void removeSelectedInstalled() {
    if (g.selection < 0 || g.selection >= static_cast<int>(g.installed.size())) return;
    InstalledItem item = g.installed[g.selection];
    printProgressScreen("Removendo " + item.name);
    std::string error;
    do {
        if (!ensureSaveMounted(error)) { setStatus(error); break; }
        if (!ensureBackup(error)) { setStatus(error); break; }
        if (!bedrock::removeInstalled(kComMojang, item, error)) {
            setStatus("Remoção falhou: " + error);
            break;
        }
        if (!commitSave(error)) { setStatus("Removido, mas " + error); break; }
        setStatus("Removido: " + item.name);
        refreshInstalled();
        pruneRegistryAfterRemoval(item.name);
        if (g.selection >= static_cast<int>(g.installed.size()))
            g.selection = g.installed.empty() ? 0 : static_cast<int>(g.installed.size()) - 1;
    } while (false);
    endProgressScreen();
}

std::string promptUrl() {
    // System keyboard applet. Present one last frame first and stop
    // rendering while the applet owns the screen (standard SDL2 homebrew
    // pattern); the main loop redraws right after we return.
    drawFrame();
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0))) return "";
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetGuideText(&kbd, "URL direta do .mcaddon/.mcpack/.mcworld");
    swkbdConfigSetInitialText(&kbd, "https://");
    char buf[1024] = {0};
    Result rc = swkbdShow(&kbd, buf, sizeof(buf));
    swkbdClose(&kbd);
    if (R_FAILED(rc)) return "";
    return buf;
}

// ----------------------------------------------------------------------- UI

int currentListSize() {
    if (g.view == View::Catalog) return static_cast<int>(g.catalog.size());
    if (g.view == View::Local) return static_cast<int>(g.localFiles.size());
    return static_cast<int>(g.installed.size());
}

bool statusLooksLikeError(const std::string& s) {
    std::string lower = bedrock::toLower(s);
    return lower.find("falha") != std::string::npos ||
           lower.find("erro") != std::string::npos ||
           lower.find("não foi possível") != std::string::npos ||
           lower.find("cancelada") != std::string::npos ||
           lower.find("sem catálogo") != std::string::npos;
}

bool statusLooksLikeSuccess(const std::string& s) {
    return s.rfind("Instalado:", 0) == 0 || s.rfind("Removido:", 0) == 0 ||
           s.rfind("Catálogo atualizado", 0) == 0;
}

std::string kindBadge(const std::string& kind) {
    if (kind == "behavior") return "BP";
    if (kind == "resource") return "RP";
    if (kind == "skin") return "SKIN";
    if (kind == "world") return "MUNDO";
    return kind;
}

void drawHeader() {
    // Logo block: grass-green square with a darker base, Minecraft-ish.
    roundedRect(36, 26, 56, 56, 10, kGreen);
    fillRect(36, 62, 56, 20, kGreenDark);
    drawText("ch", 48, 36, 30, kWhite);
    drawText("chnxLaucher", 108, 24, 42, kText);
    int titleW = measureText("chnxLaucher", 42).first;
    std::string ver = std::string("v") + kAppVersion;
    int verW = measureText(ver, 20).first;
    roundedRect(108 + titleW + 16, 38, verW + 20, 30, 15, kGreenDark);
    drawText(ver, 108 + titleW + 26, 42, 20, kGreenSoft);
    drawText("Add-ons do Minecraft Bedrock direto no Switch", 110, 72, 20, kMuted);

    // User pill, right aligned.
    std::string userLine = "Usuário: ";
    if (g.userIndex >= 0 && g.userIndex < static_cast<int>(g.users.size()))
        userLine += g.users[g.userIndex].nickname;
    else if (!g.users.empty())
        userLine += g.users[0].nickname + " (save não montado)";
    else
        userLine += "nenhum";
    userLine = fitText(userLine, 21, 420);
    int pillW = measureText(userLine, 21).first + 36;
    roundedRect(kScreenW - 36 - pillW, 34, pillW, 42, 21, kPanelAlt);
    fillCircle(kScreenW - 36 - pillW + 20, 55, 6, kGreen);
    drawText(userLine, kScreenW - 36 - pillW + 36, 43, 21, kText);

    // Update banner, right aligned under the user pill.
    if (g.updateAvailable) {
        std::string banner = "Atualização v" + g.updateVersion +
                             " disponível — aperte ZR";
        int bw = measureText(banner, 20).first;
        roundedRect(kScreenW - 36 - bw - 32, 80, bw + 32, 30, 15, kYellow);
        drawText(banner, kScreenW - 36 - bw - 16, 84, 20, Color{40, 34, 10, 255});
    }
}

void drawTabs() {
    struct Tab { const char* label; View view; int count; };
    Tab tabs[] = {
        {"Catálogo", View::Catalog, static_cast<int>(g.catalog.size())},
        {"Locais", View::Local, static_cast<int>(g.localFiles.size())},
        {"Instalados", View::Installed, static_cast<int>(g.installed.size())},
    };
    int x = 36;
    for (const auto& tab : tabs) {
        std::string label = std::string(tab.label) + "  (" + std::to_string(tab.count) + ")";
        int w = measureText(label, 24).first + 52;
        bool active = g.view == tab.view;
        roundedRect(x, 104, w, 48, 12, active ? kGreen : kPanelAlt);
        drawText(label, x + 26, 114, 24, active ? kWhite : kMuted);
        x += w + 14;
    }
    int total = currentListSize();
    std::string position = total > 0 ? std::to_string(g.selection + 1) + " / " +
                                           std::to_string(total)
                                     : "0 / 0";
    int posW = measureText(position, 22).first;
    drawText(position, kScreenW - 36 - posW, 116, 22, kCyan);
    if (g.view == View::Catalog) {
        std::string legend = "OK = já instalado";
        int lw = measureText(legend, 20).first;
        drawText(legend, kScreenW - 36 - posW - lw - 24, 118, 20, kGreenSoft);
    }
}

void drawList() {
    const int x = 36, y = 166, w = 712, h = 428;
    panel(x, y, w, h);
    int total = currentListSize();
    if (total == 0) {
        std::string msg;
        if (g.view == View::Catalog)
            msg = "Catálogo vazio — aperte X para atualizar online.";
        else if (g.view == View::Local)
            msg = "Nenhum arquivo em sdmc:/switch/chnxLaucher/downloads/";
        else
            msg = "Nenhum pack/mundo encontrado no save.";
        for (size_t i = 0; i < wrapTextPx(msg, 23, w - 56, 3).size(); i++)
            drawText(wrapTextPx(msg, 23, w - 56, 3)[i], x + 28, y + 28 + static_cast<int>(i) * 32,
                     23, kMuted);
        return;
    }
    int start = 0;
    if (total > kListVisible) {
        start = g.selection - kListVisible / 2;
        if (start < 0) start = 0;
        if (start > total - kListVisible) start = total - kListVisible;
    }
    const int rowH = 27;
    const int listX = x + 14, listY = y + 10, listW = w - 28 - 14; // room for scrollbar
    for (int i = start; i < total && i < start + kListVisible; i++) {
        int rowY = listY + (i - start) * rowH;
        bool selected = i == g.selection;
        if (selected) roundedRect(listX, rowY - 2, listW, rowH, 8, kGreenDark);

        std::string name, meta;
        bool installedMark = false;
        if (g.view == View::Catalog) {
            const auto& e = g.catalog[i];
            name = e.name;
            if (!e.version.empty()) meta = "v" + e.version;
            if (!e.minecraftVersion.empty())
                meta += (meta.empty() ? "" : "  ") + std::string("MC ") + e.minecraftVersion;
            installedMark = isCatalogEntryInstalled(e);
        } else if (g.view == View::Local) {
            name = g.localFiles[i];
            meta = formatBytes(bedrock::treeSize(std::string(kDownloadsDir) + "/" + name));
        } else {
            const auto& item = g.installed[i];
            name = item.name;
            meta = kindBadge(item.kind);
        }
        int textX = listX + 14;
        if (installedMark) {
            roundedRect(textX, rowY + 2, 40, 20, 10, kGreen);
            drawText("OK", textX + 8, rowY + 2, 17, kWhite);
            textX += 52;
        }
        int metaW = meta.empty() ? 0 : measureText(meta, 19).first + 16;
        drawText(fitText(name, 22, listX + listW - textX - metaW), textX, rowY, 22,
                 selected ? kWhite : kText);
        if (!meta.empty())
            drawText(meta, listX + listW - metaW + 2, rowY + 3, 19,
                     selected ? kGreenSoft : kMuted);
    }
    // Scrollbar
    if (total > kListVisible) {
        int trackX = x + w - 20, trackY = y + 12, trackH = h - 24;
        roundedRect(trackX, trackY, 6, trackH, 3, kPanelAlt);
        int thumbH = std::max(28, trackH * kListVisible / total);
        int thumbY = trackY + (trackH - thumbH) * start / (total - kListVisible);
        roundedRect(trackX, thumbY, 6, thumbH, 3, kGreen);
    }
}

void drawDetails() {
    const int x = 764, y = 166, w = 480, h = 428;
    panel(x, y, w, h);
    const int innerX = x + 26, innerW = w - 52;
    int cy = y + 22;

    std::string title, meta1, meta2, description;
    bool installedMark = false;
    const CatalogEntry* catalogEntry = nullptr;
    if (g.view == View::Catalog && g.selection < static_cast<int>(g.catalog.size())) {
        catalogEntry = &g.catalog[g.selection];
        const auto& e = g.catalog[g.selection];
        title = e.name;
        if (!e.author.empty()) meta1 = "por " + e.author;
        if (!e.version.empty()) meta2 = "Versão " + e.version;
        if (!e.minecraftVersion.empty())
            meta2 += (meta2.empty() ? "" : "   ") + std::string("Minecraft ") + e.minecraftVersion;
        description = e.description;
        installedMark = isCatalogEntryInstalled(e);
    } else if (g.view == View::Local && g.selection < static_cast<int>(g.localFiles.size())) {
        const std::string& name = g.localFiles[g.selection];
        title = name;
        meta1 = "Arquivo local no cartão SD";
        meta2 = formatBytes(bedrock::treeSize(std::string(kDownloadsDir) + "/" + name));
        description = "Aperte A duas vezes para instalar no save do Minecraft. "
                      "Um backup dos packs atuais é feito antes.";
    } else if (g.view == View::Installed && g.selection < static_cast<int>(g.installed.size())) {
        const auto& item = g.installed[g.selection];
        title = item.name;
        meta1 = "Tipo: " + kindBadge(item.kind) + " (" + item.kind + ")";
        if (!item.uuid.empty()) meta2 = "UUID: " + item.uuid;
        description = "Aperte A duas vezes para remover do save. "
                      "Um backup dos packs atuais é feito antes.";
        installedMark = true;
    } else {
        title = "Nada selecionado";
        description = "Use as setas para navegar pela lista.";
    }

    if (catalogEntry) {
        // Image (or placeholder) at the top of the panel.
        const int boxH = 148;
        roundedRect(innerX, cy, innerW, boxH, 12, kPanelAlt);
        SDL_Texture* tex = (g.progressActive || g.pending != Pending::None)
                               ? nullptr
                               : catalogImageTexture(*catalogEntry);
        if (tex) {
            auto dims = gfx.imageSize[catalogEntry->id];
            double scale = std::min(static_cast<double>(innerW - 16) / dims.first,
                                    static_cast<double>(boxH - 16) / dims.second);
            int dw = std::max(1, static_cast<int>(dims.first * scale));
            int dh = std::max(1, static_cast<int>(dims.second * scale));
            SDL_Rect dst{innerX + (innerW - dw) / 2, cy + (boxH - dh) / 2, dw, dh};
            SDL_RenderCopy(gfx.renderer, tex, nullptr, &dst);
        } else {
            // Placeholder: green block with the initial of the name.
            const int sq = 84;
            int sx = innerX + (innerW - sq) / 2, sy = cy + (boxH - sq) / 2;
            roundedRect(sx, sy, sq, sq, 14, kGreen);
            fillRect(sx, sy + sq - 24, sq, 24, kGreenDark);
            std::string initial = cleanUtf8(title).substr(0, 1);
            if (initial.empty()) initial = "?";
            int iw = measureText(initial, 44).first;
            drawText(initial, sx + (sq - iw) / 2, sy + 16, 44, kWhite);
        }
        cy += boxH + 14;
    }
    int titleSize = catalogEntry ? 28 : 32;
    for (const auto& line : wrapTextPx(title, titleSize, innerW, catalogEntry ? 2 : 3)) {
        drawText(line, innerX, cy, titleSize, kText);
        cy += catalogEntry ? 34 : 40;
    }
    cy += 2;
    if (!meta1.empty()) { drawText(fitText(meta1, 21, innerW), innerX, cy, 21, kMuted); cy += 30; }
    if (!meta2.empty()) { drawText(fitText(meta2, 21, innerW), innerX, cy, 21, kMuted); cy += 30; }
    if (installedMark) {
        cy += 4;
        std::string chip = "INSTALADO";
        int chipW = measureText(chip, 20).first + 32;
        roundedRect(innerX, cy, chipW, 34, 17, kGreen);
        drawText(chip, innerX + 16, cy + 5, 20, kWhite);
        cy += 48;
    }
    fillRect(innerX, cy + 4, innerW, 2, kBorder);
    cy += 20;
    int maxLines = std::max(1, (y + h - 20 - cy) / 30);
    for (const auto& line : wrapTextPx(description, 22, innerW, static_cast<size_t>(maxLines))) {
        drawText(line, innerX, cy, 22, kText);
        cy += 30;
    }
}

void drawStatusAndFooter() {
    // Status pill
    Color statusColor = statusLooksLikeError(g.status) ? kRed
                        : statusLooksLikeSuccess(g.status) ? kGreenSoft : kCyan;
    roundedRect(36, 606, kScreenW - 72, 44, 12, kPanelAlt);
    fillCircle(62, 628, 7, statusColor);
    drawText(fitText(g.status, 21, kScreenW - 72 - 64), 82, 615, 21, statusColor);

    std::string action = g.view == View::Installed ? "remover" : "instalar";
    std::string refresh = g.view == View::Catalog ? "atualizar" : "recarregar";
    std::string footer;
    if (g.updateAvailable) {
        // Shorter variant so the ZR hint fits the screen width.
        footer = "Navegar   Esq/Dir abas   A " + action + "   X " + refresh +
                 "   Y usuário   - URL   ZR atualizar p/ v" + g.updateVersion +
                 "   + sair";
    } else {
        footer = "Cima/Baixo navegar   Esq/Dir abas   L/R página   A " + action +
                 "   X " + refresh + "   Y usuário   - URL direta   + sair";
    }
    int fw = measureText(footer, 20).first;
    drawText(footer, (kScreenW - fw) / 2, 664, 20, kMuted);
}

std::string pendingDescription() {
    if (g.pending == Pending::InstallCatalog &&
        g.selection < static_cast<int>(g.catalog.size()))
        return "Instalar \"" + g.catalog[g.selection].name + "\"?";
    if (g.pending == Pending::InstallLocal &&
        g.selection < static_cast<int>(g.localFiles.size()))
        return "Instalar \"" + g.localFiles[g.selection] + "\"?";
    if (g.pending == Pending::RemoveInstalled &&
        g.selection < static_cast<int>(g.installed.size()))
        return "Remover \"" + g.installed[g.selection].name + "\"?";
    if (g.pending == Pending::UpdateApp)
        return "Atualizar o chnxLaucher para v" + g.updateVersion + "?";
    return "Confirmar?";
}

void drawConfirmOverlay() {
    fillRect(0, 0, kScreenW, kScreenH, Color{0, 0, 0, 170});
    const int w = 680, h = 280, x = (kScreenW - w) / 2, y = (kScreenH - h) / 2;
    roundedRect(x, y, w, h, 18, kBorder);
    roundedRect(x + 2, y + 2, w - 4, h - 4, 16, kPanel);
    int cy = y + 34;
    for (const auto& line : wrapTextPx(pendingDescription(), 30, w - 72, 2)) {
        int lw = measureText(line, 30).first;
        drawText(line, x + (w - lw) / 2, cy, 30, kText);
        cy += 40;
    }
    cy += 6;
    std::string warn = g.pending == Pending::UpdateApp
        ? "Baixa a nova versão do GitHub e guarda a atual como backup "
          "(chnxLaucher.bak.nro). Depois é só fechar e abrir o app de novo."
        : "Um backup dos packs atuais será feito antes de mexer no save.";
    for (const auto& line : wrapTextPx(warn, 21, w - 72, 3)) {
        int lw = measureText(line, 21).first;
        drawText(line, x + (w - lw) / 2, cy, 21, kYellow);
        cy += 30;
    }
    // Buttons
    const int btnW = 240, btnH = 54, btnY = y + h - 34 - btnH;
    roundedRect(x + w / 2 - btnW - 14, btnY, btnW, btnH, 14, kGreen);
    std::string yes = g.pending == Pending::UpdateApp ? "A  Atualizar" : "A  Confirmar";
    drawText(yes, x + w / 2 - btnW - 14 + (btnW - measureText(yes, 24).first) / 2,
             btnY + 13, 24, kWhite);
    roundedRect(x + w / 2 + 14, btnY, btnW, btnH, 14, kPanelAlt);
    std::string no = g.pending == Pending::UpdateApp ? "B  Depois" : "B  Cancelar";
    drawText(no, x + w / 2 + 14 + (btnW - measureText(no, 24).first) / 2,
             btnY + 13, 24, kText);
}

void drawProgressOverlay() {
    fillRect(0, 0, kScreenW, kScreenH, Color{0, 0, 0, 170});
    const int w = 860, h = 430, x = (kScreenW - w) / 2, y = (kScreenH - h) / 2;
    roundedRect(x, y, w, h, 18, kBorder);
    roundedRect(x + 2, y + 2, w - 4, h - 4, 16, kPanel);
    int cy = y + 32;
    for (const auto& line : wrapTextPx(g.progressTitle, 30, w - 72, 2)) {
        drawText(line, x + 36, cy, 30, kCyan);
        cy += 40;
    }
    cy += 8;
    if (g.downloadPercent >= 0) {
        const int barX = x + 36, barW = w - 72, barH = 30;
        roundedRect(barX, cy, barW, barH, 15, kPanelAlt);
        int fillW = barW * g.downloadPercent / 100;
        if (fillW > 0) roundedRect(barX, cy, std::max(fillW, 30), barH, 15, kGreen);
        std::string pct = std::to_string(g.downloadPercent) + "%   " +
                          formatBytes(g.downloadNow) + " / " + formatBytes(g.downloadTotal);
        int pw = measureText(pct, 21).first;
        drawText(pct, x + (w - pw) / 2, cy + 4, 21, kWhite);
        cy += barH + 20;
    } else if (g.downloadNow > 0) {
        drawText("Baixado: " + formatBytes(g.downloadNow), x + 36, cy, 22, kText);
        cy += 36;
    }
    for (const auto& line : g.progressLog) {
        if (cy > y + h - 44) break;
        drawText(fitText(line, 20, w - 72), x + 36, cy, 20, kMuted);
        cy += 28;
    }
}

void drawUpdateDoneOverlay() {
    fillRect(0, 0, kScreenW, kScreenH, Color{0, 0, 0, 170});
    const int w = 680, h = 280, x = (kScreenW - w) / 2, y = (kScreenH - h) / 2;
    roundedRect(x, y, w, h, 18, kBorder);
    roundedRect(x + 2, y + 2, w - 4, h - 4, 16, kPanel);
    std::string title = "Atualizado para v" + g.updateDoneVersion + "!";
    int tw = measureText(title, 32).first;
    drawText(title, x + (w - tw) / 2, y + 40, 32, kGreenSoft);
    std::string msg = "Feche o app com + e abra de novo para usar a nova versão. "
                      "A versão anterior ficou guardada em "
                      "switch/chnxLaucher/chnxLaucher.bak.nro";
    int cy = y + 102;
    for (const auto& line : wrapTextPx(msg, 21, w - 72, 3)) {
        int lw = measureText(line, 21).first;
        drawText(line, x + (w - lw) / 2, cy, 21, kText);
        cy += 30;
    }
    const int btnW = 280, btnH = 54, btnY = y + h - 34 - btnH;
    roundedRect(x + (w - btnW) / 2, btnY, btnW, btnH, 14, kGreen);
    std::string ok = "A  Entendi";
    drawText(ok, x + (w - measureText(ok, 24).first) / 2, btnY + 13, 24, kWhite);
}

void drawFrame() {
    if (!gfx.renderer) return;
    SDL_SetRenderDrawColor(gfx.renderer, kBg.r, kBg.g, kBg.b, 255);
    SDL_RenderClear(gfx.renderer);
    drawHeader();
    drawTabs();
    drawList();
    drawDetails();
    drawStatusAndFooter();
    if (g.progressActive) drawProgressOverlay();
    else if (!g.updateDoneVersion.empty()) drawUpdateDoneOverlay();
    else if (g.pending != Pending::None) drawConfirmOverlay();
    SDL_RenderPresent(gfx.renderer);
}

void switchView(int delta) {
    int v = static_cast<int>(g.view) + delta;
    if (v < 0) v = 2;
    if (v > 2) v = 0;
    g.view = static_cast<View>(v);
    g.selection = 0;
    g.pending = Pending::None;
    if (g.view == View::Local) scanLocalFiles();
    if (g.view == View::Installed || g.view == View::Catalog) refreshInstalled();
}

void cycleUser() {
    if (g.users.empty()) { setStatus("Nenhum usuário encontrado."); return; }
    int next = (g.userIndex + 1) % static_cast<int>(g.users.size());
    std::string error;
    printProgressScreen("Trocando de usuário...");
    if (mountSaveForUser(next, error)) {
        setStatus("Usuário: " + g.users[next].nickname +
                  (g.users[next].hasMinecraftSave ? " (save do Minecraft encontrado)"
                                                  : " (save não confirmado)"));
        refreshInstalled();
    } else {
        setStatus(error);
    }
    endProgressScreen();
}

void confirmAction() {
    Pending action = g.pending;
    g.pending = Pending::None;
    if (action == Pending::InstallCatalog &&
        g.selection < static_cast<int>(g.catalog.size())) {
        installCatalogEntry(g.catalog[g.selection]);
    } else if (action == Pending::InstallLocal &&
               g.selection < static_cast<int>(g.localFiles.size())) {
        installFromPackageFile(std::string(kDownloadsDir) + "/" + g.localFiles[g.selection], "");
    } else if (action == Pending::RemoveInstalled) {
        removeSelectedInstalled();
    } else if (action == Pending::UpdateApp && g.updateAvailable) {
        performUpdate();
    }
}

} // namespace

int main(int argc, char** argv) {
    // Caminho do próprio .nro (hbmenu passa em argv[0]); usado pelo
    // auto-update para substituir o arquivo certo.
    if (argc > 0 && argv[0]) {
        std::string self = argv[0];
        if (self.find(":/") != std::string::npos &&
            bedrock::endsWithLower(self, ".nro"))
            g.selfPath = self;
    }
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g.pad);

    romfsInit();
    socketInitializeDefault();
    curl_global_init(CURL_GLOBAL_DEFAULT);
    accountInitialize(AccountServiceType_Application);

    std::string gfxError;
    if (!initGraphics(gfxError)) {
        // Last-resort text screen so the failure is visible on hardware.
        consoleInit(nullptr);
        std::printf("chnxLaucher %s\n\nFalha ao iniciar a interface grafica:\n%s\n\n"
                    "Aperte + para sair.\n", kAppVersion, gfxError.c_str());
        consoleUpdate(nullptr);
        while (appletMainLoop()) {
            padUpdate(&g.pad);
            if (padGetButtonsDown(&g.pad) & HidNpadButton_Plus) break;
        }
        consoleExit(nullptr);
        accountExit();
        curl_global_cleanup();
        socketExit();
        romfsExit();
        return 1;
    }

    bedrock::makeDirs(kAppDir);
    bedrock::makeDirs(kImagesDir);
    bedrock::makeDirs(kDownloadsDir);
    bedrock::makeDirs(kBackupsDir);
    if (!bedrock::pathExists(kCatalogUrlFile)) {
        bedrock::writeFile(kCatalogUrlFile, std::string(kDefaultCatalogUrl) + "\n");
    }

    printProgressScreen("Procurando usuários e o save do Minecraft...");
    discoverUsers();
    std::string error;
    if (!ensureSaveMounted(error)) {
        setStatus(error);
    } else if (g.userIndex >= 0) {
        setStatus("Usuário: " + g.users[g.userIndex].nickname +
                  ". Escolha um add-on e aperte A.");
    }
    loadCatalogOffline();
    loadInstalledRegistry();
    scanLocalFiles();
    refreshInstalled();
    endProgressScreen();

    // Left-stick navigation with key repeat.
    int stickDir = 0;
    Uint32 stickNextMs = 0;

    while (appletMainLoop()) {
        padUpdate(&g.pad);
        u64 down = padGetButtonsDown(&g.pad);
        if (down & HidNpadButton_Plus) break;

        int total = currentListSize();
        auto moveSelection = [&](int delta) {
            g.pending = Pending::None;
            if (total > 0) g.selection = (g.selection + delta % total + total) % total;
        };
        if (down & HidNpadButton_Down) moveSelection(1);
        if (down & HidNpadButton_Up) moveSelection(-1);
        if (down & HidNpadButton_R) { // page down, clamped (no wrap)
            g.pending = Pending::None;
            if (total > 0) g.selection = std::min(g.selection + kListVisible, total - 1);
        }
        if (down & HidNpadButton_L) {
            g.pending = Pending::None;
            g.selection = std::max(g.selection - kListVisible, 0);
        }

        HidAnalogStickState stick = padGetStickPos(&g.pad, 0);
        int dir = stick.y < -16000 ? 1 : stick.y > 16000 ? -1 : 0;
        Uint32 nowMs = SDL_GetTicks();
        if (dir != stickDir) {
            stickDir = dir;
            if (dir != 0) {
                moveSelection(dir);
                stickNextMs = nowMs + 380; // initial delay, then repeat
            }
        } else if (dir != 0 && nowMs >= stickNextMs) {
            moveSelection(dir);
            stickNextMs = nowMs + 110;
        }

        if (down & HidNpadButton_Right) switchView(1);
        if (down & HidNpadButton_Left) switchView(-1);
        if (down & HidNpadButton_Y) cycleUser();
        if (down & HidNpadButton_B) {
            g.pending = Pending::None;
            g.updateDoneVersion.clear();
        }
        if ((down & HidNpadButton_ZR) && g.updateAvailable &&
            g.updateDoneVersion.empty())
            g.pending = Pending::UpdateApp;
        if (down & HidNpadButton_X) {
            g.pending = Pending::None;
            if (g.view == View::Catalog) refreshCatalogOnline();
            else if (g.view == View::Local) { scanLocalFiles(); setStatus("Lista local recarregada."); }
            else { refreshInstalled(); setStatus("Lista de instalados recarregada."); }
        }
        if (down & HidNpadButton_Minus) {
            g.pending = Pending::None;
            std::string url = promptUrl();
            if (!url.empty()) installByUrl(url);
        }
        if (down & HidNpadButton_A) {
            if (!g.updateDoneVersion.empty()) {
                g.updateDoneVersion.clear();
            } else if (g.pending != Pending::None) {
                confirmAction();
            } else if (total > 0 && g.selection < total) {
                if (g.view == View::Catalog) g.pending = Pending::InstallCatalog;
                else if (g.view == View::Local) g.pending = Pending::InstallLocal;
                else g.pending = Pending::RemoveInstalled;
            }
        }
        drawFrame();
        // Checagem de atualização uma vez, depois do primeiro frame já
        // desenhado; timeout de 5s e falha silenciosa.
        if (!g.updateCheckDone) checkForUpdate();
    }

    if (g.saveMounted) {
        fsdevCommitDevice("save");
        fsdevUnmountDevice("save");
    }
    exitGraphics();
    accountExit();
    curl_global_cleanup();
    socketExit();
    romfsExit();
    return 0;
}
