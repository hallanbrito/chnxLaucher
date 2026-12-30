#!/usr/bin/env python3
"""Testes do nucleo do chnxLaucher no PC (sem console).

Compila tools/install_cli.cpp com o nucleo e exercita:
.mcpack, .mcaddon (packs internos e pastas), .mcworld, atualizacao
por UUID, rejeicao de zip-slip, catalogo e SHA-256.
Requer: g++ e zlib de desenvolvimento (libz).
"""
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def manifest(name, uuid, module_type):
    return json.dumps({
        "format_version": 2,
        "header": {"name": name, "description": "teste", "uuid": uuid,
                   "version": [1, 0, 0], "min_engine_version": [1, 21, 0]},
        "modules": [{"type": module_type, "uuid": uuid[:-1] + "9", "version": [1, 0, 0]}],
    })


def make_zip(path, files):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in files.items():
            z.writestr(name, data)
    return path


def pack_bytes(name, uuid, module_type, extra=None):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("manifest.json", manifest(name, uuid, module_type))
        for k, v in (extra or {}).items():
            z.writestr(k, v)
    return buf.getvalue()


def run(cli, *args, expect_ok=True):
    result = subprocess.run([cli, *args], capture_output=True, text=True)
    if expect_ok and result.returncode != 0:
        raise AssertionError(f"comando falhou: {args}\n{result.stdout}\n{result.stderr}")
    if not expect_ok and result.returncode == 0:
        raise AssertionError(f"comando deveria falhar: {args}\n{result.stdout}")
    return result


def check(condition, message):
    if not condition:
        raise AssertionError(message)
    print(f"  ok: {message}")


