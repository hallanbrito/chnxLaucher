// chnxLaucher - MVP homebrew para baixar e instalar add-ons do
// Minecraft Bedrock no Nintendo Switch com Atmosphère.
//
// Fluxo: catalogo JSON (online) ou arquivos locais no SD ->
// download para sdmc:/switch/chnxLaucher/downloads/ ->
// backup dos packs atuais -> instalacao dentro do save do Minecraft
// (games/com.mojang) -> commit do save. Depois e so ativar o pack
// nas configuracoes do mundo dentro do jogo.

#include <switch.h>
#include <curl/curl.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "fsutil.hpp"
#include "installer.hpp"
#include "sha256.hpp"

namespace {

constexpr u64 kMinecraftTitleId = 0x0100D71004694000ULL;
const char* kAppDir = "sdmc:/switch/chnxLaucher";
const char* kDownloadsDir = "sdmc:/switch/chnxLaucher/downloads";
const char* kStagingDir = "sdmc:/switch/chnxLaucher/staging";
const char* kBackupsDir = "sdmc:/switch/chnxLaucher/backups";
const char* kCatalogCache = "sdmc:/switch/chnxLaucher/catalog.json";
const char* kCatalogUrlFile = "sdmc:/switch/chnxLaucher/catalog_url.txt";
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
enum class Pending { None, InstallCatalog, InstallLocal, RemoveInstalled };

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
    int selection = 0;

    Pending pending = Pending::None;
    std::string status = "Pronto.";
    std::vector<std::string> logLines;
};

App g;

std::string truncateLine(const std::string& s, size_t maxLen = 78) {
    // Keep the text console happy: printable ASCII only.
    std::string out;
    for (unsigned char c : s) {
        if (c >= 0x20 && c < 0x7F) out += static_cast<char>(c);
        else if (c >= 0x80) out += '?';
    }
    if (out.size() > maxLen) out = out.substr(0, maxLen - 3) + "...";
    return out;
}

void setStatus(const std::string& s) {
    g.status = s;
    g.logLines.push_back(s);
    if (g.logLines.size() > 6) g.logLines.erase(g.logLines.begin());
}

void printProgressScreen(const std::string& title) {
    consoleClear();
    std::printf("chnxLaucher\n");
    std::printf("==================================================\n\n");
    std::printf("%s\n\n", truncateLine(title).c_str());
    consoleUpdate(nullptr);
}

void logToScreen(const std::string& line) {
    std::printf("%s\n", truncateLine(line).c_str());
    consoleUpdate(nullptr);
}

// ---------------------------------------------------------------- users/save

bool mountSaveForUser(int index, std::string& error) {
    if (g.saveMounted) {
        fsdevCommitDevice("save");
        fsdevUnmountDevice("save");
        g.saveMounted = false;
    }
    if (index < 0 || index >= static_cast<int>(g.users.size())) {
        error = "nenhum usuario selecionado";
        return false;
    }
    Result rc = fsdevMountSaveData("save", kMinecraftTitleId, g.users[index].uid);
    if (R_FAILED(rc)) {
        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "nao foi possivel abrir o save do Minecraft (erro 0x%x). "
                      "Abra o hbmenu segurando R ao iniciar um jogo (title takeover) "
                      "e confirme que o Minecraft ja foi aberto neste usuario.",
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
        info.nickname = "Usuario " + std::to_string(i + 1);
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
        error = "nenhum usuario encontrado no console";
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
            error = "backup falhou, instalacao cancelada: " + error;
            return false;
        }
    }
    if (!bedrock::makeDirs(dest)) {
        error = "backup falhou: nao foi possivel criar " + dest;
        return false;
    }
    bedrock::writeFile(dest + "/LEIA-ME.txt",
                       "Backup automatico do chnxLaucher antes de modificar os packs.\n"
                       "Para restaurar, copie as pastas de volta para games/com.mojang\n"
                       "dentro do save do Minecraft (ex.: com o JKSV/Checkpoint).\n");
    g.backupDoneThisSession = true;
    g.backupPath = dest;
    logToScreen("Backup concluido.");
    return true;
}

// ------------------------------------------------------------------ download

