# clice nvim

Neovim 0.11 or later.

## Setup

[nvim-lspconfig](https://github.com/neovim/nvim-lspconfig) carries a copy of [`lsp/clice.lua`](lsp/clice.lua), updated after this one; with it installed:

```lua
vim.lsp.enable('clice')
```

For this directory's config, without nvim-lspconfig or ahead of its copy, copy `lsp/clice.lua` into the `after/lsp/` directory of your config, which takes precedence over nvim-lspconfig's; or append this directory to `runtimepath`, which also dims inactive preprocessor branches (`plugin/clice.lua`). The config runs `clice` from `PATH`, where [Mason](https://github.com/mason-org/mason.nvim) installs a release with `:MasonInstall clice`; to run another binary:

```lua
vim.lsp.config('clice', { cmd = { '/path/to/clice', 'serve' } })
```

Neovim runs a clice for each project root: the nearest directory above the file that holds a `clice.toml`, else a `compile_commands.json`, else a `.git` (before Neovim 0.11.3, the nearest that holds any of them). A file below no project marker — outside any root, or under a directory holding only `.git` with no `clice.toml` or `compile_commands.json` (such as `/opt/homebrew/.git` on macOS) — joins a running project's clice, whose database may list it; a `.git`-only directory still starts its own clice when no project clice is running.

Saving `clice.toml`, `.clice/clice.toml`, `.clice/clice.local.toml` or the user's `clice/clice.toml` restarts that clice client on Neovim 0.12 or later; before, clice puts a diagnostic on the file saying the change applies from its next start.

## Commands

| Command                        | Does                                                                                                                                                                               |
| ------------------------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `:LspCliceShowContext`         | Show the compilation context of the buffer — the source file a header compiles in, or the compile command of a source file listed with several — and where its command comes from. |
| `:LspCliceSwitchContext`       | Pick another context, or go back to the automatic one.                                                                                                                             |
| `:LspCliceResetContext`        | Go back to the automatic context.                                                                                                                                                  |
| `:LspCliceSwitchConfiguration` | Select the build configuration (the `configuration` tags of the `clice.toml` rules) and restart clice under it (Neovim 0.12 or later; before, from its next start).                |
| `:LspCliceRefactor {kind}`     | Apply the refactoring of a code action kind at the cursor, such as `refactor.rewrite.populateSwitch`, offering a choice when several apply.                                        |
| `:LspCliceSwitchSourceHeader`  | Open the file the buffer pairs with — a header's source, a source's header, a module's interface or implementation — or pick one when several qualify.                             |
| `:LspCliceToggleIndexing`      | Pause or resume background indexing for the workspace.                                                                                                                             |
| `:LspCliceReindex`             | Trigger a one-off workspace reindex; when manually paused (with no active CLI pause lease), indexing stays paused after the pass finishes.                                         |

## Features

Neovim drives most of clice through its defaults: pulled diagnostics with clang-tidy findings and their fixes (`gra`), semantic tokens, `K` hover, `<C-S>` signature help, `<C-X><C-O>` completion, `<C-]>` definition (on an `#include` too), `grr` references, `gri` implementations, `grn` rename, `gO` document symbols and `gq` formatting. Neovim 0.12 adds `grt` type definition (on `auto`, the deduced type), and `an` and `in` grow and shrink the visual selection through clice in buffers without a tree-sitter parser (Neovim bundles one for C, not for C++).

Semantic tokens use clice's own kinds and modifiers; `plugin/clice.lua` links the ones Neovim has no default for to the tree-sitter groups that color the same things (`@lsp.type.field` to `@variable.member`, `@lsp.typemod.keyword.controlFlow` to `@keyword.conditional`, …), and the `@lsp.mod.inactive` of preprocessor branches not taken to `Comment`. Without the plugin, link what you want yourself:

```lua
vim.api.nvim_set_hl(0, '@lsp.mod.inactive', { link = 'Comment', default = true })
```

The rest is opt-in:

```lua
vim.api.nvim_create_autocmd('LspAttach', {
  callback = function(args)
    local client = assert(vim.lsp.get_client_by_id(args.data.client_id))
    if client.name ~= 'clice' then
      return
    end
    vim.lsp.inlay_hint.enable(true, { bufnr = args.buf })
    -- `import ` completes module names.
    vim.lsp.completion.enable(true, client.id, args.buf, { autotrigger = true })
    local group = vim.api.nvim_create_augroup('clice-highlight-' .. args.buf, {})
    vim.api.nvim_create_autocmd('CursorHold', { group = group, buffer = args.buf, callback = vim.lsp.buf.document_highlight })
    vim.api.nvim_create_autocmd('CursorMoved', { group = group, buffer = args.buf, callback = vim.lsp.buf.clear_references })
  end,
})
```

Folding by clice's ranges, with their collapsed text, is `vim.lsp.foldexpr()` and `vim.lsp.foldtext()` (`:help vim.lsp.foldexpr()`). Call and type hierarchies are `vim.lsp.buf.incoming_calls()`, `outgoing_calls()` and `typehierarchy('subtypes' | 'supertypes')`.

clice reports the progress of its background indexing and of an open file's compile that runs long ("main.cpp: building preamble"); `vim.lsp.status()` returns it for a statusline, and the `LspProgress` event fires with each report (`:help vim.lsp.status()`).
