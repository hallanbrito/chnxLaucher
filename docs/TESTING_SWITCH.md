# Roteiro de teste no console real

O MVP foi compilado e o núcleo foi testado no PC, mas ainda **não** foi
validado num Switch de verdade. Este roteiro cobre o primeiro teste com o
menor risco possível.

## Antes

- [ ] Usar **emuMMC** (recomendado) e Atmosphère atualizado.
- [ ] Fazer backup do save do Minecraft com JKSV ou Checkpoint e copiar
      para o PC.
- [ ] Confirmar que o Minecraft já foi aberto pelo menos uma vez no usuário
      que será testado (para o save existir).
- [ ] Extrair `chnxLaucher-0.1.0-sd.zip` na raiz do SD.

## Teste 1 — abrir o app

- [ ] Abrir o hbmenu **segurando R ao iniciar um jogo** (title takeover).
- [ ] Abrir o chnxLaucher: deve mostrar o usuário detectado e o catálogo
      embutido (chnxLaucher Test Pack).
- [ ] Se der erro ao abrir o save, anotar o código `0x...` exibido.

## Teste 2 — instalar o pacote de teste (local)

- [ ] Aba **Locais** (← →), selecionar `chnx-test-pack.mcpack`.
- [ ] Apertar **A**, conferir a confirmação, apertar **A** de novo.
- [ ] Deve fazer backup, instalar e mostrar "Instalado: chnxLaucher Test Pack".
- [ ] Conferir no SD: `switch/chnxLaucher/backups/<usuario>-<data>/`.
- [ ] Aba **Instalados**: o Test Pack deve aparecer como `[resource]`.

## Teste 3 — ver no jogo

- [ ] Fechar o app com **+** e abrir o Minecraft.
- [ ] Editar um mundo (ou criar um novo) → **Pacotes de Recursos** →
      o "chnxLaucher Test Pack" deve estar em "Meus pacotes"/disponíveis.
- [ ] Ativar o pack e entrar no mundo (ele não muda nada visualmente;
      o objetivo é só provar que o Minecraft reconheceu).

## Teste 4 — catálogo online

- [ ] Com Wi-Fi ligado, aba **Catálogo**, apertar **X**.
- [ ] Deve baixar o `catalog.json` do GitHub e listar o Test Pack.
      (Isso só funciona depois que o código estiver no repositório
      `hallanbrito/chnxLaucher`, branch `main`.)
- [ ] Instalar pelo catálogo: deve baixar o `.mcpack`, conferir o
      SHA-256 e atualizar o pack já instalado (mesmo UUID).

## Teste 5 — um add-on de verdade

- [ ] Baixar um `.mcaddon` gratuito e atual pelo PC, copiar para
      `switch/chnxLaucher/downloads/` e instalar pela aba **Locais**.
- [ ] Ativar behavior + resource pack num mundo **novo** de teste.
- [ ] Se o add-on pedir experimentos/Beta APIs, ativar nas configurações
      do mundo antes de entrar.

## Se algo der errado

- Anote a mensagem/código de erro da tela e o passo exato.
- Para desfazer: aba **Instalados** → selecionar → **A** duas vezes;
  ou restaurar o backup com JKSV/Checkpoint.
- Não apague a pasta `switch/chnxLaucher/backups/` até confirmar que está
  tudo funcionando.
