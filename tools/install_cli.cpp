// Ferramenta de PC para testar o nucleo do chnxLaucher sem o console.
// Uso:
//   install_cli <pacote.mcaddon> <pasta-com.mojang> [pasta-staging]
//   install_cli --list <pasta-com.mojang>
//   install_cli --catalog <catalog.json>
//   install_cli --sha256 <arquivo>
#include <cstdio>
#include <string>
#include <vector>

#include "../source/fsutil.hpp"
#include "../source/installer.hpp"
#include "../source/sha256.hpp"

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[1]) == "--list") {
        for (const auto& item : bedrock::listInstalled(argv[2]))
            std::printf("%s\t%s\t%s\t%s\n", item.kind.c_str(), item.name.c_str(),
                        item.uuid.c_str(), item.destPath.c_str());
        return 0;
    }
    if (argc >= 3 && std::string(argv[1]) == "--catalog") {
        std::string text, error;
        if (!bedrock::readFile(argv[2], text)) { std::fprintf(stderr, "nao foi possivel ler %s\n", argv[2]); return 1; }
        std::vector<bedrock::CatalogEntry> entries;
        if (!bedrock::parseCatalog(text, entries, error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
        for (const auto& e : entries)
            std::printf("%s\t%s\t%s\n", e.name.c_str(), e.fileName.c_str(), e.url.c_str());
        return 0;
    }
    if (argc >= 3 && std::string(argv[1]) == "--sha256") {
        bool ok = false;
        std::string hex = bedrock::sha256FileHex(argv[2], ok);
        if (!ok) { std::fprintf(stderr, "nao foi possivel ler %s\n", argv[2]); return 1; }
        std::printf("%s\n", hex.c_str());
        return 0;
    }
    if (argc < 3) {
        std::fprintf(stderr,
                     "uso: %s <pacote> <pasta-com.mojang> [staging]\n"
                     "     %s --list <pasta-com.mojang>\n"
                     "     %s --catalog <catalog.json>\n"
                     "     %s --sha256 <arquivo>\n",
                     argv[0], argv[0], argv[0], argv[0]);
        return 2;
    }
    std::string staging = argc >= 4 ? argv[3] : "staging-tmp";
    std::vector<bedrock::InstalledItem> installed;
    std::string error;
    bool ok = bedrock::installPackage(argv[1], argv[2], staging, installed, error,
                                      [](const std::string& line) { std::printf("%s\n", line.c_str()); });
    if (!ok) {
        std::fprintf(stderr, "ERRO: %s\n", error.c_str());
        return 1;
    }
    for (const auto& item : installed)
        std::printf("INSTALADO %s %s -> %s\n", item.kind.c_str(), item.name.c_str(), item.destPath.c_str());
    return 0;
}
