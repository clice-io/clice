---
name: cpp-style
description: Read before writing, modifying or reviewing any C++ code — redundancy (the rule we care most about), modules and files, errors and defense, async, logging, naming, words, templates, lambdas, API preferences.
---

# clice C++ Coding Style

## Redundancy Is a Defect

This is the convention we care most about. Redundant code is not a style
nit — it actively misleads: every guard implies the guarded state can
occur, every branch implies it can be taken, every parameter implies a
caller needs it. When that implication is false, the reader wastes time
defending against ghosts.

- **Every branch must be reachable.** Before adding a guard or fallback,
  prove the state can actually occur — construct the input that hits it.
  If you can't, don't write it.
- **No speculative generality.** No parameters, options, hooks, or
  abstraction layers for hypothetical future callers. Add them when the
  second real caller arrives.
- **One way to do each thing.** Don't leave an old path alive next to its
  replacement "just in case" — migrate all callers and delete it in the
  same change.
- **Re-read after every change.** Fold constant conditions, unnecessary
  variables, redundant branches, `else` after `return`, and trivial
  wrappers. Review each new helper against its callers. Inline a short
  operation used once unless its name hides a substantial decision.
  Keep a repeated operation local when only one function needs it and
  extraction would add more argument passing than clarity. A small
  duplicate is preferable to an abstraction that explains nothing.
- **Delete, don't comment out.** Git history is the archive.
- **One behavior difference is one options field.** Two behaviors of the
  same logic are selected by a boolean in an options struct
  (`SemanticsOptions{.all_files = true}`), not by a subclass, a dummy
  collaborator, or a parallel code path.
- **Cross-cutting invariants get a single writer.** Accounting, budgets,
  ownership and visibility guarantees live in one type whose methods are the
  only transitions and whose doc comment lists the invariants; before coding,
  grep every site the invariant touches and funnel them through one helper
  so a missing site is discoverable. Per-site patches never catch up with a
  reviewer who re-derives the invariant from the whole diff.

## Files & Organization

- clice is one C++20 module, `clice`. An interface is a partition,
  `<stem>.cppm` beside its source, named after its layer and then what it
  is — usually its path under `src/` (`module clice:vfs.path;`,
  `unittests.*` under `unittests/`); `pixi run check-layers` checks the
  layer. A part grown into a directory keeps its interface there under the
  part's own name (`feature/hover/hover.cppm` is `feature.hover`), beside
  its implementation units and the internal partitions they share
  (`feature.hover.card`). Sources are implementation units `.cpp`, entry
  points `.cc` (`clice.cc`, `src/driver/*.cc`).
- A module unit opens with its module declaration, then one
  `import :<partition>;` per partition it names. The partition
  `:support.prelude` imports `std.compat`, the C library's names past it
  (`libc`) and the third-party module (`modules/`), and gives the namespaces
  clice writes their short names in `clice` — `ranges`, `views`, `chrono`,
  `this_thread`, `ipc`, `lsp`, `protocol`, `codec`, `json`, `fs`, `sys`,
  `async`, `cli`, `meta`, `zest`. The primary interface
  (`src/module.cppm`) re-exports it, which brings it to every implementation
  unit; every partition imports it. Code inside `clice` writes those names
  (`ranges::sort`, `protocol::Range`, `async::task`), never `std::ranges::`
  or `kotatsu::ipc::protocol::`, and no file declares them again.
- No module carries a macro: every compilation force-includes
  `support/macros.h`, which holds clice's own after including the
  libraries' (`modules/macros.h`). A unit opens a global module fragment
  (`module;`) only for a header no module carries, a platform header.
- `.h` is left for what a module cannot carry — macros (`support/macros.h`)
  and platform headers — with `#pragma once`, never include guards.
- File names are `snake_case`.
- Every file sees the names of all it imports: a file-local helper can
  clash with a name of another partition or lose overload resolution and
  ADL to a library function (`llvm::join`) no header used to bring in.
- File-local helpers: a single one is `static`; a cluster of them goes in
  one anonymous namespace.

## Data & Types

- `struct` by default, even for types with methods. `class` only when
  there is a real invariant that private access protects.
- `enum class` with an explicit underlying type (e.g. `: std::uint8_t`);
  document each enumerator with `///` when its meaning is not obvious.
- Prefer designated initializers (`{.field = value}`) for aggregate
  construction.
