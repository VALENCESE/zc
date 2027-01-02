# Zarc LSP / editor support

This folder contains editor support for Zarc (`.zrc`).

## Contents
- `zarc-lsp/server.js` — minimal LSP server (Node.js, no deps). Uses `zc check` for diagnostics.
- `nvim/` — Neovim/LazyVim plugin files (LSP + syntax).
- `vscode/` — VS Code extension (syntax, snippets, LSP client).

## Requirements
- `zc` installed and on `PATH` (or set `ZARC_ZC=/path/to/zc`).
- Node.js (for the LSP server).

## Neovim (LazyVim)
1. Copy the server:
   ```sh
   mkdir -p ~/.local/share/zarc-lsp
   cp lsps/zarc-lsp/server.js ~/.local/share/zarc-lsp/server.js
   ```
2. Copy editor files:
   ```sh
   cp lsps/nvim/zarc.lua ~/.config/nvim/plugin/zarc.lua
   cp lsps/nvim/zarc.vim ~/.config/nvim/syntax/zarc.vim
   ```
3. Open a `.zrc` file. Diagnostics come from `zc check`; completion/hover/definition/symbols from the LSP.

## VS Code
The VS Code extension needs `vscode-languageclient` at runtime. Quick local install:
```sh
cd lsps/vscode
npm init -y
npm i vscode-languageclient@9
```
Then open `lsps/vscode` as an extension folder (Run Extension / F5 in VS Code) or package with `vsce`.

Settings:
- `zarc.zcPath` — path to `zc`
- `zarc.lsp.serverPath` — custom server.js path

## Notes
- The LSP is intentionally small and dependency-free on the server side.
- Diagnostics require the file to be saved on disk (the server runs `zc check`).
