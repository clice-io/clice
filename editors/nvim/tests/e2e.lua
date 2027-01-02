-- Headless end-to-end test of clice in Neovim, set up the way a user sets it
-- up: this directory on 'runtimepath' and `vim.lsp.enable('clice')`.
--
-- Usage: nvim -l editors/nvim/tests/e2e.lua <clice-executable> <fixtures-dir> [<fixture>]
--
-- The fixtures are copies of tests/editors/NN_name (pixi run -e editor
-- editor-prepare nvim): each a project and its scenario.json; the task
-- running the script turns the test hooks on (CLICE_TEST_HOOKS=1), so the
-- script waits for the server through clice/internal/sync. The scenario
-- says what to check (tools/testing/editors/scenario.ts). Each fixture
-- runs in a Neovim of its own; naming one runs it alone. Every vim.wait bound
-- only fails a hang.

local script = vim.fn.fnamemodify(arg[0], ':p')
local clice_path, fixtures_dir, fixture_name = arg[1], arg[2], arg[3]

local function fail(msg)
    io.stderr:write('FAIL: ' .. msg .. '\n')
    vim.cmd 'cquit 1'
end

local function step(msg)
    io.stdout:write('--- ' .. msg .. '\n')
end

if not clice_path or not fixtures_dir then
    fail 'usage: nvim -l e2e.lua <clice-executable> <fixtures-dir> [<fixture>]'
end

clice_path = vim.fn.fnamemodify(clice_path, ':p')
if vim.fn.executable(clice_path) ~= 1 then
    fail('clice executable not found: ' .. clice_path)
end
fixtures_dir = vim.uv.fs_realpath(fixtures_dir) or fail('no fixtures directory ' .. fixtures_dir)