- West const: `const T&`, never `T const&`.
- A class lays out its public members first, then its private member
  functions under one `private:`, then its data members under a second
  `private:` — functions and fields never interleave. Data members stand
  one blank line apart, each one's comment on the lines above it, never
  trailing it.

## Errors, Exceptions & Defense

- The project builds with `-fno-exceptions -fno-rtti`: no
  `throw`/`try`/`catch`, no `dynamic_cast`/`typeid`. Polymorphic
  inspection uses `llvm::isa<>` / `cast<>` / `dyn_cast<>`.
- Fallible synchronous operations return `std::expected<T, E>` with `E` =
  `std::string` or `std::error_code`; async code uses kotatsu's outcome
  types. `llvm::Error` only where an LLVM API forces it.
- `assert` pins preconditions; impossible branches end in
  `std::unreachable()` — never `llvm_unreachable` (project convention).
- Invalid external input (broken source code, malformed requests)
  degrades gracefully — empty result, input passed through — it never
  crashes the server. But graceful degradation is not scattered null
  checks: per the redundancy rule, defend only against states that can
  occur. The Debug (ASan + assertions) test surface is the safety net.
- A gap a real workflow can reach that the maintainer accepted rather
  than fixed lives in the code, not on the board: `// LIMITATION:` where a
  fix would go, saying what goes wrong and who reaches it. `FIXME` is for
  what is still to be fixed. When a user hits a limitation, it becomes an
  issue again.

## Error Handling (control flow)

- Scope an error variable with an `if` init-statement when nothing after
  the `if` needs it: `if (auto result = foo(); !result.has_value())`.
- A type with `operator bool` needs no condition: `if (auto err = foo())`,
  never `if (auto err = foo(); err)`.
- When the success path needs the variable, declare it as a plain local
  and return early on the error — never an init-statement that forces the
  success path into an `else`.

## Concurrency & Async

- Async code is kotatsu coroutines (`async::task`, `co_await`) — no callback
  style. A public interface may stay synchronous and drive a coroutine
  internally when the caller has no event loop (see `Toolchain`).
- Review coroutine code by interleavings, not function by function: list
  every `co_await` suspension point, the events that can fire while it is
  suspended (crash, respawn, dispatch, cancellation, another coroutine
  resuming), and trace the shared state through each chain; then check that
  what the frame captured before suspending is still valid when it resumes.
  Bugs here are always cross-function interleavings; a function-level read
  finds none of them.
- Cancellation flows down the ownership tree through `task_group::cancel()`;
  tokens and sources exist only to cross an ownership boundary — the serve
  mode shutdown source in `MasterServer`, the batch commands' in
  `Lifetime` (`driver/run.cppm`). Graceful shutdown is not
  cancellation — kotatsu has no shield, a cancel cascades all the way down — so
  a shutdown is a cancellable serving phase bounded by `with_token`, then a
  non-cancellable drain that joins each task in order.
- `cancellation_token::wait()` completes by cancelling itself. Awaited
  directly inside `when_any` it propagates that cancellation into the parent
  frame and skips everything after the `co_await`; wrap it in `with_token`
  (which catches internally) or add `.catch_cancel()`.
- A wait on the clock for something that has an event passes or fails by
  the machine's load (`tests/README.md`, "Waiting and teardown"). Every timer —
  `async::sleep`, `async::with_timeout`, a timer's start, `sleep_for`, a
  request's timeout, a test's watchdog — has a comment right above it
  starting with `// Hang detection: <why>` (a bound only a hang reaches),
  `// Time is the feature: <why>` (a debounce, a grace period, a pace) or
  `// No event: <why>` (what nothing announces); `pixi run check-timers`
  checks it.

## Logging

- Log through the `LOG_TRACE` / `LOG_DEBUG` / `LOG_INFO` / `LOG_WARN` /
  `LOG_ERROR` macros (`std::format` syntax, source location captured
  automatically); `LOG_FATAL` logs and aborts, `LOG_ANOMALY` and
  `LOG_GUIDANCE` are the bug and user-setup channels, `LOG_PERF` the
  `[perf:<topic>]` measurement lines (all in `support/macros.h`). Never write to the outputs of
  `support/logging` directly, never print
  diagnostics to stdout/stderr.

## Naming Conventions

