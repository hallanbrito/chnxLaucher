#pragma once
#include <functional>
#include <string>
#include <vector>

namespace bedrock {

struct InstalledItem {
    std::string kind;     // "behavior", "resource", "skin" or "world"
    std::string name;     // display name from manifest / levelname.txt
    std::string uuid;     // packs only; empty for worlds
    std::string destPath; // folder inside com.mojang
};

struct CatalogEntry {
    std::string id;
    std::string name;
    std::string author;
    std::string version;
    std::string description;
    std::string minecraftVersion;
    std::string url;
    std::string fileName;
    std::string sha256; // optional, lowercase hex
    std::string image;  // optional https URL of the add-on image
};

using LogFn = std::function<void(const std::string&)>;

// Installs a .mcpack/.mcaddon/.mcworld/.mctemplate/.zip package into a
// com.mojang directory (e.g. "save:/games/com.mojang"). stagingDir must be
// writable scratch space (on SD). Nothing is written to the target until
// the package has been extracted and validated.
bool installPackage(const std::string& packagePath,
                    const std::string& comMojangRoot,
                    const std::string& stagingDir,
                    std::vector<InstalledItem>& installed,
                    std::string& error,
                    const LogFn& log = nullptr);

// Lists packs/worlds already present in a com.mojang directory.
std::vector<InstalledItem> listInstalled(const std::string& comMojangRoot);

// Removes one installed item. Refuses paths outside comMojangRoot.
bool removeInstalled(const std::string& comMojangRoot, const InstalledItem& item, std::string& error);

bool parseCatalog(const std::string& jsonText, std::vector<CatalogEntry>& entries, std::string& error);
bool isSupportedPackageName(const std::string& fileName);

} // namespace bedrock
