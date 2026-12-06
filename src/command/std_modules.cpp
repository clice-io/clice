module clice;

import :command.argument;
import :command.search_config;
import :command.std_modules;
import :command.table;
import :command.toolchain_query;
import :support.json;
import :support.logging;
import :support.process;
import :vfs.cygwin;
import :vfs.file_system;
import :vfs.path;

namespace clice {

namespace {

struct KebabJson : codec::extend<json::format> {
    struct rename_all {
        constexpr std::string operator()(std::string_view value) const {
            std::string out(value);
            ranges::replace(out, '_', '-');
            return out;
        }
    };
};

struct RawDefinition {
    std::optional<std::string> name;
    std::optional<std::string> value;
    std::optional<bool> undef;
};

struct RawLocalArguments {
    std::optional<std::vector<std::string>> include_directories;
    std::optional<std::vector<std::string>> system_include_directories;
    std::optional<std::vector<RawDefinition>> definitions;
};

struct RawModule {
    std::optional<std::string> logical_name;
    std::optional<std::string> source_path;
    std::optional<bool> is_std_library;
    std::optional<RawLocalArguments> local_arguments;
};

struct RawManifest {
    std::optional<std::uint64_t> version;
    std::optional<std::vector<RawModule>> modules;
};

enum class StdlibKind : std::uint8_t { None, LibCXX, LibStdCXX, MSVC };

std::pair<StdlibKind, llvm::StringRef> detect_stdlib(const SearchConfig& search) {
    for(const auto& dir: search.dirs) {
        if(dir.framework || dir.path.empty()) {
            continue;
        }
        if(fs::is_file(path::join(dir.path, "__config"))) {
            return {StdlibKind::LibCXX, dir.path};
        }
        if(fs::is_file(path::join(dir.path, "bits", "c++config.h"))) {
            return {StdlibKind::LibStdCXX, dir.path};
        }
        if(fs::is_file(path::join(dir.path, "yvals_core.h"))) {
            return {StdlibKind::MSVC, dir.path};
        }
    }
    return {StdlibKind::None, {}};
}

std::string resolve_path(llvm::StringRef raw, const Spelling& base) {
    return CanonicalPath(Spelling(raw, base)).str();
}

StdModuleManifest load_manifest_file(llvm::StringRef manifest_path) {
    auto text = vfs::read_text(manifest_path);
    if(!text) {
        LOG_WARN("Cannot read standard library module manifest {}: {}",
                 manifest_path,
                 text.error());
        return {};
    }
    auto parsed = parse_std_module_manifest(*text, manifest_path);
    if(!parsed) {
        LOG_WARN("Cannot parse standard library module manifest {}: {}",
                 manifest_path,
                 parsed.error());
        return {};
    }
    std::erase_if(parsed->modules, [&](const StdModuleEntry& entry) {
        if(fs::is_file(entry.source_path)) {
            return false;
        }
        LOG_WARN("Standard library module '{}' in {} names missing source {}",
                 entry.logical_name,
                 manifest_path,
                 entry.source_path);
        return true;
    });
    return std::move(*parsed);
}

async::task<std::string> ask_manifest_path(llvm::ArrayRef<std::string> base_argv,
                                           llvm::StringRef flag,
                                           llvm::StringRef not_found_name,
                                           std::string cwd,
                                           chrono::milliseconds bound) {
    std::vector<std::string> argv(base_argv.begin(), base_argv.end());
    argv.emplace_back(flag);
    auto driver = argv[0];
    // Hang detection: a -print-file-name / -print-library-module-manifest-path
    // query finishes in milliseconds; a hung driver must not block the caller.
    auto ran = co_await async::with_timeout(execute(std::move(argv), std::move(cwd)), bound);
    if(ran.is_cancelled()) {
        LOG_WARN("{} {} did not finish within {} ms and was stopped", driver, flag, bound.count());
        co_return std::string{};
    }
    auto& output = *ran;
    if(!output || !output->failure.empty()) {
        co_return std::string{};
    }
    auto printed = llvm::StringRef(output->out).split('\n').first.trim();
    if(printed.empty() || printed == "<NOT PRESENT>" ||
       (!not_found_name.empty() && printed == not_found_name)) {
        co_return std::string{};
    }
    std::string resolved(printed);
    if(fs::cygwin::is_posix_path(resolved)) {
        if(auto table = co_await find_mount_table(driver, {resolved})) {
            std::string windows;
            table->to_windows(windows, resolved);
            resolved = std::move(windows);
        }
    }
    if(!path::is_absolute(resolved) || !fs::is_file(resolved)) {
        co_return std::string{};
    }
    co_return CanonicalPath(Spelling::absolute(resolved)).str();
}

std::vector<LocalArg> semantic_std_args(const Command& base) {
    bool custom_stdlib = ranges::any_of(base.args, [](const Arg& arg) {
        return arg.opt_id == clang_options::OPT_nostdinc ||
               arg.opt_id == clang_options::OPT_nostdincxx ||
               arg.opt_id == clang_options::OPT_nostdlibinc;
    });
    bool has_tp = false;
    std::vector<LocalArg> args;
    args.reserve(base.args.size() + 4);
    for(const auto& arg: base.args) {
        if(arg.cls == ArgClass::Input) {
            if(cl_mode(option_family(base)) && !has_tp) {
                args.push_back({.opt_id = clang_options::OPT__SLASH_TP, .cls = ArgClass::Semantic});
                has_tp = true;
            }
            args.push_back({.opt_id = clang_options::OPT_INPUT, .cls = ArgClass::Input});
            continue;
        }
        bool keep_search = arg.opt_id == clang_options::OPT_isystem ||
                           arg.opt_id == clang_options::OPT_idirafter ||
                           (custom_stdlib && arg.opt_id == clang_options::OPT_I);
        if(arg.cls != ArgClass::Semantic && !keep_search) {
            continue;
        }
        switch(arg.opt_id) {
            case clang_options::OPT_x:
            case clang_options::OPT_Xclang:
            case clang_options::OPT_mllvm:
            case clang_options::OPT_fmodules_reduced_bmi:
            case clang_options::OPT_include:
            case clang_options::OPT_include_pch:
            case clang_options::OPT_imacros: continue;
            case clang_options::OPT__SLASH_TP: has_tp = true; break;
        }
        if(auto opt = clang_options::table().option(arg.opt_id);
           opt && opt->matches(clang_options::OPT_Action_Group)) {
            continue;
        }
        args.push_back({
            .opt_id = arg.opt_id,
            .cls = arg.cls,
            .alias = arg.alias,
            .spelling = arg.spelling,
            .values = {arg.values.begin(), arg.values.end()},
        });
    }
    return args;
}

}  // namespace

std::expected<StdModuleManifest, std::string>
    parse_std_module_manifest(llvm::StringRef json_text, llvm::StringRef manifest_path) {
    RawManifest raw;
    if(auto parsed = json::from_string<KebabJson>(json_text, raw); !parsed) {
        return std::unexpected(parsed.error().message);
    }
    if(raw.version != 1) {
        return std::unexpected("unsupported or missing manifest 'version' (expected 1)");
    }
    if(!raw.modules) {
        return std::unexpected("manifest missing 'modules' array");
    }

    auto base = Spelling::absolute(manifest_path).parent();
    StdModuleManifest manifest;

    for(const auto& mod: *raw.modules) {
        if(!mod.logical_name || !is_std_module_name(*mod.logical_name) ||
           mod.is_std_library == false || manifest.find(*mod.logical_name)) {
            continue;
        }
        if(!mod.source_path || mod.source_path->empty()) {
            return std::unexpected(
                std::format("module '{}' missing non-empty 'source-path'", *mod.logical_name));
        }

        StdModuleEntry entry{
            .logical_name = *mod.logical_name,
            .source_path = resolve_path(*mod.source_path, base),
        };
        if(const auto& local = mod.local_arguments) {
            if(local->include_directories) {
                for(const auto& dir: *local->include_directories) {
                    if(!dir.empty()) {
                        entry.include_dirs.push_back(resolve_path(dir, base));
                    }
                }
            }
            if(local->system_include_directories) {
                for(const auto& dir: *local->system_include_directories) {
                    if(!dir.empty()) {
                        entry.system_include_dirs.push_back(resolve_path(dir, base));
                    }
                }
            }
            if(local->definitions) {
                for(const auto& def: *local->definitions) {
                    if(!def.name || def.name->empty()) {
                        continue;
                    }
                    if(def.undef == true) {
                        entry.undefines.push_back(*def.name);
                    } else if(def.value) {
                        entry.defines.push_back(std::format("{}={}", *def.name, *def.value));
                    } else {
                        entry.defines.push_back(*def.name);
                    }
                }
            }
        }
        manifest.modules.push_back(std::move(entry));
    }

    return manifest;
}

StdModuleManifest find_msvc_std_modules(llvm::StringRef include_dir) {
    if(include_dir.empty()) {
        return {};
    }
    auto modules_dir = path::join(path::parent(include_dir), "modules");
    auto manifest_path = path::join(modules_dir, "modules.json");
    if(fs::is_file(manifest_path)) {
        return load_manifest_file(CanonicalPath(Spelling::absolute(manifest_path)).str());
    }

    StdModuleManifest manifest;
    for(auto [name, file]: std::array{
            std::pair{"std",        "std.ixx"       },
            std::pair{"std.compat", "std.compat.ixx"}
    }) {
        auto source = path::join(modules_dir, file);
        if(fs::is_file(source)) {
            manifest.modules.push_back({
                .logical_name = name,
                .source_path = CanonicalPath(Spelling::absolute(source)).str(),
            });
        }
    }
    return manifest;
}

async::task<StdModuleManifest> query_std_modules(const Command& command,
                                                 llvm::ArrayRef<const char*> driver_argv,
                                                 const SearchConfig& search,
                                                 std::string cwd) {
    auto [kind, include_dir] = detect_stdlib(search);
    if(kind == StdlibKind::None) {
        co_return StdModuleManifest{};
    }
    if(kind == StdlibKind::MSVC) {
        co_return find_msvc_std_modules(include_dir);
    }
    if(!command.query_toolchain || cl_mode(command.family) ||
       command.family == CompilerFamily::NVCC || driver_argv.empty()) {
        co_return StdModuleManifest{};
    }
    auto driver = find_driver(driver_argv[0], cwd);
    if(!driver) {
        co_return StdModuleManifest{};
    }

    std::vector<std::string> argv;
    argv.reserve(driver_argv.size());
    argv.push_back(std::move(*driver));
    for(const char* arg: driver_argv.drop_front()) {
        argv.emplace_back(arg);
    }

    auto bound = query_bound();
    std::string manifest_path;
    if(kind == StdlibKind::LibCXX) {
        manifest_path =
            co_await ask_manifest_path(argv, "-print-library-module-manifest-path", "", cwd, bound);
        if(manifest_path.empty()) {
            manifest_path = co_await ask_manifest_path(argv,
                                                       "-print-file-name=libc++.modules.json",
                                                       "libc++.modules.json",
                                                       cwd,
                                                       bound);
        }
    } else {
        manifest_path = co_await ask_manifest_path(argv,
                                                   "-print-file-name=libstdc++.modules.json",
                                                   "libstdc++.modules.json",
                                                   cwd,
                                                   bound);
    }

    if(manifest_path.empty()) {
        co_return StdModuleManifest{};
    }
    LOG_DEBUG("Discovered standard library module manifest {}", manifest_path);
    co_return load_manifest_file(manifest_path);
}

CommandID base_std_command(CommandTable& commands, CommandID importer, bool cwd_sensitive) {
    auto& base = commands.get(importer);
    Command cmd = base;
    if(!cwd_sensitive) {
        cmd.directory = commands.intern("").data();
    }
    auto args = semantic_std_args(base);
    return commands.save(cmd, args);
}

CommandID std_module_command(CommandTable& commands,
                             CommandID importer,
                             const StdModuleEntry& entry,
                             bool cwd_sensitive) {
    auto& base = commands.get(importer);
    Command cmd = base;
    if(!cwd_sensitive) {
        cmd.directory = commands.intern(path::parent(entry.source_path)).data();
    }
    auto args = semantic_std_args(base);
    auto add = [&](unsigned opt_id, llvm::StringRef value, bool dedupe = false) {
        if(dedupe && ranges::any_of(args, [&](const LocalArg& existing) {
               return existing.opt_id == opt_id && existing.values.size() == 1 &&
                      llvm::StringRef(existing.values[0]) == value;
           })) {
            return;
        }
        args.push_back({
            .opt_id = opt_id,
            .cls = ArgClass::UserContent,
            .values = {commands.intern(value).data()},
        });
    };
    add(clang_options::OPT_W_Joined, "no-reserved-module-identifier");
    for(const auto& dir: entry.include_dirs) {
        add(clang_options::OPT_I, dir, true);
    }
    for(const auto& dir: entry.system_include_dirs) {
        add(clang_options::OPT_isystem, dir, true);
    }
    for(const auto& def: entry.defines) {
        add(clang_options::OPT_D, def);
    }
    for(const auto& undef: entry.undefines) {
        add(clang_options::OPT_U, undef);
    }
    return commands.save(cmd, args);
}

}  // namespace clice