- **Variables, member fields, function names**: `snake_case`. Class member fields do NOT use any special suffix/prefix (no trailing `_`, no `m_` prefix).
- **Class names, template parameter names, enum names**: `PascalCase`. Exception: some class names also use `snake_case` — follow the existing style in the project.
- **Enum values**: `PascalCase`.
- **Acronyms stay uppercase in type names**: `LSPClient`, `TUIndex` — never `LspClient`, `TuIndex`.
- **A file-local type is named by its role in the file**, without the
  words of the file's own subject: in an anonymous namespace,
  `FoldingRangeCollector` in `folding_ranges.cpp` is `Builder`. A type that is the file's subject itself keeps
  its name (`Lexer` in `lexer.cpp`).
- **Nothing is a `Collector`**: the type producing the file's answer is a
  `Builder`; a visitor gathering nodes is a `<What>Finder`
  (`PackForwardFinder`), or is named by what it gathers (`SpelledNames`); a
  clang callback that only records what clang reports is a `<What>Recorder`
  (`CompilationUnit::DiagnosticRecorder`).
- **Overloads, not prefixes, tell one job's variants apart**: every
  conversion to the LSP form is a `to_protocol` overload (a second form of
  the same input is named by the form: `to_symbol_information`), and a feature's
  answer from the index is an overload of its answer from the AST
  (`semantic_tokens(SourceText&, …)` beside `semantic_tokens(CompilationUnit&,
…)`) — never `semantic_tokens_to_protocol` or `index_semantic_tokens`.
- Doc comments on declarations use `///`; the bar for when to write a
  comment at all is in AGENTS.md.

## Words to Use and Avoid

Identifiers and comments use plain words: the word a newcomer would guess
for the thing, not a metaphor or a rare word that needs a glossary
(verdict, envelope, ledger). One word means one thing across the codebase —
before naming, grep whether the word already means something else nearby,
and don't split one concept over two words. A name that its own doc comment
has to correct is the wrong name.

Words renamed out of the codebase; don't bring them back:

