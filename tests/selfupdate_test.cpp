// Teste no PC da substituição do .nro no auto-update
// (source/selfupdate.hpp), com falhas injetadas via Hooks para
// exercitar cada fallback: rename direto, rename via backup no mesmo
// diretório, cópia por cima e restauração quando tudo falha.
#include <cstdio>
#include <cstring>
#include <string>

#include "fsutil.hpp"
#include "selfupdate.hpp"

namespace {

int failures = 0;

void check(bool condition, const char* message) {
    std::printf("  %s: %s\n", condition ? "ok" : "FALHOU", message);
    if (!condition) failures++;
}

// .nro falso: tamanho acima do mínimo, magic no offset 0x10 e um byte
// marcador para distinguir versão antiga/nova pelo tamanho.
bool writeFakeNro(const std::string& path, size_t size, char marker) {
    std::string data(size, marker);
    std::memcpy(&data[0x10], "NRO0", 4);
    return bedrock::writeFile(path, data);
}

struct Fixture {
    std::string dir, dest, tmp, backup, sameDirBackup;
    explicit Fixture(const std::string& root) {
        dir = root;
        bedrock::makeDirs(dir + "/app");
        dest = dir + "/chnxLaucher.nro";
        tmp = dir + "/.chnxLaucher-update.tmp";
        backup = dir + "/app/chnxLaucher.bak.nro";
        sameDirBackup = dir + "/.chnxLaucher-backup.nro";
        writeFakeNro(dest, 300 * 1024, 'A');    // versão atual
        writeFakeNro(tmp, 320 * 1024, 'B');     // versão nova
        std::string error;
        bedrock::copyFile(dest, backup, error); // backup já feito
    }
    bool destIsNew() {
        uint64_t size = 0;
        return selfupdate::looksLikeNro(dest, size, 320 * 1024);
    }
    bool destIsOld() {
        uint64_t size = 0;
        return selfupdate::looksLikeNro(dest, size, 300 * 1024);
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("uso: selfupdate_test <pasta-temporaria>\n");
        return 2;
    }
    std::string root = argv[1];

    std::printf("1) rename direto (remover + renomear)\n");
    {
        Fixture f(root + "/caso1");
        auto r = selfupdate::replaceNro(f.tmp, f.dest, f.backup, f.sameDirBackup);
        check(r.ok && r.method == "rename", "metodo rename");
        check(f.destIsNew(), "destino e a versao nova");
    }

    std::printf("2) remocao do destino falha (arquivo travado) -> rename via backup\n");
    {
        Fixture f(root + "/caso2");
        selfupdate::Hooks hooks;
        hooks.removeFn = [&f](const std::string& path) {
            if (path == f.dest) return false; // simula .nro em uso
            return bedrock::removeTree(path);
        };
        auto r = selfupdate::replaceNro(f.tmp, f.dest, f.backup, f.sameDirBackup, hooks);
        check(r.ok && r.method == "rename via backup", "metodo rename via backup");
        check(f.destIsNew(), "destino e a versao nova");
        check(!bedrock::pathExists(f.sameDirBackup), "backup temporario limpo");
    }

    std::printf("3) rename sempre falha -> copia por cima\n");
    {
        Fixture f(root + "/caso3");
        selfupdate::Hooks hooks;
        hooks.renameFn = [](const char*, const char*) {
            errno = EXDEV;
            return -1;
        };
        auto r = selfupdate::replaceNro(f.tmp, f.dest, f.backup, f.sameDirBackup, hooks);
        check(r.ok && r.method == "copia", "metodo copia");
        check(f.destIsNew(), "destino e a versao nova");
        check(!bedrock::pathExists(f.tmp), "temporario limpo apos copia");
    }

    std::printf("4) rename e copia do novo falham -> restaura do backup\n");
    {
        Fixture f(root + "/caso4");
        selfupdate::Hooks hooks;
        hooks.renameFn = [](const char*, const char*) {
            errno = EACCES;
            return -1;
        };
        hooks.copyFn = [&f](const std::string& src, const std::string& dst,
                            std::string& error) {
            if (src == f.tmp) { error = "copia do novo bloqueada (teste)"; return false; }
            return bedrock::copyFile(src, dst, error);
        };
        auto r = selfupdate::replaceNro(f.tmp, f.dest, f.backup, f.sameDirBackup, hooks);
        check(!r.ok, "atualizacao nao aplicada");
        check(r.restored, "versao atual restaurada");
        check(f.destIsOld(), "destino continua a versao antiga");
        check(!r.error.empty(), "erro detalhado registrado");
    }

    std::printf("5) temporario invalido nao toca no destino\n");
    {
        Fixture f(root + "/caso5");
        bedrock::writeFile(f.tmp, "lixo");
        auto r = selfupdate::replaceNro(f.tmp, f.dest, f.backup, f.sameDirBackup);
        check(!r.ok && f.destIsOld(), "destino intacto");
    }

    if (failures) {
        std::printf("SELFUPDATE: %d FALHA(S)\n", failures);
        return 1;
    }
    std::printf("SELFUPDATE: TODOS OS TESTES PASSARAM\n");
    return 0;
}
