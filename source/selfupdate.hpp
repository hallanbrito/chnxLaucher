#pragma once
// Substituição do próprio .nro no auto-update, com cadeia de fallbacks.
//
// Por que tanto cuidado: na v0.3.1, atualizar no Switch real falhou no
// rename final (download, validação e backup tinham passado). As causas
// prováveis no FS do Switch/libnx:
//   1. rename entre diretórios diferentes pode falhar (o temporário
//      ficava em switch/chnxLaucher/ e o destino em switch/);
//   2. remover o .nro em execução pode falhar silenciosamente, e aí o
//      rename falha porque o destino ainda existe.
// Aqui o chamador baixa o temporário NO MESMO diretório do destino e
// esta função tenta, em ordem, verificando tamanho + magic no destino
// após cada método:
//   a. remover o destino (conferindo que sumiu) e rename(tmp, dest);
//   b. renomear o atual para um backup no mesmo diretório e
//      rename(tmp, dest);
//   c. copiar o conteúdo por cima do destino (o NRO já está carregado
//      em memória, então truncar o arquivo não derruba o app);
//   d. se tudo falhar, restaurar do backup.
// Cada passo é registrado em Result::log com errno/strerror quando
// houver, para a tela e para o update.log mostrarem o erro real em
// vez de uma mensagem genérica.
//
// Header-only e sem dependência de libnx/SDL de propósito: a lógica é
// testada no PC por tests/selfupdate_test.cpp, inclusive com falhas
// injetadas via Hooks.

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "fsutil.hpp"

