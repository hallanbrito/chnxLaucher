# chnxLaucher

Homebrew para Nintendo Switch (Atmosphère) que **baixa e instala add-ons do
Minecraft Bedrock** (`.mcpack`, `.mcaddon`, `.mcworld`) direto no console,
sem precisar de Realm nem de PC.

> Status: **MVP 0.1.0** — compila para `.nro`, núcleo de instalação testado
> no PC, aguardando validação em console real.

## Como funciona

O Minecraft do Switch não importa arquivos de add-on pela interface oficial.
O chnxLaucher contorna isso pelo caminho que o homebrew permite:

1. Baixa o pacote de um **catálogo JSON online** (ou usa arquivos locais no SD,
   ou uma URL direta digitada no console).
2. Faz **backup dos packs atuais** em `sdmc:/switch/chnxLaucher/backups/`.
3. Abre o **save do Minecraft** do usuário selecionado
   (title ID `0100D71004694000`) e instala os packs em
   `games/com.mojang/behavior_packs/` e `resource_packs/`
   (mundos vão para `minecraftWorlds/`).
4. Faz commit do save. Aí é só abrir o Minecraft e **ativar o pack nas
   configurações do mundo** (Pacotes de Comportamento / Recursos).

## Instalação no Switch

1. Baixe `chnxLaucher-0.1.0-sd.zip` (release ou artefato do GitHub Actions).
2. Extraia na **raiz do cartão SD**. Fica assim:
   - `switch/chnxLaucher.nro`
   - `switch/chnxLaucher/downloads/chnx-test-pack.mcpack` (pacote de teste)
   - `switch/chnxLaucher/catalog_url.txt`
3. Abra o **hbmenu segurando R ao iniciar um jogo** (title takeover / modo
   aplicativo). Em modo applet (Álbum) o acesso ao save de outro jogo e a
   memória podem falhar.
4. Abra o **chnxLaucher**, escolha o usuário com **Y** se precisar, selecione
   um add-on e aperte **A** duas vezes (confirmação).

Recomendado: usar **emuMMC** e manter backup do save (JKSV/Checkpoint) antes
de testar. Mexer em save sempre tem risco; usar CFW na sysMMC online tem
risco de ban.

## Controles

| Botão | Ação |
|---|---|
| ↑ ↓ | navegar na lista |
| ← → | trocar de aba (Catálogo / Locais / Instalados) |
| A | baixar e instalar (ou remover, na aba Instalados) — pede confirmação |
| B | cancelar confirmação |
| X | atualizar catálogo online / recarregar lista |
| Y | trocar de usuário do console |
| − | baixar por URL direta |
| ZR | atualizar o chnxLaucher (quando houver versão nova) |
| + | sair |

## Atualização do app

Ao abrir, o chnxLaucher consulta as
[releases do GitHub](https://github.com/hallanbrito/chnxLaucher/releases).
Se houver uma versão mais nova, aparece um aviso na tela: aperte **ZR**,
confirme com **A** e ele baixa o novo `chnxLaucher.nro`, guarda a versão
atual como `switch/chnxLaucher/chnxLaucher.bak.nro` e substitui o app.
Depois é só fechar e abrir de novo. Sem rede, nada acontece — o app abre
normalmente.

## Catálogo

Por padrão o app lê `catalog.json` deste repositório:

```
https://raw.githubusercontent.com/hallanbrito/chnxLaucher/main/catalog.json
```

Para usar outro catálogo, edite `sdmc:/switch/chnxLaucher/catalog_url.txt`.
O formato está documentado em [docs/CATALOG.md](docs/CATALOG.md). Só adicione
add-ons gratuitos com link direto de download e, de preferência, `sha256`
para o app conferir a integridade antes de instalar.

## Arquivos locais

Coloque `.mcpack`, `.mcaddon`, `.mcworld`, `.mctemplate` ou `.zip` em
`sdmc:/switch/chnxLaucher/downloads/` e instale pela aba **Locais** — útil
para add-ons baixados de sites como MCPEDL/CurseForge pelo PC/celular.

## Limitações do MVP

- Só add-ons do **Bedrock**. Mods Java (Forge/Fabric, `.jar`) não funcionam.
- Alguns add-ons exigem experimentos/Beta APIs do mundo e podem desativar
  conquistas; o app não ativa essas opções por você.
- O save do Minecraft tem limite de espaço. Pacotes/mundos grandes podem
  exigir expandir o save (ex.: JKSV) antes.
- ZIP64 e pacotes criptografados não são suportados.
- A interface ainda é em texto (console do libnx). Uma UI gráfica
  (Borealis/SDL) é o próximo passo natural.
- Não baixa conteúdo pago do Marketplace nem contorna DRM — só arquivos
  gratuitos de link direto/local.

## Build

### Switch (.nro)

Requer devkitPro com `switch-dev` e `switch-portlibs`:

```bash
export DEVKITPRO=/opt/devkitpro
make
# gera chnxLaucher.nro
```

Ou com Docker:

```bash
docker run --rm -v "$PWD:/src" -w /src devkitpro/devkita64 make
```

O GitHub Actions (`.github/workflows/build.yml`) compila o `.nro` a cada
push e publica como artefato.

### Testes do núcleo no PC

O núcleo (JSON, ZIP, instalador, catálogo, SHA-256) não depende do console:

```bash
python3 tests/run_tests.py   # requer g++ e zlib (libz)
```

Também há uma CLI para instalar um pacote numa pasta `com.mojang` de teste:

```bash
g++ -std=gnu++17 -O2 tools/install_cli.cpp source/fsutil.cpp \
    source/installer.cpp source/zip_extract.cpp -lz -o install_cli
./install_cli samples/chnx-test-pack.mcpack /tmp/com.mojang
./install_cli --list /tmp/com.mojang
```

## Estrutura

```
source/main.cpp        UI, download HTTPS, usuários, save, backup (Switch)
source/installer.*     instala packs/mundos numa pasta com.mojang
source/zip_extract.*   extrator ZIP com proteção contra zip-slip
source/json_min.hpp    parser JSON mínimo (catálogo e manifest.json)
source/sha256.hpp      SHA-256 para conferir downloads
source/fsutil.*        utilidades de arquivo (SD, save e PC)
catalog.json           catálogo padrão (lido pelo app via raw do GitHub)
samples/               pacote de teste (.mcpack)
tests/run_tests.py     testes do núcleo no PC
tools/install_cli.cpp  CLI de teste no PC
docs/                  formato do catálogo e roteiro de teste no console
```

## Aviso

Projeto de fã, sem afiliação com Nintendo, Mojang ou Microsoft. Minecraft é
marca da Microsoft. Use por sua conta e risco, com backup do save.
