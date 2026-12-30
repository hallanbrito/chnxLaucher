#include "installer.hpp"
#include "fsutil.hpp"
#include "json_min.hpp"
#include "zip_extract.hpp"

#include <algorithm>
#include <cstdio>

namespace bedrock {
namespace {

struct PackInfo {
    std::string sourceDir;
    std::string kind; // behavior/resource/skin
    std::string name;
    std::string uuid;
};
struct WorldInfo {
    std::string sourceDir;
    std::string name;
};

bool looksLikeTranslationKey(const std::string& s) {
    // e.g. "pack.name", "pack.description" with no spaces.
    return s.find(' ') == std::string::npos && s.find('.') != std::string::npos &&
           s.rfind("pack.", 0) == 0;
}

bool parseManifest(const std::string& manifestPath, PackInfo& pack, std::string& error) {
    std::string text;
    if (!readFile(manifestPath, text)) { error = "nao foi possivel ler manifest.json"; return false; }
    jsonmin::Value root;
    std::string parseError;
    if (!jsonmin::parse(jsonmin::stripComments(text), root, parseError)) {
        error = "manifest.json invalido: " + parseError;
        return false;
    }
    const jsonmin::Value* header = root.find("header");
    if (header) {
        pack.name = header->getString("name");
        pack.uuid = header->getString("uuid");
    }
    bool hasData = false, hasScript = false, hasResources = false, hasSkin = false;
    const jsonmin::Value* modules = root.find("modules");
    if (modules && modules->isArray()) {
        for (const auto& m : modules->array) {
            std::string type = toLower(m.getString("type"));
            if (type == "data") hasData = true;
            else if (type == "script") hasScript = true;
            else if (type == "resources") hasResources = true;
            else if (type == "skin_pack") hasSkin = true;
        }
    }
    if (hasData || hasScript) pack.kind = "behavior";
    else if (hasResources) pack.kind = "resource";
    else if (hasSkin) pack.kind = "skin";
    else { error = "manifest.json sem modulo data/resources reconhecido"; return false; }
    return true;
}

struct Collector {
    std::string stagingDir;
    int nestedCount = 0;
    std::vector<PackInfo> packs;
    std::vector<WorldInfo> worlds;
    LogFn log;

