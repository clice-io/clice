module clice;

import :command.database;
import :command.edit;
import :command.file_kind;
import :project.discovery;
import :project.project;
import :settings.rules;
import :support.logging;
import :syntax.dependency_graph;
import :vfs.file_system;
import :vfs.path;

namespace clice {

namespace {

/// The registered sources the rules hide from discovery
/// (Rules::hiding_databases).
llvm::SmallVector<SourceID, 4> hidden_sources(const Project& project) {
    llvm::SmallVector<SourceID, 4> hidden;
    for(auto* database: project.rules.hiding_databases()) {
        if(auto id = project.cdb.find_source(*database)) {
            hidden.push_back(*id);
        }
    }
    return hidden;
}

/// The recorded provisional members, by path.
std::vector<Fid> provisional_files(const Project& project) {
    auto files = ranges::to<std::vector<Fid>>(project.provisional.files());
    ranges::sort(files, {}, [&](Fid file) { return project.file_table.resolve(file); });
    return files;
}

/// The interned default command of `rule`, which runs from the project
/// root; nullopt when it is not a compile command.
std::optional<CommandID> command_of(Project& project, const CompiledRule& rule) {
    return project.written_commands.intern(Spelling(project.root), rule.default_command);
}

/// Whether the default command of `rule`, the first rule matching `path`
/// declaring one, compiles `path` as a unit: a C-family source by suffix
/// (never a header), or a file the rule singles out by pattern whose default
/// command forces a language (`-x c++` for an extensionless tool). A rule
/// without patterns applies to every file, so its forced language covers
/// only what clang recognizes — or the configuration file itself would
/// become a unit.
bool default_source(Project& project, const RulePath& path, const CompiledRule& rule) {
    auto identity = path.identity;
    if(is_source_path(identity)) {
        return true;
    }
    // A header is no translation unit of its own; a file clang has no
    // language for is one when its rule's command forces a source language
    // and a pattern singles it out, naming its suffix (`*.ino`) or the file
    // itself: one matching any name there (`src/**`) reaches CMakeLists.txt
    // and README.md too.
    if(suffix_type(identity) != clang::driver::types::TY_INVALID ||
       path::extension(identity) == ".cuh") {
        return false;
    }
    auto names = path.names();
    bool singled_out = ranges::any_of(rule.patterns, [&](const CompiledRule::Pattern& pattern) {
        return ranges::any_of(names, [&](llvm::StringRef name) {
            return pattern.glob.match(name) && !pattern.glob.match(name.str() + "~");
        });
    });
    if(!singled_out) {
        return false;
    }
    auto command = command_of(project, rule);
    if(!command) {
        return false;
    }
    auto forced = project.commands.forced_language(*command);
    return !forced.empty() && !forced.ends_with("-header");
}

/// Whether `rule`, the first rule matching `path` declaring a default
/// command, makes `path` a unit: its default command is a compile command
/// and compiles `path` as one.
bool default_unit(Project& project, const RulePath& path, const CompiledRule& rule) {
    return command_of(project, rule) && default_source(project, path, rule);
}

/// The files of a walk a default-command rule covers: C-family sources
/// (never headers) matching the rules' patterns.
void collect_covered_sources(Project& project,
                             llvm::ArrayRef<CanonicalPath> walked,
                             std::vector<Fid>& out) {
    auto rules = project.rules.covering();
    llvm::DenseSet<Fid> seen(out.begin(), out.end());
    for(auto& path: walked) {
        auto matched = project.rules.matching(path);
        if(!ranges::any_of(rules, [&](const CompiledRule* rule) {
               return ranges::contains(matched, rule);
           })) {
            continue;
        }
        auto* rule = project.rules.default_rule(path);
        if(!rule || !default_unit(project, path, *rule)) {
            continue;
        }
        auto file = project.file_table.intern(path);
        if(seen.insert(file).second) {
            out.push_back(file);
        }
    }
}

}  // namespace

bool Project::discovered(SourceID id) const {
    return !ranges::contains(hidden_sources(*this), id);
}

llvm::SmallVector<SourceID, 4> Project::source_order(Fid file) const {
    llvm::SmallVector<SourceID, 4> order;
    for(auto* database: rules.database_order(rule_path(file_table, file))) {
        if(auto id = cdb.find_source(*database); id && !ranges::contains(order, *id)) {
            order.push_back(*id);
        }
    }
    auto hidden = hidden_sources(*this);
    llvm::SmallVector<SourceID, 4> discovered;
    for(std::size_t i = 0; i < cdb.source_count(); i += 1) {
        auto id = SourceID(i);
        if(!ranges::contains(order, id) && !ranges::contains(hidden, id)) {
            discovered.push_back(id);
        }
    }
    // A vanished database keeps serving its entries, but one regenerated
    // elsewhere takes over the files both list.
    ranges::sort(discovered, {}, [&](SourceID id) {
        return std::pair(!cdb.present(id), discovery_rank(cdb.source_path(id)));
    });
    order.append(discovered);
    return order;
}

llvm::SmallVector<CompilationEntry, 2> Project::entries(Fid file) const {
    auto all = cdb.candidate_entries(file);
    if(all.empty()) {
        return {};
    }
    llvm::SmallVector<CompilationEntry, 2> result;
    for(auto id: source_order(file)) {
        for(auto& entry: all) {
            if(entry.source == id) {
                result.push_back(entry);
            }
        }
    }
    return result;
}

llvm::SmallVector<Candidate, 2> Project::candidates(Fid file) {
    llvm::SmallVector<Candidate, 2> result;
    for(auto& entry: entries(file)) {
        result.push_back(
            {.base = entry.command, .source = CommandSource::Database, .spelling = entry.spelling});
    }
    if(result.empty()) {
        if(auto it = external_std_modules.find(file); it != external_std_modules.end()) {
            for(auto id: it->second.commands) {
                result.push_back({.base = id, .source = CommandSource::Default});
            }
            return result;
        }
        if(auto id = default_command(file)) {
            result.push_back({.base = *id, .source = CommandSource::Default});
        } else if(auto* command = provisional.command(file)) {
            result.push_back(*command);
        }
    }
    return result;
}

std::optional<CommandID> Project::default_command(Fid file) {
    auto* rule = rules.default_rule(rule_path(file_table, file));
    return rule ? command_of(*this, *rule) : std::nullopt;
}

CommandID Project::fallback_command(CanonicalRef path) {
    // Every C++ spelling (.cc, .cxx, .C, .hh) gets clang++, and so do the
    // ambiguous .h and a name clang has no language for (`Widget`, a `.tcc`
    // body), which only an include ever reads; C and Objective-C get clang.
    namespace types = clang::driver::types;
    auto type = suffix_type(path);
    llvm::SmallVector<const char*, 8> arguments;
    if(path::extension(path) == ".cuh" || (type != types::TY_INVALID && types::isCuda(type))) {
        // Device-only pins the same device-side view NVCC-backed commands
        // default to, instead of whichever job the toolchain query happens
        // to pick from a two-sided compilation; a rule appending
        // --cuda-host-only still wins as the later flag.
        arguments = {"clang++", "-std=c++20", "-x", "cuda", "--cuda-device-only"};
    } else if(type != types::TY_INVALID && types::isCXX(type)) {
        arguments = {"clang++", "-std=c++20"};
    } else if(type == types::TY_CHeader || type == types::TY_INVALID) {
        // C++ by default, like clangd; -x forces TU semantics instead of a
        // precompiled-header job.
        arguments = {"clang++", "-std=c++20", "-x", "c++"};
    } else {
        arguments = {"clang"};
    }
    // Run from the file's own directory, like a compile nobody wrote down.
    return *written_commands.intern(Spelling(path.parent()), arguments);
}

Edits Project::rule_edits(Fid file, const Candidate& candidate) const {
    if(is_std_module(file)) {
        return {};
    }
    auto path_of = [&](Fid id, CommandSource source, llvm::StringRef spelling) {
        if(source == CommandSource::Database) {
            auto identity = file_table.resolve(id);
            return RulePath(identity,
                            spelling.empty() ? Spelling(identity) : Spelling::absolute(spelling));
        }
        return rule_path(file_table, id);
    };
    llvm::SmallVector<RulePath, 3> paths;
    for(auto& from: candidate.rules_from) {
        paths.push_back(path_of(from.file, from.source, from.spelling));
    }
    paths.push_back(path_of(file, candidate.source, candidate.spelling));
    return rules.edits(paths);
}

CommandRef Project::apply_rules(Fid file, const Candidate& candidate, ExtraArgs extra) {
    auto applied =
        edited_commands.apply(candidate.base, rule_edits(file, candidate).options(extra));
    // A header borrowing a command compiles as that command's unit does — a
    // `.h` as C++, not as a header job — and so does a file in its host; a
    // source in its own language, which borrowing only ever matches or
    // crosses between C++ and its modules.
    auto path = file_table.resolve(file);
    bool foreign = candidate.from().valid() &&
                   (candidate.source != CommandSource::Borrowed || is_header_path(path));
    auto spelling_or_path = [&](Fid id, CommandSource source, llvm::StringRef spelling) {
        return source == CommandSource::Database && !spelling.empty()
                   ? spelling
                   : llvm::StringRef(file_table.resolve(id));
    };
    llvm::StringRef language_path;
    if(foreign) {
        auto& origin = candidate.rules_from.back();
        language_path = spelling_or_path(origin.file, origin.source, origin.spelling);
    } else {
        language_path = spelling_or_path(file, candidate.source, candidate.spelling);
    }
    return {file,
            applied,
            commands.input_kind(applied, language_path),
            candidate.source,
            candidate.spelling};
}

std::vector<Fid> Project::members() {
    std::vector<Fid> result;
    llvm::DenseSet<Fid> seen;
    for(auto& entry: cdb.entries()) {
        if(seen.insert(entry.file).second && !entries(entry.file).empty()) {
            result.push_back(entry.file);
        }
    }
    if(!covered_sources) {
        covered_sources.emplace();
        collect_covered_sources(*this, walk_sources(rules.source_walk()), *covered_sources);
    }
    for(auto file: *covered_sources) {
        if(seen.insert(file).second) {
            result.push_back(file);
        }
    }
    for(auto file: provisional_files(*this)) {
        if(provisional.command(file)) {
            result.push_back(file);
        }
    }
    return result;
}

llvm::SmallVector<CommandRef> Project::scan_commands(llvm::ArrayRef<Fid> members) {
    llvm::SmallVector<CommandRef> result;
    for(auto member: members) {
        // Two databases listing the file with the same command make one
        // unit: the scan would only read it twice.
        auto first = result.size();
        for(auto& candidate: candidates(member)) {
            auto unit = apply_rules(member, candidate);
            bool seen = ranges::any_of(llvm::ArrayRef(result).drop_front(first),
                                       [&](const CommandRef& other) {
                                           return other.command == unit.command &&
                                                  other.language.value == unit.language.value &&
                                                  other.spelling == unit.spelling;
                                       });
            if(!seen) {
                result.push_back(unit);
            }
        }
    }
    return result;
}

bool Project::record_provisional(Fid file) {
    // A header compiles in a host or under a borrowed command, never as a
    // member; a build tree or the cache holds no sources of the project's
    // own.
    auto path = file_table.resolve(file);
    if(root.empty() || !is_source_path(path) || declared(file) ||
       !project_file(root, settings.cache_identity, path) || !nested_project(root, path).empty() ||
       !provisional.record(file)) {
        return false;
    }
    LOG_INFO("Recorded {} as a provisional member", path);
    return true;
}

llvm::SmallVector<Fid> Project::refresh_default_sources(llvm::ArrayRef<CanonicalPath> walked) {
    std::vector<Fid> current;
    collect_covered_sources(*this, walked, current);
    llvm::SmallVector<Fid> appeared;
    if(covered_sources) {
        llvm::DenseSet<Fid> known(covered_sources->begin(), covered_sources->end());
        for(auto file: current) {
            if(!known.contains(file)) {
                appeared.push_back(file);
            }
        }
    }
    covered_sources = std::move(current);
    return appeared;
}

bool Project::is_unit(Fid file) {
    return declared(file) || provisional.command(file);
}

bool Project::declared(Fid file) {
    if(!entries(file).empty()) {
        return true;
    }
    auto path = rule_path(file_table, file);
    auto* rule = rules.default_rule(path);
    return rule && default_unit(*this, path, *rule);
}

CDBDiff Project::refresh_provisional() {
    CDBDiff diff;
    for(auto file: provisional_files(*this)) {
        if(declared(file)) {
            provisional.forget(file);
            continue;
        }
        // A file a declared unit includes compiles in its includer's
        // context, as the part of a unity build does.
        auto hosted = ranges::any_of(dep_graph.find_host_sources(file),
                                     [&](Fid root) { return root != file && declared(root); });
        // One that borrows no unit's command compiles under the builtin one, a
        // member all the same: the host of the headers it includes.
        std::optional<Candidate> command;
        if(!hosted) {
            if(auto borrowed = borrowed_command(file, false)) {
                command = borrowed;
            } else {
                command = {.base = fallback_command(file_table.resolve(file)),
                           .source = CommandSource::Fallback};
            }
        }
        auto before = provisional.set_command(file, command);
        if(before == command) {
            continue;
        }
        (!before ? diff.added : !command ? diff.removed : diff.changed).push_back(file);
    }
    // What a file without a command borrows includes the provisional
    // members' commands (borrowed_command): they changed.
    if(!diff.empty()) {
        hosting.borrowable = {};
    }
    return diff;
}

bool Project::units_pending(llvm::function_ref<bool(Fid unit)> covered) {
    return ranges::any_of(members(), [&](Fid unit) {
        return rules.indexable(rule_path(file_table, unit)) && !index.indexed(unit) &&
               !(covered && covered(unit));
    });
}

std::vector<CanonicalPath> walk_sources(const SourceWalk& walk) {
    std::vector<CanonicalPath> walked;
    for(CanonicalRef root: walk.roots) {
        // A directory with a configuration file of its own holds another
        // project's sources: one below a root is skipped as the walk meets
        // it, one at a root or above it here.
        if(!nested_project(walk.project_root, root).empty()) {
            continue;
        }
        auto entries = fs::walk(root);
        for(auto& entry: entries) {
            if(!entry) {
                vfs::warn_unreadable(entry.error());
                continue;
            }
            if(entry->type == fs::FileType::Directory) {
                auto name = entry->name();
                if(name == ".git" ||
                   (name == path::filename(walk.cache_dir) &&
                    root.entry(entry->path) == walk.cache_dir) ||
                   has_configuration_file(Spelling::absolute(entry->path))) {
                    entries.skip();
                }
                continue;
            }
            // macOS writes an AppleDouble `._` file beside each file on a
            // volume that keeps no extended attributes; none is a source.
            if(entry->name().starts_with("._")) {
                continue;
            }
            // Only an entry that is itself a symlink names a file elsewhere.
            auto path = entry->type == fs::FileType::Regular
                            ? root.entry(entry->path)
                            : CanonicalPath(Spelling::absolute(entry->path));
            if(suffix_type(path) != clang::driver::types::TY_INVALID ||
               ranges::any_of(walk.patterned, [&](const CanonicalPath& patterned) {
                   return path::is_within(path, patterned);
               })) {
                walked.push_back(std::move(path));
            }
        }
    }
    return walked;
}

}  // namespace clice
