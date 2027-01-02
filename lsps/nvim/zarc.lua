-- Zarc LSP + filetype for Neovim (LazyVim compatible)
-- Copy to ~/.config/nvim/plugin/zarc.lua (or require from your config).

vim.filetype.add({ extension = { zrc = 'zarc' } })

local server = vim.fn.expand('~/.local/share/zarc-lsp/server.js')
-- also allow repo-local server when editing the zc repo
local repo_server = vim.fn.getcwd() .. '/lsps/zarc-lsp/server.js'
local cmd = { 'node', (vim.uv.fs_stat(repo_server) and repo_server or server), '--stdio' }

vim.lsp.config('zarc', {
  cmd = cmd,
  filetypes = { 'zarc' },
  root_markers = { 'zarc.toml', '.git' },
})
vim.lsp.enable('zarc')

vim.api.nvim_create_autocmd('FileType', {
  pattern = 'zarc',
  callback = function(ev)
    vim.bo[ev.buf].commentstring = '-- %s'
    vim.bo[ev.buf].shiftwidth = 4
    vim.bo[ev.buf].tabstop = 4
    vim.keymap.set('n', '<F5>', '<cmd>write | !zarc %:p:S<cr>', { buffer = ev.buf, desc = 'Run Zarc file' })
  end,
})
