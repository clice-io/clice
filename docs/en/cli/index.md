# Index

## Overview

`clice index` builds the persistent symbol index of a project ahead of time, so an editor session starts warm instead of indexing in the background while you work. It runs the same indexing pipeline as the server with a worker pool, and the two share one index per build configuration under `cache_dir`.

**Usage**: `clice index [--workspace <dir>] [--configuration <tag>] [--jobs <n>] [--json]`

One process writes the index of a project at a time. While an editor session has the project open, its server holds that role, so `clice index` asks the server to run the sweep and waits for the result instead of starting a worker pool of its own; the summary says so. A lock held by a process that cannot be asked (another `clice index`, a server of a different clice build) is waited for up to five seconds; still held then, it makes the command fail with the holder named — rerun it when that process is done. So does a server that does not answer within ten seconds.

The run is resumable: interrupting it with Ctrl-C or SIGTERM (what `timeout` and CI job limits send) saves the progress made so far, and the next invocation continues where it left off; only a second Ctrl-C quits at once without saving. Progress is also saved every five minutes, so a crash loses at most that much work. While it runs, a progress line goes to stderr every ten seconds whatever the log level; the final summary on stdout counts the indexed units, the file shards and symbols produced, lists every unit the run compiled with errors with its first error (its index holds what parsed), every unit that failed to index, and apart from those every unit that did not fit in memory even run alone, with the memory its worker reached; it names the session log directory. `--json` prints the same report as one JSON object instead, with every error of each unit that has them. Through a running server, the summary and its JSON name only the units that failed, those that did not fit among them. When the summary finds the index database damaged, it says so in place of the counts, and the database is discarded so that the next run rebuilds the index. The exit code is 0 for a complete index, 1 when some units failed or did not fit, part of the index could not be persisted, or the database was found damaged, 2 when nothing could be indexed (no project, no compilation database or no unit, an index database that cannot be loaded, worker processes that do not start) or the arguments do not parse, and 130 when interrupted.

## Pausing and resuming a running server

When compiling a project or running heavy tasks alongside an open editor, you can pause the server's background indexing without stopping the server:

- `clice index pause` cancels any in-flight background indexing pass on the running server (saving completed work and returning cancelled units to the queue), waits until background indexing is idle, and keeps it paused until resumed. File edits are still tracked in the queue while paused.
- `clice index pause -- <cmd...>` holds a pause lease on the running server while `<cmd...>` runs with inherited stdio, forwarding signals and the command's exit code. As soon as `<cmd...>` exits (or the wrapper is killed), the server detects the closed control connection and releases the lease automatically, restoring its previous state (resuming automatic indexing, or staying paused if manually paused or another lease is still held). When no server is running for the project, `<cmd...>` runs directly without error; if a running server is incompatible, does not answer, or cannot pause in time, the wrapper warns on stderr and runs `<cmd...>` without a pause lease.
- `clice index resume` clears manual pause on the running server and resumes automatic indexing once no pause leases remain.
- `clice index` connected to a manually paused server (with no active pause lease) runs a one-off indexing pass over the build, persists the result, and leaves the server in its paused state afterward. While a pause lease is held, `clice index` fails until the lease ends.

## Inspecting the index

The same command's operations read the persisted index without touching it. Each prints plain lines meant for a terminal or `grep`, and works while an editor session holds the index open.

- `clice index stats [--limit <n>]` prints what the index contains: the translation units and file shards, the byte split of the shard columns and of the stored records by kind, how symbols distribute by reference-file count and name length, how file shards distribute by variant count, and the largest shards. `--variants` appends one tab-separated line per file shard with its variant count, for comparing two runs.
- `clice index symbol <locator>` prints what the index records about the symbols a [locator](./query.md#locators) names: their kind, name and flags, the parent chain that spells the qualified name, a file defining them, else one declaring them, and per file how many definitions, declarations and references each has. A name names every symbol spelling it whole (`Box<int>`, `ns::Box<int>`) that `clice query` finds; an id names its symbol even when no file declares it, as with a macro defined on the command line.
- `clice index file <path>` prints a file's shard: the size and hash of the content it was built from, every variant with the translation units that contributed it, the relation counts by kind, and the file-local symbols whose identities live only in this file.
- `clice index unit <path>` prints a translation unit's manifest: when it was indexed, the variant it contributed to each file, and its include tree.

They exit with 0 when they print, 1 when the index holds no such symbol, file or unit, and 2 when the arguments do not parse or no index can be opened.

## Examples

### Building the Index

A run indexes every translation unit of the build, except those a rule keeps out.

<!-- BEGIN GENERATED ITEMS: index/batch -->

<!-- BEGIN CAPABILITY: supported -->

**Build the index**

Index every translation unit of the build, so an editor session starts warm

```case
tests/index/batch/01_build_the_index
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Keep units out of indexing**

A rule with `background_index = false` keeps its units out; they still compile when opened

Every file a compilation database lists is a unit, a header too: one the
build lists (as some generators do) compiles and indexes on its own, beside
the sources including it. A rule over `**/*.h` with `background_index = false` keeps
those out.

```case
tests/index/batch/02_keep_units_out
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Units that do not compile**

Indexing names each unit that compiled with errors, with its first error

Such a unit is indexed all the same: its index holds what parsed.

```case
tests/index/batch/05_compile_errors
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

### Beside a Running Server

While an editor's server holds the index, `clice index` hands it the work.

<!-- BEGIN GENERATED ITEMS: index/delegation -->

<!-- BEGIN CAPABILITY: supported -->

**Through a running server**

While an editor's clice server runs, `clice index` and `--fresh` ask it to index instead of indexing alongside it

```case
tests/index/delegation/01_running_server
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->
