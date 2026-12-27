module clice:command.toolchain;

import :command.argument;
import :command.search_config;
import :command.table;
import :command.toolchains.clang;
import :support.failure;
import :support.prelude;
import :vfs.file_system;
import :vfs.file_table;

namespace clice {

/// How Toolchain::warm runs its queries.
struct WarmOptions {
    /// They retry failed ones, whose failures were reported then.
    bool retry = false;
};

constexpr bool is_std_module_name(llvm::StringRef name) {
    return name == "std" || name == "std.compat";
}

/// One standard library module (`std` or `std.compat`) from a toolchain
/// manifest (P3286) or MSVC toolset layout.
struct StdModuleEntry {
    std::string logical_name;

    std::string source_path;

    std::vector<std::string> include_dirs;

    std::vector<std::string> system_include_dirs;

    std::vector<std::string> defines;

    std::vector<std::string> undefines;
};

/// Standard library modules (`std`, `std.compat`) provided by a toolchain.
struct StdModuleManifest {
    std::vector<StdModuleEntry> modules;

    const StdModuleEntry* find(llvm::StringRef name) const {
        auto it = ranges::find(modules, name, &StdModuleEntry::logical_name);
        return it != modules.end() ? &*it : nullptr;
    }

    bool empty() const {
        return modules.empty();
    }
};

/// Resolves driver-level commands into full cc1-level configurations by
/// querying the compiler driver, in two layers:
///
///   - Query layer: keyed by (driver, input language, the args that may
///     change the driver's job, and — only for cwd-sensitive commands — the
///     directory). One query per unique key finds the cc1 job the driver
///     runs; its frontend (see Frontend) and failures (with a retry
///     cooldown) are cached. User-content flags (-I, -D, ...) never affect
///     the query.
///
///   - Synthesis layer: keyed by (command, input). The query's frontend with
///     the command's own user content re-attached.
class Toolchain {
public:
    using ResolvedID = std::uint32_t;

    /// `failed_retry` bounds the negative cache: a failed key is retried
    /// once the cooldown passes, so a transient driver failure — an upgrade
    /// replacing the binary mid-stat, a full tmpfs — cannot poison the key
    /// for the rest of the session.
    Toolchain(CommandTable& commands,
              FileTable& files,
              chrono::steady_clock::duration failed_retry = chrono::seconds(30));
    ~Toolchain();

    /// A command resolved for one input language.
    struct ResolvedCommand {
        ResolvedID id;

        /// Why the compiler could not be queried, which leaves `id` clang's
        /// own driver's reading of the command; empty when it answered.
        std::string query_failure;
    };

    /// Resolve a command for one input language. Blocks on a driver spawn on
    /// query miss; hits are lookups. A compiler that cannot be queried is
    /// read as a rule's `query_toolchain = false` reads it, by clang's own
    /// driver; an error only when that driver cannot read the command
    /// either.
    std::expected<ResolvedCommand, std::string> resolve(CommandID id, InputKind input);

    /// Pre-query in parallel, deduplicated by query key, running as many
    /// drivers at once as the process has CPUs. Blocks until all unique
    /// queries complete.
    void warm(llvm::ArrayRef<CommandRef> refs, WarmOptions options = {});

    /// A compile argv and how the command came to it.
    struct RenderedCommand {
        std::vector<const char*> argv;

        /// ResolvedCommand::query_failure of the resolution `argv` renders.
        std::string query_failure;

        /// The files the compiles of `argv` do not see.
        vfs::HiddenFiles hidden;
    };

    /// Render the full compile argv for a ref, naming the input `path`:
    /// resolve the command through the toolchain (query cached; may spawn
    /// the driver once per unique toolchain key) and render at cc1 level;
    /// when even clang's own driver cannot read the command, degrade to
    /// the driver-level render.
    RenderedCommand render(const CommandRef& ref,
                           llvm::StringRef path,
                           const RenderOptions& opts = {});

    /// The driver command clang's own driver reads in place of the compiler
    /// of `ref` (read_as_clang), naming the input `path`: what `clice
    /// command` shows of a command whose compiler could not be queried, and
    /// the compile's last resort when that driver builds no job.
    std::vector<const char*> render_for_clang(const CommandRef& ref,
                                              llvm::StringRef path,
                                              const RenderOptions& opts = {});

    /// Header search configuration of a ref, extracted from the resolved
    /// (cc1) command — memoized — else from the driver-level command.
    SearchConfig search_config(const CommandRef& ref);

    /// Drop cached search configurations (e.g. after a directory symlink
    /// retargets, changing search-directory deduplication).
    void clear_search_configs() {
        search_configs.clear();
    }

    /// Standard library modules (`std`, `std.compat`) provided by the
    /// toolchain of `ref`, probed on demand and cached per toolchain.
    const StdModuleManifest& std_modules(const CommandRef& ref);

    /// Synthesize a command in `commands` building `entry` compatibly with `ref`.
    CommandID std_module_command(const CommandRef& ref, const StdModuleEntry& entry);

    std::string query_key_for(CommandID id, InputKind input) {
        return query_key(id, input).key;
    }

    void set_failed_retry(chrono::steady_clock::duration retry) {
        query_policy.cooldown = retry;
    }

    /// Whether the compiler's last query for the command failed, which
    /// leaves it read by clang's own driver.
    bool query_failed(CommandID id, InputKind input);