def main():
    work = tempfile.mkdtemp(prefix="chnx-tests-")
    try:
        cli = os.path.join(work, "install_cli")
        sources = [
            os.path.join(ROOT, "tools/install_cli.cpp"),
            os.path.join(ROOT, "source/fsutil.cpp"),
            os.path.join(ROOT, "source/installer.cpp"),
            os.path.join(ROOT, "source/zip_extract.cpp"),
        ]
        print("Compilando nucleo + CLI...")
        subprocess.run(["g++", "-std=gnu++17", "-O2", "-Wall", "-Wextra",
                        *sources, "-lz", "-o", cli], check=True)

        com_mojang = os.path.join(work, "save/games/com.mojang")
        staging = os.path.join(work, "staging")
        pkgs = os.path.join(work, "pkgs")
        os.makedirs(pkgs)

        print("1) .mcpack de recursos")
        rp = make_zip(os.path.join(pkgs, "texturas.mcpack"), {
            "manifest.json": manifest("Texturas Teste", "aaaaaaaa-0000-4000-8000-000000000001", "resources"),
            "textures/blocks/stone.png": b"\x89PNG-fake",
        })
        run(cli, rp, com_mojang, staging)
        check(os.path.isfile(os.path.join(com_mojang, "resource_packs/Texturas Teste/manifest.json")),
              "resource pack instalado na pasta certa")

        print("2) .mcaddon com .mcpack internos (BP + RP)")
        addon = make_zip(os.path.join(pkgs, "mod.mcaddon"), {
            "ModBP.mcpack": pack_bytes("Mod Teste BP", "bbbbbbbb-0000-4000-8000-000000000002", "data",
                                       {"entities/teste.json": "{}"}),
            "ModRP.mcpack": pack_bytes("Mod Teste RP", "cccccccc-0000-4000-8000-000000000003", "resources"),
        })
        run(cli, addon, com_mojang, staging)
        check(os.path.isdir(os.path.join(com_mojang, "behavior_packs/Mod Teste BP")), "behavior pack instalado")
        check(os.path.isdir(os.path.join(com_mojang, "resource_packs/Mod Teste RP")), "resource pack do addon instalado")

        print("3) .mcaddon com pastas BP/RP e manifest com comentarios")
        bp_manifest = "// comentario de criador\n" + manifest(
            "Pastas BP", "dddddddd-0000-4000-8000-000000000004", "data")
        addon2 = make_zip(os.path.join(pkgs, "pastas.mcaddon"), {
            "MeuMod_BP/manifest.json": bp_manifest,
            "MeuMod_BP/scripts/main.js": "// oi",
            "MeuMod_RP/manifest.json": manifest("Pastas RP", "eeeeeeee-0000-4000-8000-000000000005", "resources"),
        })
        run(cli, addon2, com_mojang, staging)
        check(os.path.isdir(os.path.join(com_mojang, "behavior_packs/Pastas BP")), "BP em pasta instalado")
        check(os.path.isdir(os.path.join(com_mojang, "resource_packs/Pastas RP")), "RP em pasta instalado")

        print("4) .mcworld")
        world = make_zip(os.path.join(pkgs, "mapa.mcworld"), {
            "level.dat": b"\x00\x01\x02",
            "levelname.txt": "Mapa de Teste\n",
            "db/000001.log": b"log",
        })
        run(cli, world, com_mojang, staging)
        check(os.path.isfile(os.path.join(com_mojang, "minecraftWorlds/Mapa de Teste/level.dat")),
              "mundo instalado com o nome do levelname.txt")
        run(cli, world, com_mojang, staging)
        check(os.path.isdir(os.path.join(com_mojang, "minecraftWorlds/Mapa de Teste (2)")),
              "segunda instalacao do mundo nao sobrescreve a primeira")

        print("5) Atualizacao por UUID substitui a versao anterior")
        rp_v2 = make_zip(os.path.join(pkgs, "texturas-v2.mcpack"), {
            "manifest.json": manifest("Texturas Teste", "aaaaaaaa-0000-4000-8000-000000000001", "resources"),
            "textures/blocks/novo.png": b"novo",
        })
        run(cli, rp_v2, com_mojang, staging)
        check(os.path.isfile(os.path.join(com_mojang, "resource_packs/Texturas Teste/textures/blocks/novo.png")),
              "arquivo da v2 presente")
        check(not os.path.exists(os.path.join(com_mojang, "resource_packs/Texturas Teste/textures/blocks/stone.png")),
              "arquivo so da v1 removido na atualizacao")

        print("6) Zip-slip e rejeitado")
        evil = make_zip(os.path.join(pkgs, "evil.mcpack"), {
            "../fora.txt": "nao deveria sair",
            "manifest.json": manifest("Evil", "ffffffff-0000-4000-8000-000000000006", "resources"),
        })
        run(cli, evil, com_mojang, staging, expect_ok=False)
        check(not os.path.exists(os.path.join(work, "fora.txt")), "nada foi gravado fora do destino")

        print("7) Pacote sem manifest/mundo e rejeitado")
        empty = make_zip(os.path.join(pkgs, "vazio.mcaddon"), {"leia-me.txt": "oi"})
        run(cli, empty, com_mojang, staging, expect_ok=False)
        check(True, "pacote vazio rejeitado com erro")

        print("8) Listagem de instalados")
        out = run(cli, "--list", com_mojang).stdout
        check("behavior\tMod Teste BP" in out, "lista behavior pack")
        check("world\tMapa de Teste" in out, "lista mundo")

        print("9) Catalogo e SHA-256")
        catalog = os.path.join(ROOT, "catalog.json")
        out = run(cli, "--catalog", catalog).stdout
        check("QoF" in out, "catalogo do repo parseia")
        sample = os.path.join(ROOT, "samples/chnx-test-pack.mcpack")
        if os.path.isfile(sample):
            expected = hashlib.sha256(open(sample, "rb").read()).hexdigest()
            got = run(cli, "--sha256", sample).stdout.strip()
            check(got == expected, "SHA-256 confere com o hashlib")
            print("10) Sample do repo instala")
            run(cli, sample, com_mojang, staging)
            check(os.path.isdir(os.path.join(com_mojang, "resource_packs/chnxLaucher Test Pack")),
                  "test pack instalado")
        else:
            # O sample binario pode nao estar no repo (upload manual).
            print("10) Sample ausente no repo, pulando checks do sample")
            check(True, "sample ausente tratado sem falhar")

        print("11) Auto-update: substituicao do .nro com fallbacks")
        update_test = os.path.join(work, "selfupdate_test")
        subprocess.run(["g++", "-std=gnu++17", "-O2", "-Wall", "-Wextra",
                        "-I", os.path.join(ROOT, "source"),
                        os.path.join(ROOT, "tests/selfupdate_test.cpp"),
                        os.path.join(ROOT, "source/fsutil.cpp"),
                        "-o", update_test], check=True)
        out = run(update_test, os.path.join(work, "selfupdate")).stdout
        print(out, end="")
        check("SELFUPDATE: TODOS OS TESTES PASSARAM" in out,
              "fallbacks de substituicao do .nro")

        print("\nTODOS OS TESTES PASSARAM")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