struct DownloadCtx {
    FILE* file = nullptr;
    std::string* memory = nullptr;
    uint64_t downloaded = 0;
    uint64_t lastShown = 0;
};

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
    if (ctx->file && ctx->downloaded - ctx->lastShown >= 512 * 1024) {
        ctx->lastShown = ctx->downloaded;
        std::printf("\rBaixado: %llu KiB   ",
                    static_cast<unsigned long long>(ctx->downloaded / 1024));
        consoleUpdate(nullptr);
    }
    return bytes;
}

bool downloadToFile(const std::string& url, const std::string& destPath, std::string& error) {
    std::string partPath = destPath + ".part";
    bedrock::removeTree(partPath);
    FILE* f = std::fopen(partPath.c_str(), "wb");
    if (!f) { error = "nao foi possivel criar " + partPath; return false; }

    CURL* curl = curl_easy_init();
    if (!curl) { std::fclose(f); error = "falha ao iniciar o download"; return false; }
    DownloadCtx ctx;
    ctx.file = f;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToFile);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "chnxLaucher/0.1.0 (Nintendo Switch homebrew)");
    curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/cacert.pem");
    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);
    std::fflush(f);
    std::fclose(f);
    std::printf("\n");
    if (res != CURLE_OK) {
        bedrock::removeTree(partPath);
        error = std::string("download falhou: ") + curl_easy_strerror(res) +
                (httpCode ? " (HTTP " + std::to_string(httpCode) + ")" : "");
        return false;
    }
    bedrock::removeTree(destPath);
    if (std::rename(partPath.c_str(), destPath.c_str()) != 0) {
        error = "nao foi possivel finalizar o arquivo baixado";
        return false;
    }
    return true;
}

bool downloadToString(const std::string& url, std::string& out, std::string& error) {
    CURL* curl = curl_easy_init();
    if (!curl) { error = "falha ao iniciar o download"; return false; }
    DownloadCtx ctx;
    ctx.memory = &out;
    out.clear();
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToFile);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "chnxLaucher/0.1.0 (Nintendo Switch homebrew)");
    curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/cacert.pem");
    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if (res != CURLE_OK) {
        error = std::string("download falhou: ") + curl_easy_strerror(res);
        return false;
    }
    return true;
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
        setStatus("Catalogo carregado do cache local (" + std::to_string(entries.size()) +
                  " itens). X atualiza online.");
        return;
    }
    if (bedrock::readFile("romfs:/catalog.json", text) &&
        bedrock::parseCatalog(text, entries, error)) {
        g.catalog = entries;
        setStatus("Catalogo embutido carregado. X atualiza online.");
        return;
    }
    g.catalog.clear();
    setStatus("Sem catalogo. Aperte X para baixar ou use a aba Locais.");
}

void refreshCatalogOnline() {
    printProgressScreen("Atualizando catalogo...");
    std::string url = catalogUrl();
    logToScreen(url);
    std::string text, error;
    if (!downloadToString(url, text, error)) {
        setStatus("Falha ao atualizar catalogo: " + error);
        return;
    }
    std::vector<CatalogEntry> entries;
    if (!bedrock::parseCatalog(text, entries, error)) {
        setStatus("Catalogo online invalido: " + error);
        return;
    }
    bedrock::writeFile(kCatalogCache, text);
    g.catalog = entries;
    g.selection = 0;
    setStatus("Catalogo atualizado: " + std::to_string(entries.size()) + " add-ons.");
}

