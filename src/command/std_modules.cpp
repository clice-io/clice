module clice;

import :command.argument;
import :command.search_config;
import :command.table;
import :command.toolchain;
import :command.toolchain_query;
import :support.failure;
import :support.logging;
import :support.process;
import :vfs.cygwin;
import :vfs.file_system;
import :vfs.path;

namespace clice {

namespace {

enum class StdlibKind : std::uint8_t { None, LibCXX, LibStdCXX, MSVC };

struct DetectedStdlib {
    StdlibKind kind = StdlibKind::None;

    llvm::StringRef include_dir;
};

DetectedStdlib detect_stdlib(const SearchConfig& search) {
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
        // Clang's resource directory ships a yvals_core.h wrapper; yvals.h is MSVC STL's own.
        if(fs::is_file(path::join(dir.path, "yvals_core.h")) &&
           fs::is_file(path::join(dir.path, "yvals.h"))) {
            return {StdlibKind::MSVC, dir.path};
        }
    }
    return {};
}

std::string resolve_path(llvm::StringRef raw, const Spelling& base) {
    return CanonicalPath(Spelling(raw, base)).str();
}

std::expected<StdModuleManifest, std::string>
    parse_std_module_manifest(llvm::StringRef json_text, llvm::StringRef manifest_path) {
    simdjson::dom::parser parser;
    simdjson::dom::object obj;
    if(auto err = parser.parse(json_text.data(), json_text.size()).get_object().get(obj)) {
        return std::unexpected(simdjson::error_message(err));
    }
    std::uint64_t version = 0;
    if(obj["version"].get_uint64().get(version) || version != 1) {
        return std::unexpected("unsupported or missing manifest 'version' (expected 1)");
    }

    simdjson::dom::array modules, module_sources;
    bool has_modules = !obj["modules"].get_array().get(modules);
    bool has_sources = !obj["module-sources"].get_array().get(module_sources);
    if(!has_modules && !has_sources) {
        return std::unexpected("manifest missing 'modules' or 'module-sources' array");
    }

    auto base = Spelling::absolute(manifest_path).parent();
    StdModuleManifest manifest;

    if(has_modules) {
        for(auto item: modules) {
            simdjson::dom::object mod;
            std::string_view logical_name;
            if(item.get_object().get(mod) || mod["logical-name"].get_string().get(logical_name) ||
               !is_std_module_name(logical_name) || manifest.find(logical_name)) {
                continue;
            }
            if(bool is_std = true; !mod["is-std-library"].get_bool().get(is_std) && !is_std) {
                continue;
            }
            std::string_view source;
            if(mod["source-path"].get_string().get(source) || source.empty()) {
                return std::unexpected(
                    std::format("module '{}' missing non-empty 'source-path'", logical_name));
            }

            StdModuleEntry entry{
                .logical_name = std::string(logical_name),
                .source_path = resolve_path(source, base),
            };
            if(simdjson::dom::object local; !mod["local-arguments"].get_object().get(local)) {
                auto collect_dirs = [&](const char* key, std::vector<std::string>& out) {
                    if(simdjson::dom::array dirs; !local[key].get_array().get(dirs)) {
                        for(auto dir: dirs) {
                            if(std::string_view sv; !dir.get_string().get(sv) && !sv.empty()) {
                                out.push_back(resolve_path(sv, base));
                            }
                        }
                    }
                };
                collect_dirs("include-directories", entry.include_dirs);
                collect_dirs("system-include-directories", entry.system_include_dirs);
                if(simdjson::dom::array defs; !local["definitions"].get_array().get(defs)) {
                    for(auto def_item: defs) {
                        simdjson::dom::object def;
                        std::string_view name;
                        if(def_item.get_object().get(def) || def["name"].get_string().get(name) ||
                           name.empty()) {
                            continue;
                        }
                        if(bool undef = false; !def["undef"].get_bool().get(undef) && undef) {
                            entry.undefines.emplace_back(name);
                        } else if(std::string_view val; !def["value"].get_string().get(val)) {
                            entry.defines.push_back(std::format("{}={}", name, val));
                        } else {
                            entry.defines.emplace_back(name);
                        }
                    }
                }
            }
            manifest.modules.push_back(std::move(entry));
        }
    }

    if(has_sources) {
        for(auto item: module_sources) {
            std::string_view src;
            if(item.get_string().get(src) || src.empty()) {
                return std::unexpected("manifest contains empty 'module-sources' entry");
            }
            llvm::StringRef name = path::stem(src);
            if(!is_std_module_name(name) || manifest.find(name)) {
                continue;
            }
            manifest.modules.push_back({
                .logical_name = name.str(),
                .source_path = resolve_path(src, base),
            });
        }
    }

    return manifest;
}

std::expected<StdModuleManifest, std::string> load_manifest_file(llvm::StringRef manifest_path) {
    auto text = vfs::read_text(manifest_path);
    if(!text) {
        auto err = std::format("Cannot read standard library module manifest {}: {}",
                               manifest_path,
                               text.error());
        LOG_WARN("{}", err);
        return std::unexpected(std::move(err));
    }
    auto parsed = parse_std_module_manifest(*text, manifest_path);
    if(!parsed) {
        LOG_WARN("Cannot parse standard library module manifest {}: {}",
                 manifest_path,
                 parsed.error());
        return StdModuleManifest{};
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

async::task<std::expected<std::string, std::string>>
    ask_manifest_path(llvm::ArrayRef<std::string> base_argv,
                      llvm::StringRef flag,
                      llvm::StringRef not_found_name,
                      bool fail_on_exit_error,
                      std::string cwd,
                      chrono::milliseconds bound) {
    std::vector<std::string> argv(base_argv.begin(), base_argv.end());
    argv.emplace_back(flag);
    auto driver = argv[0];
    // Hang detection: a -print-file-name / -print-library-module-manifest-path
    // query finishes in milliseconds; a hung driver must not block the caller.
    auto ran = co_await async::with_timeout(execute(std::move(argv), cwd), bound);
    if(ran.is_cancelled()) {
        auto err = std::format("{} {} did not finish within {} ms and was stopped",
                               driver,
                               flag,
                               bound.count());
        LOG_WARN("{}", err);
        co_return std::unexpected(std::move(err));
    }
    auto& output = *ran;
    if(!output) {
        co_return std::unexpected(std::move(output.error()));
    }
    if(!output->failure.empty()) {
        if(fail_on_exit_error) {
            co_return std::unexpected(std::move(output->failure));
        }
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
    auto base = cwd.empty() ? Spelling::cwd() : Spelling(cwd, Spelling::cwd());
    auto candidate = Spelling(resolved, base);
    if(!fs::is_file(candidate.str())) {
        co_return std::string{};
    }
    co_return CanonicalPath(candidate).str();
}

bool keep_std_option(unsigned id,
                     std::optional<ArgClass> cls,
                     bool custom_stdlib,
                     llvm::ArrayRef<const char*> values,
                     llvm::function_ref<bool(llvm::StringRef)> matches_stdlib_dir) {
    if(!cls) {
        return false;
    }
    bool keep_stdlib_i = id == clang_options::OPT_I &&
                         (custom_stdlib || (values.size() == 1 && matches_stdlib_dir(values[0])));
    bool keep_search =
        id == clang_options::OPT_isystem || id == clang_options::OPT_idirafter || keep_stdlib_i;
    if(*cls != ArgClass::Semantic && !keep_search) {
        return false;
    }
    switch(id) {
        case clang_options::OPT_x:
        case clang_options::OPT_mllvm:
        case clang_options::OPT_fmodules_reduced_bmi:
        case clang_options::OPT_main_file_name:
        case clang_options::OPT_include:
        case clang_options::OPT_include_pch:
        case clang_options::OPT_imacros: return false;
    }
    if(auto opt = clang_options::table().option(id);
       opt && opt->matches(clang_options::OPT_Action_Group)) {
        return false;
    }
    return true;
}

void mark_passed_std_args(llvm::ArrayRef<Arg> args,
                          unsigned through,
                          unsigned visibility,
                          bool custom_stdlib,
                          llvm::function_ref<bool(llvm::StringRef)> matches_stdlib_dir,
                          std::vector<bool>& keep) {
    llvm::SmallVector<std::size_t> indices;
    llvm::SmallVector<std::string_view> passed;
    for(std::size_t i = 0; i < args.size(); ++i) {
        if(args[i].opt_id == through && !args[i].values.empty()) {
            indices.push_back(i);
            passed.push_back(args[i].values[0]);
        }
    }
    if(passed.empty()) {
        return;
    }
    for(auto& parsed: clang_options::table().parse(passed, {.visibility = visibility})) {
        if(!parsed || parsed->id == clang_options::OPT_UNKNOWN ||
           parsed->id == clang_options::OPT_INPUT) {
            continue;
        }
        llvm::SmallVector<std::string> owned;
        llvm::SmallVector<const char*> values;
        owned.reserve(parsed->values.size());
        values.reserve(parsed->values.size());
        for(auto value: parsed->values) {
            owned.emplace_back(value);
            values.push_back(owned.back().c_str());
        }
        if(keep_std_option(parsed->id,
                           classify_option(parsed->id, values),
                           custom_stdlib,
                           values,
                           matches_stdlib_dir)) {
            for(auto k = parsed->index; k < parsed->next_index; ++k) {
                keep[indices[k]] = true;
            }
        }
    }
}

std::vector<LocalArg> semantic_std_args(const Command& base, llvm::StringRef stdlib_dir = {}) {
    bool custom_stdlib = ranges::any_of(base.args, [](const Arg& arg) {
        auto id = effective_option(arg);
        return id == clang_options::OPT_nostdinc || id == clang_options::OPT_nostdincxx ||
               id == clang_options::OPT_nostdlibinc;
    });
    llvm::StringRef sysroot;
    llvm::StringRef isysroot;
    for(const auto& arg: base.args) {
        if(arg.values.empty()) {
            continue;
        }
        if(arg.opt_id == clang_options::OPT_isysroot) {
            isysroot = arg.values[0];
        } else if(arg.opt_id == clang_options::OPT__sysroot_EQ) {
            sysroot = arg.values[0];
        }
    }
    if(!isysroot.empty()) {
        sysroot = isysroot;
    }
    auto matches_stdlib_dir = [&](llvm::StringRef value) {
        if(stdlib_dir.empty()) {
            return false;
        }
        if(value == stdlib_dir) {
            return true;
        }
        if(value.starts_with('=') && !sysroot.empty()) {
            auto base_dir = base.directory && *base.directory ? Spelling::absolute(base.directory)
                                                              : Spelling::cwd();
            return Spelling(sysroot.str() + value.substr(1).str(), base_dir).str() == stdlib_dir;
        }
        return false;
    };
    std::vector<bool> keep_passed(base.args.size(), false);
    mark_passed_std_args(base.args,
                         clang_options::OPT_Xclang,
                         clang_options::CC1Option,
                         custom_stdlib,
                         matches_stdlib_dir,
                         keep_passed);
    mark_passed_std_args(base.args,
                         clang_options::OPT__SLASH_clang,
                         family_visibility(CompilerFamily::Clang),
                         custom_stdlib,
                         matches_stdlib_dir,
                         keep_passed);
    bool has_tp = false;
    std::vector<LocalArg> args;
    args.reserve(base.args.size() + 4);
    for(std::size_t i = 0; i < base.args.size(); ++i) {
        const auto& arg = base.args[i];
        if(arg.cls == ArgClass::Input) {
            if(cl_mode(option_family(base)) && !has_tp) {
                args.push_back({.opt_id = clang_options::OPT__SLASH_TP, .cls = ArgClass::Semantic});
                has_tp = true;
            }
            args.push_back({.opt_id = clang_options::OPT_INPUT, .cls = ArgClass::Input});
            continue;
        }
        if(arg.opt_id == clang_options::OPT_Xclang ||
           arg.opt_id == clang_options::OPT__SLASH_clang) {
            if(!keep_passed[i]) {
                continue;
            }
        } else if(!keep_std_option(arg.opt_id,
                                   arg.cls,
                                   custom_stdlib,
                                   arg.values,
                                   matches_stdlib_dir)) {
            continue;
        }
        if(arg.opt_id == clang_options::OPT__SLASH_TP) {
            has_tp = true;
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

std::expected<StdModuleManifest, std::string> find_msvc_std_modules(llvm::StringRef include_dir) {
    if(include_dir.empty()) {
        return StdModuleManifest{};
    }
    auto modules_dir = path::join(path::parent(include_dir), "modules");
    auto manifest_path = path::join(modules_dir, "modules.json");
    std::string read_error;
    if(fs::is_file(manifest_path)) {
        auto loaded = load_manifest_file(CanonicalPath(Spelling::absolute(manifest_path)).str());
        if(loaded && !loaded->empty()) {
            return std::move(*loaded);
        }
        if(!loaded) {
            read_error = std::move(loaded.error());
        }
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
    if(manifest.empty() && !read_error.empty()) {
        return std::unexpected(std::move(read_error));
    }
    return manifest;
}

async::task<std::expected<StdModuleManifest, std::string>>
    query_std_modules(const Command& command,
                      llvm::ArrayRef<const char*> driver_argv,
                      const DetectedStdlib& stdlib,
                      std::string cwd) {
    if(stdlib.kind == StdlibKind::MSVC) {
        auto manifest = find_msvc_std_modules(stdlib.include_dir);
        if(manifest) {
            LOG_DEBUG("Discovered {} MSVC standard library modules beside {}",
                      manifest->modules.size(),
                      stdlib.include_dir);
        }
        co_return manifest;
    }
    if(!command.query_toolchain || cl_mode(command.family) ||
       command.family == CompilerFamily::NVCC || driver_argv.empty()) {
        co_return StdModuleManifest{};
    }
    auto driver = find_driver(driver_argv[0], cwd);
    if(!driver) {
        co_return std::unexpected(std::format("compiler driver '{}' not found", driver_argv[0]));
    }

    std::vector<std::string> argv;
    argv.reserve(driver_argv.size());
    argv.push_back(std::move(*driver));
    for(const char* arg: driver_argv.drop_front()) {
        argv.emplace_back(arg);
    }

    auto bound = query_bound();
    std::string manifest_path;
    if(stdlib.kind == StdlibKind::LibCXX) {
        auto direct = co_await ask_manifest_path(argv,
                                                 "-print-library-module-manifest-path",
                                                 "",
                                                 /*fail_on_exit_error=*/false,
                                                 cwd,
                                                 bound);
        if(!direct) {
            co_return std::unexpected(std::move(direct.error()));
        }
        manifest_path = std::move(*direct);
        if(manifest_path.empty()) {
            auto fallback = co_await ask_manifest_path(argv,
                                                       "-print-file-name=libc++.modules.json",
                                                       "libc++.modules.json",
                                                       /*fail_on_exit_error=*/true,
                                                       cwd,
                                                       bound);
            if(!fallback) {
                co_return std::unexpected(std::move(fallback.error()));
            }
            manifest_path = std::move(*fallback);
        }
    } else {
        auto queried = co_await ask_manifest_path(argv,
                                                  "-print-file-name=libstdc++.modules.json",
                                                  "libstdc++.modules.json",
                                                  /*fail_on_exit_error=*/true,
                                                  cwd,
                                                  bound);
        if(!queried) {
            co_return std::unexpected(std::move(queried.error()));
        }
        manifest_path = std::move(*queried);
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

CommandID synthesize_std_command(CommandTable& commands,
                                 CommandID importer,
                                 const StdModuleEntry& entry,
                                 bool cwd_sensitive,
                                 llvm::StringRef stdlib_dir) {
    auto& base = commands.get(importer);
    Command cmd = base;
    if(!cwd_sensitive) {
        cmd.directory = commands.intern(path::parent(entry.source_path)).data();
    }
    auto args = semantic_std_args(base, stdlib_dir);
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

}  // namespace

const StdModuleManifest& Toolchain::std_modules(const CommandRef& ref) {
    const static StdModuleManifest empty;
    auto search = search_config(ref);
    auto stdlib = detect_stdlib(search);
    if(stdlib.kind == StdlibKind::None) {
        return empty;
    }
    // Non-MSVC manifests require running the driver; skip when the driver
    // already failed to answer its frontend query.
    if(stdlib.kind != StdlibKind::MSVC && query_failed(ref.command, ref.language)) {
        return empty;
    }

    auto pk = query_key(ref.command, ref.language);
    auto base_id = base_std_command(commands, ref.command, pk.cwd_sensitive);
    StdModuleKey key{std::to_underlying(base_id), commands.intern(stdlib.include_dir).data()};
    if(auto it = std_module_cache.find(key); it != std_module_cache.end()) {
        return it->second;
    }
    auto now = FailureRecord::Clock::now();
    if(auto it = std_module_failed.find(key);
       it != std_module_failed.end() && it->second.stops(query_policy, now)) {
        return empty;
    }

    auto& base = commands.get(base_id);
    auto cwd =
        query_cwd(pk.cwd_sensitive ? base.directory : llvm::StringRef(commands.project_root()));
    auto [manifest] =
        async::run(query_std_modules(base, query_argv(base).argv, stdlib, std::move(cwd)));
    if(!*manifest) {
        std_module_failed[key].fail(query_policy,
                                    {},
                                    manifest->error(),
                                    FailureRecord::Clock::now());
        return empty;
    }
    std_module_failed.erase(key);
    return std_module_cache.try_emplace(key, std::move(**manifest)).first->second;
}

CommandID Toolchain::std_module_command(const CommandRef& ref, const StdModuleEntry& entry) {
    auto search = search_config(ref);
    auto stdlib = detect_stdlib(search);
    return synthesize_std_command(commands,
                                  ref.command,
                                  entry,
                                  query_key(ref.command, ref.language).cwd_sensitive,
                                  stdlib.include_dir);
}

}  // namespace clice