    bool walk(const std::string& dir, int depth, std::string& error) {
        if (depth > 6) { error = "pacote aninhado demais"; return false; }
        // Worlds/templates have level.dat at the root; templates also carry a
        // world_template manifest.json, so check for the world first.
        if (!pathExists(joinPath(dir, "level.dat"))) {
        std::string manifest = joinPath(dir, "manifest.json");
        if (pathExists(manifest)) {
            PackInfo pack;
            pack.sourceDir = dir;
            if (!parseManifest(manifest, pack, error)) return false;
            if (pack.name.empty() || looksLikeTranslationKey(pack.name))
                pack.name = baseName(dir);
            packs.push_back(pack);
            return true; // do not descend into a pack
        }
        }
        if (pathExists(joinPath(dir, "level.dat"))) {
            WorldInfo world;
            world.sourceDir = dir;
            std::string levelName;
            if (readFile(joinPath(dir, "levelname.txt"), levelName)) {
                while (!levelName.empty() && (levelName.back() == '\n' || levelName.back() == '\r' ||
                       levelName.back() == ' ' || levelName.back() == '\t'))
                    levelName.pop_back();
                world.name = levelName;
            }
            if (world.name.empty()) world.name = baseName(dir);
            worlds.push_back(world);
            return true; // packs inside a world stay inside the world
        }
        for (const auto& name : listDir(dir)) {
            std::string child = joinPath(dir, name);
            if (isDirectory(child)) {
                if (!walk(child, depth + 1, error)) return false;
            } else if (endsWithLower(name, ".mcpack") || endsWithLower(name, ".mcaddon") ||
                       endsWithLower(name, ".mcworld") || endsWithLower(name, ".mctemplate")) {
                std::string nestedDir = joinPath(stagingDir, "nested" + std::to_string(nestedCount++));
                if (log) log("Extraindo pacote interno " + name + "...");
                if (!extractZip(child, nestedDir, error)) {
                    error = "falha ao extrair " + name + ": " + error;
                    return false;
                }
                if (!walk(nestedDir, depth + 1, error)) return false;
            }
        }
        return true;
    }
};

std::string parentDirForKind(const std::string& root, const std::string& kind) {
    if (kind == "behavior") return joinPath(root, "behavior_packs");
    if (kind == "resource") return joinPath(root, "resource_packs");
    if (kind == "skin") return joinPath(root, "skin_packs");
    return joinPath(root, "minecraftWorlds");
}

// Finds an already-installed pack folder with the same UUID (for updates).
std::string findPackByUuid(const std::string& parentDir, const std::string& uuid) {
    if (uuid.empty()) return "";
    for (const auto& name : listDir(parentDir)) {
        std::string dir = joinPath(parentDir, name);
        if (!isDirectory(dir)) continue;
        std::string text;
        if (!readFile(joinPath(dir, "manifest.json"), text)) continue;
        jsonmin::Value root;
        std::string err;
        if (!jsonmin::parse(jsonmin::stripComments(text), root, err)) continue;
        const jsonmin::Value* header = root.find("header");
        if (header && toLower(header->getString("uuid")) == toLower(uuid)) return dir;
    }
    return "";
}

std::string uniqueDest(const std::string& parentDir, const std::string& wanted) {
    std::string candidate = joinPath(parentDir, wanted);
    if (!pathExists(candidate)) return candidate;
    for (int i = 2; i < 1000; i++) {
        candidate = joinPath(parentDir, wanted + " (" + std::to_string(i) + ")");
        if (!pathExists(candidate)) return candidate;
    }
    return candidate;
}

bool installPack(const PackInfo& pack, const std::string& root,
                 InstalledItem& item, std::string& error, const LogFn& log) {
    std::string parent = parentDirForKind(root, pack.kind);
    if (!makeDirs(parent)) { error = "nao foi possivel criar " + parent; return false; }

    std::string wanted = sanitizeName(pack.name, pack.uuid.size() >= 8 ? pack.uuid.substr(0, 8) : "pack");
    std::string existingSameUuid = findPackByUuid(parent, pack.uuid);
    std::string dest;
    if (!existingSameUuid.empty()) {
        dest = existingSameUuid; // update in place (same folder)
        if (log) log("Atualizando " + pack.name + " (mesmo UUID ja instalado)...");
    } else {
        dest = uniqueDest(parent, wanted);
    }

    // Copy to a temp folder in the same parent, then swap, so a failed
    // copy never destroys the previously installed version.
    std::string tempDest = dest + ".tmp-install";
    removeTree(tempDest);
    if (!copyTree(pack.sourceDir, tempDest, error)) {
        removeTree(tempDest);
        return false;
    }
    if (pathExists(dest)) {
        if (!removeTree(dest)) {
            removeTree(tempDest);
            error = "nao foi possivel substituir a versao anterior de " + pack.name;
            return false;
        }
    }
    if (std::rename(tempDest.c_str(), dest.c_str()) != 0) {
        // Some filesystems dislike rename; fall back to copy.
        if (!copyTree(tempDest, dest, error)) { removeTree(tempDest); return false; }
        removeTree(tempDest);
    }
    item.kind = pack.kind;
    item.name = pack.name;
    item.uuid = pack.uuid;
    item.destPath = dest;
    return true;
}

bool installWorld(const WorldInfo& world, const std::string& root,
                  InstalledItem& item, std::string& error) {
    std::string parent = parentDirForKind(root, "world");
    if (!makeDirs(parent)) { error = "nao foi possivel criar " + parent; return false; }
    // Never overwrite an existing world.
    std::string dest = uniqueDest(parent, sanitizeName(world.name, "Mundo importado"));
    std::string tempDest = dest + ".tmp-install";
    removeTree(tempDest);
    if (!copyTree(world.sourceDir, tempDest, error)) { removeTree(tempDest); return false; }
    if (std::rename(tempDest.c_str(), dest.c_str()) != 0) {
        if (!copyTree(tempDest, dest, error)) { removeTree(tempDest); return false; }
        removeTree(tempDest);
    }
    item.kind = "world";
    item.name = world.name;
    item.uuid = "";
    item.destPath = dest;
    return true;
}

} // namespace

bool isSupportedPackageName(const std::string& fileName) {
    return endsWithLower(fileName, ".mcpack") || endsWithLower(fileName, ".mcaddon") ||
           endsWithLower(fileName, ".mcworld") || endsWithLower(fileName, ".mctemplate") ||
           endsWithLower(fileName, ".zip");
}

bool installPackage(const std::string& packagePath,
                    const std::string& comMojangRoot,
                    const std::string& stagingDir,
                    std::vector<InstalledItem>& installed,
                    std::string& error,
                    const LogFn& log) {
    installed.clear();
    if (!pathExists(packagePath)) { error = "pacote nao encontrado: " + packagePath; return false; }
    if (!isSupportedPackageName(packagePath)) {
        error = "formato nao suportado (use .mcpack, .mcaddon, .mcworld ou .zip): " + baseName(packagePath);
        return false;
    }
    removeTree(stagingDir);
    if (!makeDirs(stagingDir)) { error = "nao foi possivel criar pasta temporaria " + stagingDir; return false; }

    std::string extractDir = joinPath(stagingDir, "pkg");
    if (log) log("Extraindo " + baseName(packagePath) + "...");
    if (!extractZip(packagePath, extractDir, error)) return false;

    Collector collector;
    collector.stagingDir = stagingDir;
    collector.log = log;
    if (!collector.walk(extractDir, 0, error)) return false;

    if (collector.packs.empty() && collector.worlds.empty()) {
        error = "nenhum pack (manifest.json) ou mundo (level.dat) encontrado no pacote";
        return false;
    }
    if (!makeDirs(comMojangRoot)) {
        error = "nao foi possivel acessar " + comMojangRoot;
        return false;
    }

    std::vector<InstalledItem> done;
    for (const auto& pack : collector.packs) {
        if (log) log("Instalando " + std::string(pack.kind == "behavior" ? "behavior pack " :
                    pack.kind == "resource" ? "resource pack " : "skin pack ") + pack.name + "...");
        InstalledItem item;
        if (!installPack(pack, comMojangRoot, item, error, log)) {
            // Roll back items installed by this run.
            for (const auto& d : done) removeTree(d.destPath);
            return false;
        }
        done.push_back(item);
    }
    for (const auto& world : collector.worlds) {
        if (log) log("Instalando mundo " + world.name + "...");
        InstalledItem item;
        if (!installWorld(world, comMojangRoot, item, error)) {
            for (const auto& d : done) removeTree(d.destPath);
            return false;
        }
        done.push_back(item);
    }
    installed = done;
    removeTree(stagingDir);
    return true;
}

std::vector<InstalledItem> listInstalled(const std::string& comMojangRoot) {
    std::vector<InstalledItem> items;
    const char* kinds[] = {"behavior", "resource", "skin"};
    for (const char* kind : kinds) {
        std::string parent = parentDirForKind(comMojangRoot, kind);
        for (const auto& name : listDir(parent)) {
            std::string dir = joinPath(parent, name);
            if (!isDirectory(dir)) continue;
            if (endsWithLower(name, ".tmp-install")) continue;
            InstalledItem item;
            item.kind = kind;
            item.name = name;
            item.destPath = dir;
            std::string text;
            if (readFile(joinPath(dir, "manifest.json"), text)) {
                jsonmin::Value root;
                std::string err;
                if (jsonmin::parse(jsonmin::stripComments(text), root, err)) {
                    const jsonmin::Value* header = root.find("header");
                    if (header) {
                        std::string manifestName = header->getString("name");
                        if (!manifestName.empty() && !looksLikeTranslationKey(manifestName))
                            item.name = manifestName;
                        item.uuid = header->getString("uuid");
                    }
                }
            }
            items.push_back(item);
        }
    }
    std::string worldsDir = parentDirForKind(comMojangRoot, "world");
    for (const auto& name : listDir(worldsDir)) {
        std::string dir = joinPath(worldsDir, name);
        if (!isDirectory(dir) || endsWithLower(name, ".tmp-install")) continue;
        InstalledItem item;
        item.kind = "world";
        item.name = name;
        item.destPath = dir;
        std::string levelName;
        if (readFile(joinPath(dir, "levelname.txt"), levelName)) {
            while (!levelName.empty() && (levelName.back() == '\n' || levelName.back() == '\r'))
                levelName.pop_back();
            if (!levelName.empty()) item.name = levelName;
        }
        items.push_back(item);
    }
    return items;
}

bool removeInstalled(const std::string& comMojangRoot, const InstalledItem& item, std::string& error) {
    std::string root = comMojangRoot;
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    if (item.destPath.rfind(root + "/", 0) != 0) {
        error = "recusando remover caminho fora do save: " + item.destPath;
        return false;
    }
    // Only allow direct children of the known pack/world folders.
    std::string rel = item.destPath.substr(root.size() + 1);
    size_t firstSlash = rel.find('/');
    if (firstSlash == std::string::npos || rel.find('/', firstSlash + 1) != std::string::npos) {
        error = "caminho inesperado, remocao recusada: " + item.destPath;
        return false;
    }
    std::string parentName = rel.substr(0, firstSlash);
    if (parentName != "behavior_packs" && parentName != "resource_packs" &&
        parentName != "skin_packs" && parentName != "minecraftWorlds") {
        error = "pasta nao gerenciada pelo app: " + parentName;
        return false;
    }
    if (!removeTree(item.destPath)) {
        error = "falha ao remover " + item.destPath;
        return false;
    }
    return true;
}

bool parseCatalog(const std::string& jsonText, std::vector<CatalogEntry>& entries, std::string& error) {
    entries.clear();
    jsonmin::Value root;
    if (!jsonmin::parse(jsonText, root, error)) {
        error = "catalogo JSON invalido: " + error;
        return false;
    }
    const jsonmin::Value* list = nullptr;
    if (root.isArray()) list = &root;
    else if (root.isObject()) list = root.find("addons");
    if (!list || !list->isArray()) {
        error = "catalogo deve ser um array ou um objeto com a chave \"addons\"";
        return false;
    }
    for (const auto& node : list->array) {
        if (!node.isObject()) continue;
        CatalogEntry e;
        e.id = node.getString("id");
        e.name = node.getString("name");
        e.author = node.getString("author");
        e.version = node.getString("version");
        e.description = node.getString("description");
        e.minecraftVersion = node.getString("minecraft_version");
        if (e.minecraftVersion.empty()) e.minecraftVersion = node.getString("minecraftVersion");
        e.url = node.getString("url");
        e.fileName = node.getString("file_name");
        if (e.fileName.empty()) e.fileName = node.getString("fileName");
        e.sha256 = toLower(node.getString("sha256"));
        e.image = node.getString("image");
        if (e.image.rfind("https://", 0) != 0) e.image.clear();
        if (e.name.empty() || e.url.empty()) continue;
        if (e.url.rfind("https://", 0) != 0 && e.url.rfind("http://", 0) != 0) continue;
        if (e.fileName.empty()) {
            std::string path = e.url;
            size_t q = path.find_first_of("?#");
            if (q != std::string::npos) path = path.substr(0, q);
            e.fileName = baseName(path);
        }
        // URL-decode the simplest cases in file names.
        std::string decoded;
        for (size_t i = 0; i < e.fileName.size(); i++) {
            if (e.fileName[i] == '%' && i + 2 < e.fileName.size()) {
                auto hex = [](char c) -> int {
                    if (c >= '0' && c <= '9') return c - '0';
                    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                    return -1;
                };
                int hi = hex(e.fileName[i + 1]), lo = hex(e.fileName[i + 2]);
                if (hi >= 0 && lo >= 0) { decoded += static_cast<char>(hi * 16 + lo); i += 2; continue; }
            }
            decoded += e.fileName[i];
        }
        e.fileName = sanitizeName(decoded, "addon.mcaddon");
        if (!isSupportedPackageName(e.fileName)) continue;
        if (e.id.empty()) e.id = e.fileName;
        entries.push_back(e);
    }
    if (entries.empty()) {
        error = "nenhum add-on valido no catalogo";
        return false;
    }
    return true;
}

} // namespace bedrock