void scanLocalFiles() {
    g.localFiles.clear();
    for (const auto& name : bedrock::listDir(kDownloadsDir)) {
        if (bedrock::isSupportedPackageName(name) &&
            !bedrock::isDirectory(std::string(kDownloadsDir) + "/" + name))
            g.localFiles.push_back(name);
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
    if (!expectedSha256.empty()) {
        bool ok = false;
        std::string actual = bedrock::sha256FileHex(packagePath, ok);
        if (!ok || bedrock::toLower(actual) != bedrock::toLower(expectedSha256)) {
            setStatus("SHA-256 nao confere. Instalacao cancelada por seguranca.");
            return false;
        }
        logToScreen("SHA-256 conferido.");
    }
    if (!ensureSaveMounted(error)) { setStatus(error); return false; }
    if (!bedrock::pathExists(kComMojang)) {
        // First run: create the structure Minecraft expects.
        bedrock::makeDirs(kComMojang);
    }
    if (!ensureBackup(error)) { setStatus(error); return false; }

    std::vector<InstalledItem> installed;
    bool ok = bedrock::installPackage(packagePath, kComMojang, kStagingDir, installed, error,
                                      [](const std::string& line) { logToScreen(line); });
    if (!ok) {
        setStatus("Instalacao falhou: " + error);
        return false;
    }
    if (!commitSave(error)) {
        setStatus("Instalado, mas " + error);
        return false;
    }
    std::string names;
    for (size_t i = 0; i < installed.size(); i++) {
        if (i) names += ", ";
        names += installed[i].name + " (" + installed[i].kind + ")";
    }
    setStatus("Instalado: " + names +
              ". Abra o Minecraft e ative o pack nas configuracoes do mundo.");
    refreshInstalled();
    return true;
}

void installCatalogEntry(const CatalogEntry& entry) {
    printProgressScreen("Baixando " + entry.name);
    logToScreen(entry.url);
    bedrock::makeDirs(kDownloadsDir);
    std::string dest = std::string(kDownloadsDir) + "/" + entry.fileName;
    std::string error;
    if (!downloadToFile(entry.url, dest, error)) {
        setStatus(error);
        return;
    }
    logToScreen("Download concluido: " + entry.fileName);
    installFromPackageFile(dest, entry.sha256);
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
    if (!ensureSaveMounted(error)) { setStatus(error); return; }
    if (!ensureBackup(error)) { setStatus(error); return; }
    if (!bedrock::removeInstalled(kComMojang, item, error)) {
        setStatus("Remocao falhou: " + error);
        return;
    }
    if (!commitSave(error)) { setStatus("Removido, mas " + error); return; }
    setStatus("Removido: " + item.name);
    refreshInstalled();
    if (g.selection >= static_cast<int>(g.installed.size()))
        g.selection = g.installed.empty() ? 0 : static_cast<int>(g.installed.size()) - 1;
}

std::string promptUrl() {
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

void draw() {
    consoleClear();
    std::printf("chnxLaucher 0.1.0 - add-ons do Minecraft Bedrock\n");
    std::string userLine = "Usuario: ";
    if (g.userIndex >= 0 && g.userIndex < static_cast<int>(g.users.size()))
        userLine += g.users[g.userIndex].nickname;
    else if (!g.users.empty())
        userLine += g.users[0].nickname + " (nao montado)";
    else
        userLine += "nenhum";
    userLine += "   [Y] trocar usuario   [+] sair";
    std::printf("%s\n", truncateLine(userLine).c_str());
    std::printf("[< >] abas: %s | %s | %s\n",
                g.view == View::Catalog ? "*Catalogo*" : "Catalogo",
                g.view == View::Local ? "*Locais*" : "Locais",
                g.view == View::Installed ? "*Instalados*" : "Instalados");
    std::printf("==================================================\n");

    const int pageSize = 14;
    int total = currentListSize();
    int start = 0;
    if (g.selection >= pageSize) start = g.selection - pageSize + 1;
    if (total == 0) {
        if (g.view == View::Catalog)
            std::printf("(catalogo vazio - aperte X para atualizar online)\n");
        else if (g.view == View::Local)
            std::printf("(nenhum arquivo em sdmc:/switch/chnxLaucher/downloads/)\n");
        else
            std::printf("(nenhum pack/mundo encontrado no save)\n");
    }
    for (int i = start; i < total && i < start + pageSize; i++) {
        std::string line;
        if (g.view == View::Catalog) {
            const auto& e = g.catalog[i];
            line = e.name;
            if (!e.version.empty()) line += " v" + e.version;
            if (!e.minecraftVersion.empty()) line += "  [MC " + e.minecraftVersion + "]";
            if (!e.author.empty()) line += "  por " + e.author;
        } else if (g.view == View::Local) {
            line = g.localFiles[i];
        } else {
            const auto& item = g.installed[i];
            line = "[" + item.kind + "] " + item.name;
        }
        std::printf("%s %s\n", i == g.selection ? ">" : " ", truncateLine(line, 76).c_str());
    }

    std::printf("==================================================\n");
    if (g.view == View::Catalog && g.selection < static_cast<int>(g.catalog.size())) {
        const auto& e = g.catalog[g.selection];
        if (!e.description.empty())
            std::printf("%s\n", truncateLine(e.description).c_str());
    }
    if (g.pending != Pending::None) {
        std::printf("CONFIRMAR? Aperte [A] de novo para continuar ou [B] para cancelar.\n");
        std::printf("Um backup dos packs atuais sera feito antes de mexer no save.\n");
    } else {
        std::printf("[A] %s   [X] %s   [-] baixar por URL\n",
                    g.view == View::Installed ? "remover" : "baixar e instalar",
                    g.view == View::Catalog ? "atualizar catalogo" : "recarregar lista");
    }
    std::printf("\n%s\n", truncateLine(g.status).c_str());
    consoleUpdate(nullptr);
}

void switchView(int delta) {
    int v = static_cast<int>(g.view) + delta;
    if (v < 0) v = 2;
    if (v > 2) v = 0;
    g.view = static_cast<View>(v);
    g.selection = 0;
    g.pending = Pending::None;
    if (g.view == View::Local) scanLocalFiles();
    if (g.view == View::Installed) refreshInstalled();
}

void cycleUser() {
    if (g.users.empty()) { setStatus("Nenhum usuario encontrado."); return; }
    int next = (g.userIndex + 1) % static_cast<int>(g.users.size());
    std::string error;
    printProgressScreen("Trocando de usuario...");
    if (mountSaveForUser(next, error)) {
        setStatus("Usuario: " + g.users[next].nickname +
                  (g.users[next].hasMinecraftSave ? " (save do Minecraft encontrado)"
                                                  : " (save nao confirmado)"));
        if (g.view == View::Installed) refreshInstalled();
    } else {
        setStatus(error);
    }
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
    }
}

} // namespace

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    consoleInit(nullptr);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g.pad);

    romfsInit();
    socketInitializeDefault();
    curl_global_init(CURL_GLOBAL_DEFAULT);
    accountInitialize(AccountServiceType_Application);

    bedrock::makeDirs(kAppDir);
    bedrock::makeDirs(kDownloadsDir);
    bedrock::makeDirs(kBackupsDir);
    if (!bedrock::pathExists(kCatalogUrlFile)) {
        bedrock::writeFile(kCatalogUrlFile, std::string(kDefaultCatalogUrl) + "\n");
    }

    printProgressScreen("Procurando usuarios e o save do Minecraft...");
    discoverUsers();
    std::string error;
    if (!ensureSaveMounted(error)) {
        setStatus(error);
    } else if (g.userIndex >= 0) {
        setStatus("Usuario: " + g.users[g.userIndex].nickname +
                  ". Escolha um add-on e aperte A.");
    }
    loadCatalogOffline();
    scanLocalFiles();

    while (appletMainLoop()) {
        padUpdate(&g.pad);
        u64 down = padGetButtonsDown(&g.pad);
        if (down & HidNpadButton_Plus) break;

        int total = currentListSize();
        if (down & HidNpadButton_Down) {
            g.pending = Pending::None;
            if (total > 0) g.selection = (g.selection + 1) % total;
        }
        if (down & HidNpadButton_Up) {
            g.pending = Pending::None;
            if (total > 0) g.selection = (g.selection - 1 + total) % total;
        }
        if (down & HidNpadButton_Right) switchView(1);
        if (down & HidNpadButton_Left) switchView(-1);
        if (down & HidNpadButton_Y) cycleUser();
        if (down & HidNpadButton_B) g.pending = Pending::None;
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
            if (g.pending != Pending::None) {
                confirmAction();
            } else if (total > 0 && g.selection < total) {
                if (g.view == View::Catalog) g.pending = Pending::InstallCatalog;
                else if (g.view == View::Local) g.pending = Pending::InstallLocal;
                else g.pending = Pending::RemoveInstalled;
            }
        }
        draw();
    }

    if (g.saveMounted) {
        fsdevCommitDevice("save");
        fsdevUnmountDevice("save");
    }
    accountExit();
    curl_global_cleanup();
    socketExit();
    romfsExit();
    consoleExit(nullptr);
    return 0;
}