| Avoid                                                        | Say instead                                                                                                                                                                                                                                              |
| ------------------------------------------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| row / rows                                                   | an index record: `occurrence` / `relation`, else `entry`; a file's whole index data: `index` / `shard` / `variant`; a source line: `line`                                                                                                                |
| verdict                                                      | `result` / `decision`, whichever the site is                                                                                                                                                                                                             |
| claim                                                        | one word per site: `take`, `acquire`, `reserve`, `cover`, `report`                                                                                                                                                                                       |
| envelope                                                     | what it is: `TUIndexBlob`, the TU index, a container, a header                                                                                                                                                                                           |
| ledger                                                       | `table` / `list`                                                                                                                                                                                                                                         |
| wire (the serialized form)                                   | `serialized` / `encoded`; "in the protocol" for IPC                                                                                                                                                                                                      |
| settle                                                       | `finish` / `become idle`                                                                                                                                                                                                                                 |
| flavor                                                       | `kind` / `variant`                                                                                                                                                                                                                                       |
| land / landing (a result arriving)                           | `commit` / `merge` / `finish`                                                                                                                                                                                                                            |
| sweep                                                        | `pass` / `run` / `scan`; for cleanup, `remove`                                                                                                                                                                                                           |
| tier (an encoding choice)                                    | `encoding` (`MaskEncoding`); the search ranking's `NameRank::tier` stays                                                                                                                                                                                 |
| surface (verb), vouch for                                    | `report` / `show`, `guarantee` / `confirm`                                                                                                                                                                                                               |
| stamp outside `vfs`                                          | `version` / `generation`                                                                                                                                                                                                                                 |
| collector                                                    | `Builder` / `<What>Finder` / `<What>Recorder` (see Naming Conventions)                                                                                                                                                                                   |
| projection                                                   | what it is: a document's latest compile (`DocumentCompile`), a result computed from the index (the `SourceText` overloads of `semantic_tokens`), the LSP form; only the indexer's step from the semantic map to entries is a projection (`project_node`) |
| switch source header (the feature)                           | `counterparts`: the files a file pairs with; only the editor command keeps the action's name (`clice.switchSourceHeader`)                                                                                                                                |
| quarantine, barred                                           | the document's crash records (`Session`'s, one `FailureRecord` per request kind); a record `stops` its operation                                                                                                                                         |
| strikes                                                      | the failure count (`FailureRecord::count`)                                                                                                                                                                                                               |
| license (to retry)                                           | the retry a change or a save allows; the `Attempt` holding it                                                                                                                                                                                            |
| overtaken (an attempt)                                       | `crashed_meanwhile`; a task-graph attempt overtaken by new content keeps the word                                                                                                                                                                        |
| parked (crash records)                                       | nothing: the records live in the document's `Session` and end with it; a reply a test hook holds, or a waiter on an event, is still parked                                                                                                               |
| blaming (a PCH pair)                                         | a failure of its consumption (`pch_consume_failed`), a record with a cooldown policy                                                                                                                                                                     |
| evidence (kind)                                              | `feature::RequestKind`                                                                                                                                                                                                                                   |
| ticket (outside a request)                                   | a sequence number (`ReindexQueue`'s `seq`); `Ticket` is a request's hold on its buffer                                                                                                                                                                   |
| superseded (a blob)                                          | `previous`                                                                                                                                                                                                                                               |
| builder (of PCHs, modules)                                   | the PCH and PCM work (`Project::pch_work`, `Project::module_work`) in `project/graph/pch`, `project/graph/pcm`; what both share is `project/graph/precompiled`                                                                                           |
| TU run, unit run                                             | a unit's compile (`Project::compile_unit`, `UnitRequest`, `UnitResult`, `NodeKind::Unit`)                                                                                                                                                                |
| round (of a graph node, of the background index)             | a graph node's attempt (`Attempt`, `AttemptState`, `Result`); the background index's sweep over its queue is a pass (`BackgroundIndex::run_pass`); round-trip and rounding keep the word                                                                 |
| outcome                                                      | `result`, or the more exact word (`CompileStatus`, `CompilationUnit::status`); kotatsu's `outcome` types keep their name                                                                                                                                 |
| lend, lent, lender, lending (a command)                      | the borrowing side's words: the unit a command is borrowed from (`Candidate::from`, `borrowed_command`), the unit whose command a file borrows; a host's command a header compiles under is the host's                                                   |
| pump, engine (of the index)                                  | the background index (`BackgroundIndex`, `BackgroundIndex::run_pass`)                                                                                                                                                                                    |
| scheduling stack                                             | the project: it builds with the event loop and worker pool its owner gives it (`Project::loop`, `Project::pool`)                                                                                                                                         |
| pending table                                                | `ReindexQueue`: the background index's queue with each unit's reason                                                                                                                                                                                     |
| debt (a reindex owed)                                        | `TakenReindex`, a reindex                                                                                                                                                                                                                                |
| command snapshot, listings                                   | `SavedMembers` (blob kind `Members`): which databases listed each file, and the provisional members; a unit's command is its index's `indexed_command`                                                                                                   |
| serving side (the project asking the server)                 | nothing: the project calls no server; it emits signals (`BackgroundIndex::on_attempt_finished`, `Project::on_index_changed`, `Project::on_metadata_changed`) and its owner hands it the open documents as data (`OpenFile`)                              |
| peers (other projects' queries)                              | `IndexQuery`: the open documents its owner hands it (`OpenBuffer`, `IndexQuery::reading`), the other projects it asks (`IndexQuery::asking`, `asked`, `gather`)                                                                                          |
| family (of graph nodes)                                      | kind (`NodeKind`)                                                                                                                                                                                                                                        |
| artifact (a PCH or PCM)                                      | precompiled (`Precompiled`, the PCH and PCM records; the blob key `artifacts` stays: persisted)                                                                                                                                                          |
| superseded (a unit's index)                                  | outdated, `mark_outdated`                                                                                                                                                                                                                                |
| sentinel (the graph's node for an import no module provides) | unresolved import (`unresolved_import`)                                                                                                                                                                                                                  |
| retire, retirement (a unit leaving the build)                | dropped: the build stopped compiling it (`Project::update_members`)                                                                                                                                                                                      |
| enterings                                                    | `include_chains`: every place a unit's compile enters a header, by its include tree                                                                                                                                                                      |
| probe (a header compiled alone, a `__has_include` lookup)    | the self-containment check; a `__has_include` `check`                                                                                                                                                                                                    |
| header mode                                                  | the self-containment check's result (`SelfContainment`, `Hosting::self_containment`)                                                                                                                                                                     |
| trial (a header compiled alone)                              | the self-containment check (`SelfContainment`); the precompiled records' `trials` key keeps its spelling                                                                                                                                                 |
| lexical chain (the chain a header's context is cut along)    | nothing: a chain comes from the host's include tree; the lexical scan only finds the candidate hosts                                                                                                                                                     |
| standalone header (indexed on its own)                       | nothing: only the project's units are indexed, a header through the units reading it                                                                                                                                                                     |
| workspace (one project or its root)                          | `project`, `project root` (`Settings::project_root`); "workspace" is only what the editor opens, its folders; the `--workspace` flag and `${workspace}` and `${workspace_id}` in clice.toml keep their spelling                                          |
| bootstrap, loading a project                                 | `Project::open` with its `OpenOptions`; a `Project` owns the read side of its index (`index_query`, `freshness`), and a command-line run reads through the `OpenedProject` the driver opens                                                              |
| heir, retire (a project), weigh (the databases)              | `successor`, `stop`, `reload_databases`                                                                                                                                                                                                                  |
| pin, pinned (a context)                                      | `ContextChoice`, "choice" in prose; a choice that stops holding stays `inactive` (`MasterServer::ChoiceEntry`)                                                                                                                                           |
| config (what clice.toml holds)                               | `Settings` (`load_settings`, `project.settings`); "configuration" is only the build configuration a rule's tag names (debug, release), and "configuration file" the clice.toml that holds the settings                                                   |
| epoch (a document's compile)                                 | the AST node's generation (`TaskGraph::generation`): a compile is current while the one it ran at (`DocumentCompile::generation`) is the node's (`ServedProject::current`)                                                                               |
| hand over (an index)                                         | `send_index`                                                                                                                                                                                                                                             |
| escalate, escalation, investment (in an open document)       | whether the document is compiled (`ServedDocument::compiles`), from now on (`ServedProject::start_compiling`); otherwise only the index answers it                                                                                                       |
| routing a file to a project                                  | the project a file belongs to: `MasterServer::pick_owner`, `update_owners`; a route is only what answers a request (`pick_route`, `Route`)                                                                                                               |
| retire, retiring (a worker slot)                             | a scale-down (`scheduler::ScaleDown`, `WorkerPool::scale_down_worker`, `scaling_down`, `SlotState::ScaledDown`)                                                                                                                                          |
| dead (a worker slot)                                         | `GivenUp`: its crash budget ran out, and only its revival brings it back                                                                                                                                                                                 |
| probe (test instrumentation)                                 | the test hooks: `TestHooks` (`worker/test_hooks`), the server's test-only requests in `server/test_hooks.cppm`                                                                                                                                           |
| culprit, blame (a worker death)                              | the requests a death names (`WorkerDeath::named`); a request charged with a death                                                                                                                                                                        |
| preempted (a worker the pool killed)                         | `killed_on_purpose`; preempt is the scheduler asking a request to stop                                                                                                                                                                                   |

Domain words with one meaning each — use them only in that meaning:

- **spelling**: how a path is written — the anchored absolute path,
  `..` kept, handed only to the identity functions or to clang.
- **host**: the source file whose compile context a header borrows.
- **slot**: one worker's place in the worker pool.
- **stamp**: in `vfs` only, a file's change fingerprint (size + mtime +
  ctime).

## Templates, Type Traits & Concepts

- `std::remove_cvref_t<T>` only where `T` can be deduced as a reference:
  a forwarding reference `T&&`. `T`, `T&` and `const T&` parameters,
  class template parameters and return types never deduce one.
- A type trait is a variable template specialized directly
  (`template<> inline constexpr bool is_my_type_v<MyType> = true;`), never
  a variable template wrapping a class template's `::value`.
- A concept over a trait uses `T` as is (`concept MyTrait = is_my_type_v<T>;`)
  unless it deliberately sees through references and cv-qualifiers; the
  caller passes the right type.

## String Literals

- Prefer C++11 raw string literals `R"(...)"` over escaped strings. Avoid `\"`, `\\`, `\n` in string literals when a raw literal is cleaner.

## Style

- Definitions stand one blank line apart, which clang-format leaves to the
  writer, so that a `KANNOTATE_TYPE` sits directly above the type it
  annotates, the type's doc comment above both.
- Prefer `[[maybe_unused]]` over `(void)` for intentionally unused variables or parameters.
- Arithmetic counters step with `x += 1` / `x -= 1`, in `for` heads too — never `++`/`--`; split fused forms like `if(++x > n)` into two statements. Iterators and other types without `+=` are exempt.

## Lambdas

- **Keep short operations near their uses.** Short callbacks, predicates
  and named local helpers are welcome. A few lines called several times
  within one function often read best as a local lambda. Capture mutable
  state explicitly where practical; use `[&]` only when the captures and
  their lifetimes are obvious nearby.
- **Do not bury algorithms in lambdas.** Extract recursive lambdas,
  nested named helpers and substantial multi-step logic. Review bodies
  over roughly 10–15 lines for extraction. A short callback required by
  an API may stay inside a helper.
- **Choose the smallest scope that fits.** Use a file-local function for
  an independent algorithm or a rule shared by different callers, placed
  near its users. For a short body, a signature as long as the body or
  several repeated context arguments usually means keep it local.
- **Group state only when it belongs together.** Use a small file-local
  `struct` when several operations maintain one invariant or a recursive
  traversal carries substantial state. Keep temporary state local to the
  operation that needs it.
- **Prefer named coroutine functions.** Make ownership across suspension
  explicit and check the lifetime of every borrowed argument and capture.

## Modern C++ Usage

- Use C++20/23 APIs whenever possible. Do NOT use `<iostream>` facilities (`std::cout`, `std::cin`, `std::cerr`, etc.). Also do NOT use C-style I/O (`printf`, `fprintf`, etc.).
- **Use `ranges` and `views` for clear single steps.** Prefer ranges
  algorithms over iterator pairs. Use member-pointer projections for
  direct member access (`ranges::contains(sites, anchor, &Site::file)`,
  `ranges::sort(items, {}, &Item::offset)`) and structured bindings for
  map entries (`for(auto& [_, value]: map)`). Keep short predicates
  inline when a projection does not fit.
- **Use loops for control flow.** For multi-level searches, early exits
  and mutation, write the traversal directly at the point of use. Avoid
  nesting predicate lambdas inside other algorithm predicates — turn one
  level into a loop. A simple `contains` or projected lookup inside a
  predicate is fine.
- **Simplify the whole expression.** Do not introduce a file-local
  helper merely to remove a lambda or satisfy a ranges preference;
  extract a search only when it earns an independent name under the
  lambda rules above.
- Range helpers come from the standard library, never LLVM's `STLExtras`: `ranges::contains` not `llvm::is_contained` (a set or map uses its own `.contains()`), `ranges::any_of` / `find_if` / `sort` not `llvm::`'s, `views::enumerate` / `zip` / `reverse` / `transform` not `llvm::enumerate` / `zip` / `reverse` / `map_range`. Only `llvm::concat` (C++26 in the standard) and `llvm::interleave` stay.
- Prefer LLVM's efficient data structures (e.g., `llvm::SmallVector`, `llvm::DenseMap`, `llvm::StringMap`, `llvm::StringRef`) over their `std` counterparts when appropriate.
- The operating system is reached through kotatsu: paths, files and directories through `fs` (`kotatsu::fs`), the environment, programs and processes through `sys` (`kotatsu::sys`), never `llvm::sys` or `std::filesystem`. LLVM stays where an interface takes its types — `llvm::vfs` for clang's file manager, a `llvm::MemoryBuffer` clang or the index adopts, filled from an `fs::File`. Crashes are `sys::on_crash`'s and the trace `sys::write_stacktrace`'s, never LLVM's signal handling: clang's outputs are not registered for removal on a crash, which would install LLVM's handlers over them.
- Where a token is, which file holds it and what comes before it are the compile's questions: code holding a `CompilationUnit` asks it (`written_at` / `seen_at` / `produced_at`, the ranges, `before`, `expansion_level`, the tokens), never clang's `SourceManager`, whose answers miss what the unit maps (the PCH's copy of the focus file, the NUL at a completion's point, a byte order mark, which clang's offsets count and the unit's do not). Each member's doc comment is its contract and a unit test holds it to it; a question the unit lacks is added there, with both. Helpers handed only a `Decl` or an `ASTContext` keep clang's offsets for clang's own buffers, under a comment starting `// Clang's offsets: <why>`; `pixi run check-offsets` checks it.

## Parameter Passing Preferences

- For string parameters, prefer `llvm::StringRef` > `std::string_view` > `const std::string&`.
- For array/span parameters, prefer `llvm::ArrayRef` > `std::span` > `const std::vector&`.