if not fixture_name then
    local fixtures = {}
    for name, kind in vim.fs.dir(fixtures_dir) do
        if kind == 'directory' and vim.uv.fs_stat(fixtures_dir .. '/' .. name .. '/scenario.json') then
            table.insert(fixtures, name)
        end
    end
    table.sort(fixtures)
    if #fixtures == 0 then
        fail('no fixtures under ' .. fixtures_dir)
    end
    local failed = {}
    for _, name in ipairs(fixtures) do
        io.stdout:write('=== ' .. name .. '\n')
        local forward = function(stream)
            return function(_, data)
                if data then
                    stream:write(data)
                end
            end
        end
        local run = vim.system({ vim.v.progpath, '-l', script, clice_path, fixtures_dir, name }, {
            stdout = forward(io.stdout),
            stderr = forward(io.stderr),
        }):wait()
        if run.code ~= 0 then
            table.insert(failed, name)
        end
    end
    if #failed > 0 then
        fail('fixtures failed: ' .. table.concat(failed, ', '))
    end
    io.stdout:write(('PASS: %d fixtures\n'):format(#fixtures))
    return
end

-- `Client:_restart` restarts clice when it asks to: on a saved clice.toml, on
-- a switched build configuration.
if type(vim.lsp.client and (vim.lsp.client.restart or vim.lsp.client._restart)) ~= 'function' then
    fail 'this Neovim cannot restart a single LSP client: Neovim 0.12 or later'
end

local fixture_dir = fixtures_dir .. '/' .. fixture_name
local scenario = vim.json.decode(table.concat(vim.fn.readfile(fixture_dir .. '/scenario.json'), '\n'))

vim.opt.runtimepath:append(vim.fn.fnamemodify(script, ':h:h'))
vim.cmd 'filetype on'
vim.cmd.runtime 'plugin/clice.lua'
vim.lsp.config('clice', { cmd = { clice_path, 'serve' } })
vim.lsp.enable 'clice'

local notifications = {}
vim.notify = function(msg)
    io.stdout:write('notify: ' .. msg .. '\n')
    table.insert(notifications, msg)
end
vim.ui.select = function(_, opts)
    fail('asked to choose: ' .. opts.prompt)
end

-- Pushed or pulled (a Neovim declaring pull support pulls them), the
-- diagnostics land through vim.diagnostic.set, empty ones included.
local diagnosed = {}
vim.api.nvim_create_autocmd('DiagnosticChanged', {
    callback = function(args)
        diagnosed[args.buf] = true
    end,
})

local function wait(ms, condition, what)
    if not vim.wait(ms, condition, 50) then
        fail(('no %s within %ds'):format(what, ms / 1000))
    end
end

local function relative(name)
    return vim.fs.relpath(fixture_dir, name) or name
end

local function client_of(buf)
    local client = vim.lsp.get_clients({ bufnr = buf, name = 'clice' })[1]
    return client and client.initialized and client or nil
end

local function open(file)
    vim.cmd.edit(vim.fn.fnameescape(fixture_dir .. '/' .. file))
    local buf = vim.api.nvim_get_current_buf()
    wait(60000, function()
        return client_of(buf) ~= nil
    end, 'clice attached to ' .. file)
    return buf
end

local function request(buf, method, params, timeout)
    local client = client_of(buf) or fail('clice is not attached to ' .. vim.api.nvim_buf_get_name(buf))
    local response, err = client:request_sync(method, params, timeout or 60000, buf)
    if not response then
        fail(method .. ' got no answer: ' .. tostring(err))
    elseif response.err then
        fail(method .. ' returned error: ' .. vim.inspect(response.err))
    end
    return response.result
end

-- Answers once the server has nothing left to do; its own deadline is four
-- minutes.
local function sync(buf)
    local result = request(buf, 'clice/internal/sync', vim.empty_dict(), 300000)
    if #result.pending > 0 then
        fail('the server is still busy: ' .. table.concat(result.pending, '; '))
    end
end

local function position_of(buf, text)
    for i, line in ipairs(vim.api.nvim_buf_get_lines(buf, 0, -1, false)) do
        local col = line:find(text, 1, true)
        if col then
            return { line = i - 1, character = col - 1 }
        end
    end
    fail(text .. ' is not in ' .. vim.api.nvim_buf_get_name(buf))
end

local function no_errors(buf)
    local errors = vim.diagnostic.get(buf, { severity = vim.diagnostic.severity.ERROR })
    if #errors > 0 then
        local messages = vim.tbl_map(function(diagnostic)
            return ('%d: %s'):format(diagnostic.lnum + 1, diagnostic.message)
        end, errors)
        fail(relative(vim.api.nvim_buf_get_name(buf)) .. ' has errors:\n' .. table.concat(messages, '\n'))
    end
end

-- What `command` makes the plugin tell the user next.
local function told(command, what)
    local seen = #notifications
    command()
    wait(60000, function()
        return #notifications > seen
    end, what)
    return notifications[seen + 1]
end

-- A command of the plugin ending in a request of its own: once that is
-- answered, a sync waits out the work it started.
local function answered(buf, method, command)
    local done = false
    local autocmd = vim.api.nvim_create_autocmd('LspRequest', {
        callback = function(args)
            local sent = args.data.request
            if sent.method == method and sent.type == 'complete' then
                done = true
            end
        end,
    })
    command()
    wait(60000, function()
        return done
    end, 'answer to ' .. method)
    vim.api.nvim_del_autocmd(autocmd)
    sync(buf)
end

local temp_dirs = {}

local function cleanup_temp_dirs()
    for _, dir in ipairs(temp_dirs) do
        vim.fn.delete(dir, 'rf')
    end
end

local function outside()
    local name = vim.fn.tempname() .. '.cpp'
    vim.fn.writefile({ 'int outside();' }, name)
    return name
end

-- A file inside a directory whose only root marker is `.git` (such as a
-- Homebrew system header under `/opt/homebrew/.git` on macOS).
local function outside_in_git()
    local root = vim.fn.tempname()
    table.insert(temp_dirs, root)
    vim.fn.mkdir(root .. '/.git', 'p')
    vim.fn.mkdir(root .. '/Cellar/gcc/include', 'p')
    local name = root .. '/Cellar/gcc/include/ext.h'
    vim.fn.writefile({ 'int from_git_dep();' }, name)
    return name
end

-- A clice started for a file below no project before the project's own,
-- which the files below no project opened later pass over.
step 'open a file below no project'
vim.cmd.edit(vim.fn.fnameescape(outside()))
local alone = vim.api.nvim_get_current_buf()
wait(60000, function()
    return client_of(alone) ~= nil
end, 'clice attached to ' .. vim.api.nvim_buf_get_name(alone))
local alone_id = client_of(alone).id
local alone_detached = false
local watch_alone = vim.api.nvim_create_autocmd('LspDetach', {
    buffer = alone,
    callback = function(args)
        if args.data.client_id == alone_id then
            alone_detached = true
        end
    end,
})

step('open ' .. scenario.file)
vim.cmd.edit(vim.fn.fnameescape(fixture_dir .. '/' .. scenario.file))
local buf = vim.api.nvim_get_current_buf()
-- Loaded before the fixture's clice finished its handshake, as a restored
-- session loads its buffers.
local early = vim.fn.bufadd(outside())
vim.fn.bufload(early)
local early_git_dep = vim.fn.bufadd(outside_in_git())
vim.fn.bufload(early_git_dep)
wait(60000, function()
    return client_of(buf) ~= nil
end, 'clice attached to ' .. scenario.file)
if client_of(buf).id == client_of(alone).id then
    fail(scenario.file .. ' joined the clice of a file below no project')
end
local uri = vim.uri_from_bufnr(buf)
-- The first diagnostics come once the file compiled; a modules fixture builds
-- its dependencies first.
wait(180000, function()
    return diagnosed[buf]
end, 'diagnostics of ' .. scenario.file)

-- Definition is index-based.
step 'wait for the index'
sync(buf)
no_errors(buf)
local symbols = request(buf, 'workspace/symbol', { query = scenario.indexed:match '^[^(]+' })
if not vim.iter(symbols or {}):any(function(symbol)
    return symbol.name == scenario.indexed
end) then
    fail('symbol ' .. scenario.indexed .. ' not indexed')
end

local position = position_of(buf, scenario.symbol)
local text_document = { uri = uri }

step 'hover'
local hover = request(buf, 'textDocument/hover', { textDocument = text_document, position = position })
if not hover or not hover.contents then
    fail 'hover returned no contents'
end

if scenario.definition then
    step 'definition'
    local definition = request(buf, 'textDocument/definition', {
        textDocument = text_document,
        position = position,
    })
    if definition and definition.uri then
        definition = { definition }
    end
    if not definition or #definition == 0 then
        fail 'definition returned no locations'
    end
    local target = relative(vim.uri_to_fname(definition[1].uri or definition[1].targetUri))
    if target ~= scenario.definition then
        fail('definition landed in ' .. target .. ', expected ' .. scenario.definition)
    end
end

-- A file below no project marker — outside any root, or under a `.git`-only
-- directory with no clice config or compilation database — joins the project's
-- clice.
step 'open files below no project'
local previewed = vim.fn.bufadd(outside())
vim.fn.bufload(previewed)
vim.cmd.edit(vim.fn.fnameescape(outside()))
local opened = vim.api.nvim_get_current_buf()
vim.cmd.edit(vim.fn.fnameescape(outside_in_git()))
local git_dep = vim.api.nvim_get_current_buf()
vim.cmd.buffer(buf)
for _, other in ipairs { early, early_git_dep, previewed, opened, git_dep } do
    local name = vim.api.nvim_buf_get_name(other)
    wait(60000, function()
        return client_of(other) ~= nil
    end, 'clice attached to ' .. name)
    if client_of(other).id ~= client_of(buf).id then
        fail(name .. ' did not join the clice of ' .. scenario.file)
    end
end

step 'completion'
local completion = request(buf, 'textDocument/completion', {
    textDocument = text_document,
    position = { line = position.line, character = position.character + 1 },
    context = { triggerKind = 1 },
})
local items = completion and (completion.items or completion)
if not items or #items == 0 then
    fail 'completion returned no items'
end

local function current_context()
    return request(buf, 'clice/currentContext', text_document)
end

step 'show context'
local command = scenario.command
local shown = told(vim.cmd.LspCliceShowContext, 'answer to LspCliceShowContext')
local tail = '(picked automatically); its command: ' .. command.source
if command.from then
    tail = tail .. ' from ' .. vim.fn.fnamemodify(fixture_dir .. '/' .. command.from, ':~:.')
end
if not vim.endswith(shown, tail) then
    fail('LspCliceShowContext showed: ' .. shown .. '\nnot ending in: ' .. tail)
end

if scenario.contexts then
    local contexts = scenario.contexts
    local function context_is(file, automatic)
        local current = current_context()
        return current.automatic == automatic and type(current.context) == 'table' and relative(vim.uri_to_fname(current.context.uri)) == file
    end
    if not context_is(contexts.automatic, true) then
        fail('the automatic context is not ' .. contexts.automatic .. ': ' .. vim.inspect(current_context()))
    end
    local listed = request(buf, 'clice/queryContext', { uri = uri })
    if listed.total ~= contexts.total then
        fail(('%d contexts listed, expected %d'):format(listed.total, contexts.total))
    end

    -- The plugin reads every page of the listing before it offers them.
    step('switch context to ' .. contexts.other)
    vim.ui.select = function(offered, _, on_choice)
        on_choice(vim.iter(offered):find(function(item)
            return item.uri and relative(vim.uri_to_fname(item.uri)) == contexts.other
        end))
    end
    answered(buf, 'clice/switchContext', vim.cmd.LspCliceSwitchContext)
    if not context_is(contexts.other, false) then
        fail('LspCliceSwitchContext did not switch to ' .. contexts.other)
    end
    shown = told(vim.cmd.LspCliceShowContext, 'answer to LspCliceShowContext')
    if not shown:find('(chosen)', 1, true) then
        fail('LspCliceShowContext showed: ' .. shown)
    end

    step 'reset context'
    answered(buf, 'clice/resetContext', vim.cmd.LspCliceResetContext)
    if not context_is(contexts.automatic, true) then
        fail 'LspCliceResetContext did not reset the context'
    end
end

if scenario.counterpart == vim.NIL then
    step 'no counterpart'
    local said = told(vim.cmd.LspCliceSwitchSourceHeader, 'answer to LspCliceSwitchSourceHeader')
    if said ~= 'clice: no counterpart of this file found' or vim.api.nvim_get_current_buf() ~= buf then
        fail('LspCliceSwitchSourceHeader without a counterpart: ' .. said)
    end
elseif scenario.counterpart then
    step('switch to ' .. scenario.counterpart)
    vim.cmd.LspCliceSwitchSourceHeader()
    wait(60000, function()
        return relative(vim.api.nvim_buf_get_name(0)) == scenario.counterpart
    end, scenario.counterpart .. ' opened by LspCliceSwitchSourceHeader')
    local counterpart = vim.api.nvim_get_current_buf()
    wait(60000, function()
        return client_of(counterpart) ~= nil
    end, 'clice attached to ' .. scenario.counterpart)
    step('switch back to ' .. scenario.file)
    vim.cmd.LspCliceSwitchSourceHeader()
    wait(60000, function()
        return vim.api.nvim_get_current_buf() == buf
    end, scenario.file .. ' opened by LspCliceSwitchSourceHeader')
end

if scenario.refactor then
    local refactor = scenario.refactor
    step('refactor ' .. refactor.file)
    local target = open(refactor.file)
    local at = position_of(target, refactor.at)
    vim.api.nvim_win_set_cursor(0, { at.line + 1, at.character })
    vim.cmd('LspCliceRefactor ' .. refactor.kind)
    wait(60000, function()
        local text = table.concat(vim.api.nvim_buf_get_lines(target, 0, -1, false), '\n')
        return text:find(refactor.adds, 1, true) ~= nil
    end, 'edit of ' .. refactor.kind)
    vim.cmd 'edit!'
    vim.cmd.buffer(buf)
end

-- Waits for the clice that replaces `before` on `buf`, and checks that the
-- project's other buffers moved with it while the unrelated client on `alone`
-- was neither detached nor restarted.
local function restarted(before, what)
    wait(60000, function()
        local clients = vim.lsp.get_clients { bufnr = buf, name = 'clice' }
        return #clients == 1 and clients[1].id ~= before and clients[1].initialized
    end, what)
    local after = client_of(buf).id
    for _, other in ipairs { early, early_git_dep, previewed, opened, git_dep } do
        local attached = client_of(other)
        if not attached or attached.id ~= after then
            fail(vim.api.nvim_buf_get_name(other) .. ' did not reattach after ' .. what)
        end
    end
    if alone_detached then
        fail('unrelated clice detached during ' .. what)
    end
    local kept = client_of(alone)
    if not kept or kept.id ~= alone_id or kept:is_stopped() then
        fail('unrelated clice was affected by ' .. what)
    end
    local all = vim.lsp.get_clients { name = 'clice', _uninitialized = true }
    if #all ~= 2 then
        fail(('expected 2 clice clients after %s, found %d'):format(what, #all))
    end
    sync(alone)
end

if scenario.configurations then
    local configurations = scenario.configurations
    local function active()
        return request(buf, 'clice/listConfigurations', { uri = uri }).active
    end
    if active() ~= configurations.active then
        fail('the active configuration is ' .. active() .. ', expected ' .. configurations.active)
    end
    step('switch configuration to ' .. configurations.switch)
    vim.ui.select = function(offered, _, on_choice)
        on_choice(vim.iter(offered):find(function(name)
            return name == configurations.switch
        end))
    end
    local before = client_of(buf).id
    vim.cmd.LspCliceSwitchConfiguration()
    restarted(before, 'restart under ' .. configurations.switch)
    sync(buf)
    if active() ~= configurations.switch then
        fail('the restarted clice runs ' .. active() .. ', expected ' .. configurations.switch)
    end
end

-- A saved clice.toml makes clice ask to be restarted: only that client
-- restarts and reattaches its buffers.
step 'save clice.toml'
local before = client_of(buf).id
local file = assert(io.open(fixture_dir .. '/clice.toml', 'a'))
file:write '\n# edited\n'
file:close()
restarted(before, 'restart after clice.toml changed')

vim.api.nvim_del_autocmd(watch_alone)

local function stop_all()
    for _, client in ipairs(vim.lsp.get_clients { name = 'clice', _uninitialized = true }) do
        if not client:is_stopped() then
            client:stop()
        end
    end
    wait(60000, function()
        return #vim.lsp.get_clients { name = 'clice', _uninitialized = true } == 0
    end, 'stop of clice')
end

step 'shutdown'
stop_all()

-- Verify `.git`-only root handling once the fixture clients have stopped:
-- cold start of a pure `.git` project, reuse of a `.git`-only dependency,
-- separation of a `.git` + `build/compile_commands.json` project, and exact
-- root matching even when another project client precedes the pure `.git`
-- client in `lsp.client._all`.
if fixture_name == '01_hello_world' then
    local function root_uri(client)
        return client.workspace_folders and client.workspace_folders[1] and client.workspace_folders[1].uri
    end

    local function preserve_logs(proj, label)
        local src = proj .. '/.clice/logs'
        local copied = 0
        if vim.fn.isdirectory(src) == 1 then
            local dst = fixture_dir .. '/.clice/logs/extra/' .. label
            vim.fn.mkdir(dst, 'p')
            for session, kind in vim.fs.dir(src) do
                if kind == 'directory' then
                    vim.fn.mkdir(dst .. '/' .. session, 'p')
                    for file, fkind in vim.fs.dir(src .. '/' .. session) do
                        if fkind == 'file' then
                            assert(vim.uv.fs_copyfile(src .. '/' .. session .. '/' .. file, dst .. '/' .. session .. '/' .. file))
                            copied = copied + 1
                        end
                    end
                end
            end
        end
        if copied == 0 then
            fail('no server logs written under ' .. src)
        end
    end

    local git_proj = vim.fn.tempname()
    vim.fn.mkdir(git_proj .. '/.git', 'p')
    git_proj = vim.uv.fs_realpath(git_proj) or git_proj
    table.insert(temp_dirs, git_proj)
    vim.fn.writefile({ 'int git_main() { return 0; }' }, git_proj .. '/main.cpp')
    vim.fn.writefile({ 'int git_other() { return 1; }' }, git_proj .. '/other.cpp')

    local cmake_proj = vim.fn.tempname()
    vim.fn.mkdir(cmake_proj .. '/.git', 'p')
    cmake_proj = vim.uv.fs_realpath(cmake_proj) or cmake_proj
    table.insert(temp_dirs, cmake_proj)
    vim.fn.mkdir(cmake_proj .. '/src', 'p')
    vim.fn.mkdir(cmake_proj .. '/build', 'p')
    local cmake_src = cmake_proj .. '/src/app.cpp'
    vim.fn.writefile({ 'int cmake_app() { return 0; }' }, cmake_src)
    vim.fn.writefile({
        vim.json.encode {
            {
                directory = cmake_proj,
                arguments = { 'clang++', '-std=c++20', '-fsyntax-only', cmake_src },
                file = cmake_src,
            },
        },
    }, cmake_proj .. '/build/compile_commands.json')

    step 'cold start pure .git project beside a rootless file'
    vim.cmd.edit(vim.fn.fnameescape(outside()))
    local rootless = vim.api.nvim_get_current_buf()
    wait(60000, function()
        return client_of(rootless) ~= nil
    end, 'clice attached to rootless file')
    sync(rootless)

    vim.cmd.edit(vim.fn.fnameescape(git_proj .. '/main.cpp'))
    local git_buf = vim.api.nvim_get_current_buf()
    wait(60000, function()
        return client_of(git_buf) ~= nil
    end, 'clice attached to pure .git project')
    local git_client = client_of(git_buf)
    if git_client.id == client_of(rootless).id then
        fail 'pure .git project joined rootless clice'
    end
    if root_uri(git_client) ~= vim.uri_from_fname(git_proj) then
        fail('pure .git project root was ' .. tostring(root_uri(git_client)))
    end
    sync(git_buf)

    step '.git-only dependency joins pure .git project'
    vim.cmd.edit(vim.fn.fnameescape(outside_in_git()))
    local ext_buf = vim.api.nvim_get_current_buf()
    wait(60000, function()
        return client_of(ext_buf) ~= nil
    end, 'clice attached to .git-only dependency')
    if client_of(ext_buf).id ~= git_client.id then
        fail '.git-only dependency did not join pure .git project clice'
    end
    sync(ext_buf)

    step '.git project with build/compile_commands.json starts its own clice'
    vim.cmd.edit(vim.fn.fnameescape(cmake_src))
    local cmake_buf = vim.api.nvim_get_current_buf()
    wait(60000, function()
        return client_of(cmake_buf) ~= nil
    end, 'clice attached to cmake project')
    local cmake_client = client_of(cmake_buf)
    if cmake_client.id == git_client.id then
        fail 'project with build/compile_commands.json wrongly joined pure .git project'
    end
    if root_uri(cmake_client) ~= vim.uri_from_fname(cmake_proj) then
        fail('cmake project root was ' .. tostring(root_uri(cmake_client)))
    end
    sync(cmake_buf)

    -- Restart the pure `.git` client so its id exceeds `cmake_client.id` and
    -- `pairs(lsp.client._all)` visits `cmake_client` first when opening
    -- another file under `git_proj`.
    step 'restart pure .git client behind cmake client'
    local old_git_id = git_client.id
    local restart = git_client.restart or git_client._restart
    restart(git_client, git_client.exit_timeout)
    wait(60000, function()
        local clients = vim.lsp.get_clients { bufnr = git_buf, name = 'clice' }
        return #clients == 1 and clients[1].id ~= old_git_id and clients[1].initialized
    end, 'restart of pure .git clice')
    git_client = client_of(git_buf)
    if git_client.id <= cmake_client.id then
        fail(('expected restarted .git client id (%d) > cmake client id (%d)'):format(git_client.id, cmake_client.id))
    end
    sync(git_buf)

    step 'second file in pure .git project stays on its own client'
    vim.cmd.edit(vim.fn.fnameescape(git_proj .. '/other.cpp'))
    local git_other_buf = vim.api.nvim_get_current_buf()
    wait(60000, function()
        return client_of(git_other_buf) ~= nil
    end, 'clice attached to second file in pure .git project')
    if client_of(git_other_buf).id ~= git_client.id then
        fail 'second file in pure .git project attached to wrong client'
    end
    sync(git_other_buf)

    stop_all()
    preserve_logs(git_proj, 'git_proj')
    preserve_logs(cmake_proj, 'cmake_proj')
end

cleanup_temp_dirs()

io.stdout:write('PASS: ' .. fixture_name .. '\n')
