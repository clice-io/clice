module clice:settings.rules;

import :command.edit;
import :compile.compilation;
import :feature.include_cleaner;
import :index.database;
import :settings.settings;
import :support.prelude;
import :vfs.path;

namespace clice {

/// The rules-applied edits of a set of files: every matching active rule
/// once, its removes before its appends, layer by layer from the lowest
/// (SettingsLayer), each layer's in declaration order; the toolchain query
/// as the first of them in the rules' order (Rules) to say decides.
struct Edits {
    std::vector<CommandEdit> edits;
    bool query_toolchain = true;

    bool empty() const {
        return edits.empty() && query_toolchain;
    }

    CommandEdits options(ExtraArgs extra = {}) const {
        return {.edits = edits, .extra = extra, .query_toolchain = query_toolchain};
    }
};

/// The directories the default-command rules cover sources under, none
/// inside another, the project's root they lie in, and the cache directory
/// a walk of them skips.
struct SourceWalk {
    llvm::SmallVector<CanonicalPath> roots;

    CanonicalPath project_root;

    /// The roots of rules with patterns: a file there may be covered
    /// whatever its suffix (a forced language), elsewhere only one
    /// clang recognizes.
    llvm::SmallVector<CanonicalPath> patterned;
    CanonicalPath cache_dir;
};

/// The rules of the configuration files under one configuration: which a
/// file matches, how they edit its command, whether it is indexed, linted
/// and formatted, which default command covers it, which databases it
/// compiles from in what order, and which index database the
/// configuration's build reads — the one place that knows rule priority.
/// Their order is the settings' (Settings::rules): a higher layer's first,
/// each layer's in declaration order. A view of the settings it was made
/// over, which outlive it unchanged.
class Rules {
public:
    /// The rules of `settings` under `configuration` — a declared tag, or
    /// empty when the rules declare none (see choose_configuration) — for
    /// the project at `root`.
    Rules(const Settings& settings, CanonicalRef root, llvm::StringRef configuration);

    /// The configuration tag every tagged rule is checked against; empty
    /// when the rules declare none.
    llvm::StringRef configuration() const {
        return tag;
    }

    /// The active rules matching `path`, in order.
    llvm::SmallVector<const CompiledRule*> matching(const RulePath& path) const;

    /// Whether an active rule declares a command source — a database or a
    /// default command. Declared sources turn automatic discovery off.
    bool declares_sources() const {
        return declares;
    }

    /// The databases the active rules declare, in order, each
    /// once. Empty when no rule declares one — discovery's cue.
    llvm::SmallVector<Spelling> declared_databases() const;

    /// The databases `path` compiles from as the rules declare them, in
    /// priority order: those of the active rules matching it, then those of
    /// the other active rules, each in order.
    llvm::SmallVector<const Spelling*> database_order(const RulePath& path) const;

    /// The databases discovery leaves to the rules: those of the active
    /// rules — and, while they declare sources, of the inactive ones too,
    /// which hide a registered database instead of leaving it to discovery.
    llvm::SmallVector<const Spelling*> hiding_databases() const;

    /// The edits the rules matching any of `paths` contribute (Edits).
    Edits edits(llvm::ArrayRef<RulePath> paths) const;

    /// The first matching active rule declaring a default command.
    const CompiledRule* default_rule(const RulePath& path) const;

    /// Whether the background index compiles a file as a unit of its own:
    /// `background_index` (Rule).
    bool indexable(const RulePath& path) const;

    /// Whether `clice lint` checks a file and the editor runs clang-tidy on
    /// it: it sits inside the project root and `lint` (Rule) does not keep
    /// it out.
    bool lintable(const RulePath& path) const;

    /// Whether `clice format` formats a file: it sits inside the project root
    /// and `format` (Rule) does not keep it out.
    bool formattable(const RulePath& path) const;

    /// Whether an open file reports unused `#include` directives: inside the
    /// project root (when there is one), rule `unused_includes` overriding
    /// `[diagnostics.include_cleaner] unused`.
    bool unused_includes(const RulePath& path) const;

    /// Whether an open file reports missing direct `#include` directives:
    /// inside the project root (when there is one), rule `missing_includes`
    /// overriding `[diagnostics.include_cleaner] missing`.
    bool missing_includes(const RulePath& path) const;

    /// Effective include-cleaner configuration for an open file.
    feature::IncludeCleanerConfig include_cleaner(const RulePath& path) const;

    /// How an open file is served: `readonly` (Rule).
    ReadonlyMode readonly(const RulePath& path) const;

    /// Whether a header compiles on its own as the rules say; nullopt when
    /// none says (Rule::self_contained).
    std::optional<bool> self_contained(const RulePath& path) const;

    /// Whether an open file shows what its other contexts compile in the
    /// code its own skips: `other_contexts` (Rule).
    bool other_contexts(const RulePath& path) const;

    /// What the active rules say about function bodies, for the compiles
    /// to decide by the files they read.
    FunctionBodyRules function_body_rules() const;

    /// Whether no compile skips a function body: the first rule saying
    /// anything of `skip_function_body` for every file says false, and no
    /// rule before it says true for some.
    bool parses_every_body() const;

    /// Whether the background index compiles any unit: no rule for every
    /// file says `background_index = false` before a rule for some files
    /// says true.
    bool indexes_any() const;

    /// The first matching active rule setting `field`, which decides it for
    /// `path`; null when none does, and the default decides.
    template <typename T>
    const CompiledRule* deciding(const RulePath& path,
                                 std::optional<T> CompiledRule::* field) const {
        for(auto* rule: active) {
            if((rule->*field).has_value() && rule->matches(path)) {
                return rule;
            }
        }
        return nullptr;
    }

    /// The active rules declaring a default command that can cover a file.
    llvm::SmallVector<const CompiledRule*> covering() const;

    /// What a default-sources enumeration walks; no roots when no active
    /// rule covers sources.
    SourceWalk source_walk() const;

    /// The real paths that the databases of the active rules resolving
    /// symlinks (Rule::resolve_symlinks) resolve to now, one per line; empty
    /// when no active rule resolves them.
    std::string resolved_databases() const;

    /// The index database the build reads, its databases `resolved`
    /// (resolved_databases): the configuration's own when nothing resolved;
    /// else the one of those real paths, or the own one of another
    /// configuration whose rules differ from these only in naming exactly
    /// those databases directly.
    index::DatabaseKey database_key(llvm::StringRef resolved) const;

private:
    /// The value of `field` the first matching active rule setting it
    /// gives; nullopt when none sets it.
    template <typename T>
    std::optional<T> first(const RulePath& path, std::optional<T> CompiledRule::* field) const;

    /// Whether a file sits inside the project root, when there is one, and
    /// `field` (else `fallback`) enables it.
    bool inside(const RulePath& path,
                std::optional<bool> CompiledRule::* field,
                bool fallback = true) const;

private:
    const Settings* settings;

    CanonicalPath root;

    std::string tag;

    /// The rules active under the configuration, in order.
    llvm::SmallVector<const CompiledRule*> active;

    bool declares = false;
};

}  // namespace clice
