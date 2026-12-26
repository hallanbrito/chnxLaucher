# Formato do catálogo

O chnxLaucher lê um JSON com a lista de add-ons disponíveis para download.
Por padrão ele usa o `catalog.json` da raiz deste repositório (via
`raw.githubusercontent.com`), mas qualquer URL pública serve — basta editar
`sdmc:/switch/chnxLaucher/catalog_url.txt` no cartão SD.

## Exemplo

```json
{
  "addons": [
    {
      "id": "meu-addon",
      "name": "Meu Add-on",
      "author": "Autor",
      "version": "1.2.0",
      "description": "O que o add-on faz, em uma linha.",
      "minecraft_version": "1.21+",
      "url": "https://exemplo.com/downloads/meu-addon.mcaddon",
      "file_name": "meu-addon.mcaddon",
      "sha256": "0123456789abcdef..."
    }
  ]
}
```

## Campos

| Campo | Obrigatório | Descrição |
|---|---|---|
| `name` | sim | Nome exibido na lista |
| `url` | sim | Link **direto** (http/https) para `.mcpack`, `.mcaddon`, `.mcworld`, `.mctemplate` ou `.zip` |
| `id` | não | Identificador estável (padrão: nome do arquivo) |
| `author` | não | Autor do add-on |
| `version` | não | Versão do add-on |
| `description` | não | Descrição curta exibida na tela |
| `minecraft_version` | não | Versão mínima/compatível do Minecraft |
| `file_name` | não | Nome do arquivo salvo no SD (padrão: derivado da URL) |
| `sha256` | não | SHA-256 do arquivo; se presente, o app confere antes de instalar e cancela se não bater |

## Regras práticas

- Só add-ons **gratuitos** e com permissão de redistribuição/link direto.
  Nada de conteúdo pago do Marketplace.
- Prefira hospedar em GitHub Releases/raw ou no site do próprio autor.
  Links de encurtador/anúncio (comuns em MCPEDL) não funcionam como
  download direto — nesses casos baixe pelo PC e use a aba **Locais**.
- Gere o `sha256` com `sha256sum arquivo.mcaddon` (Linux/macOS) ou
  `Get-FileHash arquivo.mcaddon` (PowerShell).
- Teste o add-on na versão atual do Minecraft do Switch antes de publicar
  no catálogo; add-ons antigos podem quebrar o mundo.