namespace selfupdate {

// Um .nro válido tem o magic "NRO0" no offset 0x10 do header.
// expectedSize > 0 exige tamanho exato (conferência pós-substituição).
inline bool looksLikeNro(const std::string& path, uint64_t& sizeOut,
                         uint64_t expectedSize = 0) {
    sizeOut = bedrock::treeSize(path);
    if (sizeOut < 256 * 1024) return false; // mínimo são: app tem ~9 MiB
    if (expectedSize > 0 && sizeOut != expectedSize) return false;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char magic[4] = {0};
    bool ok = std::fseek(f, 0x10, SEEK_SET) == 0 &&
              std::fread(magic, 1, 4, f) == 4 &&
              std::memcmp(magic, "NRO0", 4) == 0;
    std::fclose(f);
    return ok;
}

inline std::string dirOf(const std::string& path) {
    size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return path.substr(0, slash);
}

// Operações de arquivo, injetáveis para teste. Os padrões são as reais.
struct Hooks {
    std::function<int(const char*, const char*)> renameFn =
        [](const char* from, const char* to) { return std::rename(from, to); };
    std::function<bool(const std::string&)> removeFn =
        [](const std::string& path) { return bedrock::removeTree(path); };
    std::function<bool(const std::string&, const std::string&, std::string&)> copyFn =
        [](const std::string& src, const std::string& dst, std::string& error) {
            return bedrock::copyFile(src, dst, error);
        };
};

struct Result {
    bool ok = false;
    bool restored = false;      // destino voltou a ser a versão antiga
    std::string method;         // "rename", "rename via backup" ou "copia"
    std::string error;          // último erro detalhado (passo + errno)
    std::vector<std::string> log;
};

// tmpPath: arquivo novo já baixado e validado, NO MESMO diretório de
// destPath. backupPath: cópia da versão atual já feita e conferida pelo
// chamador (fica fora do caminho, ex. switch/chnxLaucher/*.bak.nro).
// sameDirBackupPath: destino do rename do passo (b), no mesmo diretório.
inline Result replaceNro(const std::string& tmpPath, const std::string& destPath,
                         const std::string& backupPath,
                         const std::string& sameDirBackupPath,
                         const Hooks& hooks = Hooks()) {
    Result result;
    auto log = [&result](const std::string& line) { result.log.push_back(line); };
    auto errnoText = []() {
        int e = errno;
        return std::string("errno ") + std::to_string(e) + " (" +
               std::strerror(e) + ")";
    };
    auto fail = [&result](const std::string& what) {
        result.error = what;
        result.log.push_back("FALHOU: " + what);
    };

    uint64_t newSize = 0;
    if (!looksLikeNro(tmpPath, newSize)) {
        fail("validacao: temporario invalido ou sumiu: " + tmpPath);
        return result;
    }
    uint64_t backupSize = 0;
    if (!looksLikeNro(backupPath, backupSize)) {
        fail("backup: copia da versao atual invalida ou ausente: " + backupPath);
        return result;
    }
    log("temporario ok (" + std::to_string(newSize) + " bytes): " + tmpPath);
    log("backup ok (" + std::to_string(backupSize) + " bytes): " + backupPath);
    log("destino: " + destPath);

    auto destIsNew = [&]() {
        uint64_t size = 0;
        return looksLikeNro(destPath, size, newSize);
    };

    // (a) Remover o destino, conferir que sumiu, renomear.
    log("passo a: remover destino e renomear temporario");
    bool removed = hooks.removeFn(destPath);
    bool destGone = !bedrock::pathExists(destPath);
    if (!removed || !destGone) {
        log("  remocao nao confirmada (removeTree=" +
            std::string(removed ? "ok" : "falhou") +
            ", destino ainda existe=" + (destGone ? "nao" : "sim") + ")");
    } else if (hooks.renameFn(tmpPath.c_str(), destPath.c_str()) == 0) {
        if (destIsNew()) {
            result.ok = true;
            result.method = "rename";
            log("  rename ok, destino conferido (tamanho + magic)");
            return result;
        }
        fail("passo a: rename retornou ok mas destino nao confere");
    } else {
        fail("passo a: rename " + tmpPath + " -> " + destPath + ": " + errnoText());
    }

    // (b) Se o atual ainda está lá, renomeá-lo para o backup do mesmo
    // diretório (libera o destino sem apagar) e renomear o novo.
    if (bedrock::pathExists(destPath) && bedrock::pathExists(tmpPath)) {
        log("passo b: renomear atual para backup no mesmo diretorio");
        hooks.removeFn(sameDirBackupPath); // resíduo de tentativa anterior
        if (hooks.renameFn(destPath.c_str(), sameDirBackupPath.c_str()) != 0) {
            fail("passo b: rename " + destPath + " -> " + sameDirBackupPath +
                 ": " + errnoText());
        } else if (hooks.renameFn(tmpPath.c_str(), destPath.c_str()) == 0 &&
                   destIsNew()) {
            result.ok = true;
            result.method = "rename via backup";
            log("  rename via backup ok, destino conferido");
            hooks.removeFn(sameDirBackupPath);
            return result;
        } else {
            fail("passo b: rename " + tmpPath + " -> " + destPath +
                 " apos mover o atual: " + errnoText());
            // O destino ficou vazio; o passo (c) copia por cima e, se
            // falhar, a restauração abaixo usa backupPath.
        }
    }

    // (c) Copiar o conteúdo por cima do destino. Funciona mesmo com o
    // arquivo "em uso" em muitos FS, porque não mexe no diretório.
    if (bedrock::pathExists(tmpPath)) {
        log("passo c: copiar conteudo por cima do destino");
        std::string copyError;
        if (hooks.copyFn(tmpPath, destPath, copyError) && destIsNew()) {
            result.ok = true;
            result.method = "copia";
            log("  copia ok, destino conferido (tamanho + magic)");
            hooks.removeFn(tmpPath);
            hooks.removeFn(sameDirBackupPath);
            return result;
        }
        fail("passo c: copia " + tmpPath + " -> " + destPath + ": " +
             (copyError.empty() ? std::string("destino nao confere apos copiar")
                                : copyError));
    } else {
        log("passo c pulado: temporario nao existe mais");
    }

    // (d) Restaurar a versão antiga. Preferir o backup do mesmo
    // diretório via rename (é o arquivo original); senão copiar a
    // cópia de segurança. Só declara restaurado se conferir.
    log("passo d: restaurar versao atual do backup");
    if (bedrock::pathExists(sameDirBackupPath)) {
        hooks.removeFn(destPath);
        if (hooks.renameFn(sameDirBackupPath.c_str(), destPath.c_str()) == 0) {
            uint64_t size = 0;
            if (looksLikeNro(destPath, size, backupSize)) {
                result.restored = true;
                log("  restaurado via rename do backup no mesmo diretorio");
                return result;
            }
        }
        log("  rename do backup falhou: " + errnoText());
    }
    {
        std::string copyError;
        if (hooks.copyFn(backupPath, destPath, copyError)) {
            uint64_t size = 0;
            if (looksLikeNro(destPath, size, backupSize)) {
                result.restored = true;
                log("  restaurado via copia de " + backupPath);
                return result;
            }
        }
        log("  copia do backup falhou: " + copyError);
    }
    log("  ATENCAO: nao foi possivel restaurar automaticamente; "
        "backup preservado em " + backupPath);
    return result;
}

} // namespace selfupdate