    /// Ask again every compiler whose driver was missing and whose cooldown
    /// has passed: whether a compiler that had failed answered since the
    /// last call, here or on a resolve. A driver that ran and failed is asked
    /// again only when a command needs it: a hung one would stall the caller.
    bool retry_failed();

private:
    struct QueryKey {
        std::string key;
        bool cwd_sensitive = false;
    };

    QueryKey query_key(CommandID id, InputKind input);

    /// The query argv: driver (+ subcommand) + non-user-content args, with
    /// the input slot position recorded for the temp-file insertion.
    struct QueryArgv {
        std::vector<const char*> argv;
        std::size_t slot = 0;
    };

    QueryArgv query_argv(const Command& command);

    static std::string query_cwd(llvm::StringRef wanted);

    /// What a query's job sets up, shared by every command of its key.
    struct Frontend {
        /// The program of the job.
        const char* driver = nullptr;

        /// The job's arguments as clice's frontend takes them.
        llvm::ArrayRef<Arg> args;

        /// Where among `args` those the command's -Xclang options pass on
        /// start; `args.size()` for none.
        std::size_t forwarded = 0;

        /// The job's resource directory, whose builtin headers the command's
        /// own paths may name too.
        llvm::StringRef job_resource_dir;

        /// The directories of another compiler's builtin headers the job
        /// keeps behind clang's own (GCC's, another clang's), as `args`
        /// names them.
        std::vector<llvm::StringRef> shadowed;

        /// What the job's compiles do not see of the `shadowed` directories:
        /// the headers clang has as well, which clang's stand in for, and
        /// further down the search list the copies that compiler never
        /// reaches. Null when the job keeps none.
        std::shared_ptr<const vfs::HiddenFiles> hidden;
    };

    /// A synthesized full compile configuration, self-contained: rendering
    /// it needs no trip back to the source command.
    struct Resolved {
        /// The query's frontend, whose driver and shadowed directories it
        /// keeps; `queries` never moves or drops one.
        const Frontend* frontend = nullptr;

        /// Frontend-level args (cc1): render as `driver -cc1 <args>`.
        llvm::ArrayRef<Arg> args;

        /// The frontend's hidden files, also under the spelling the
        /// command's own search directories give their directories.
        std::shared_ptr<const vfs::HiddenFiles> hidden;
    };

    const Resolved& resolved(ResolvedID id) const {
        return resolved_configs[id];
    }

    /// The frontend of a query's job (the program, -cc1, its arguments),
    /// queried for `command` or another command of its key: what only the
    /// query asked for goes (its action, input and outputs),
    /// and so does what clice's frontend cannot take — flags our cc1 does
    /// not know, codegen flags, warnings it does not know, CPU and ABI names
    /// clang's target does not know. Another clang's builtin headers go
    /// behind ours.
    Frontend frontend(const Job& job, const Command& command);

    /// The frontend with the command's own user content re-attached.
    ResolvedID synthesize(CommandID id, const Frontend& query);

    /// The command read by clang's own driver in place of a compiler that
    /// could not be queried (`failure` says why), as a rule's
    /// `query_toolchain = false` reads it.
    std::expected<ResolvedCommand, std::string> read_unqueried(CommandID id,
                                                               InputKind input,
                                                               std::string failure);

    /// What the query caches say about a (command, input) key: a live
    /// query, a failure still cooling down, or the query to run. A
    /// cooled-down failure stays until the query commits.
    struct QueryAdmission;
    QueryAdmission admit_query(CommandID id, InputKind input);

    /// Commits the result of the query for the command `id`: the job's
    /// frontend into the query cache, a failure into the negative cache with
    /// its time and whether its driver was missing.
    void commit_query(llvm::StringRef key,
                      CommandID id,
                      InputKind input,
                      const std::expected<Job, std::string>& job,
                      bool missing);

private:
    CommandTable& commands;

    FileTable& files;

    /// Query layer: key → the frontend its job sets up.
    llvm::StringMap<Frontend> queries;

    /// Negative cache: keys whose query failed, the error message as the
    /// record's cause. Avoids re-spawning the same failing driver query for
    /// every file that shares the key (see clangd's SystemIncludeExtractor
    /// for precedent); a key is queried again once query_policy's cooldown
    /// passes, by the command and language it failed for (retry_failed).
    struct FailedQuery {
        FailureRecord record;

        CommandID command = invalid_command;

        InputKind input;

        /// Its driver was not found: a compiler installed later answers.
        bool missing = false;
    };

    llvm::StringMap<FailedQuery> failed;

    /// The failed keys that answered since, and how many of them
    /// retry_failed reported.
    std::size_t answered_late = 0;
    std::size_t reported_late = 0;

    FailurePolicy query_policy;

    /// Synthesis layer: (command, input language) → resolved entry.
    llvm::DenseMap<std::pair<std::uint32_t, const char*>, ResolvedID> synth_cache;

    std::vector<Resolved> resolved_configs;

    llvm::DenseMap<std::uint32_t, SearchConfig> search_configs;

    using StdModuleKey = std::pair<std::uint32_t, const char*>;

    llvm::DenseMap<StdModuleKey, StdModuleManifest> std_module_cache;

    llvm::DenseMap<StdModuleKey, FailureRecord> std_module_failed;
};

}  // namespace clice
