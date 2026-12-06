module clice:command.std_modules;

import :command.search_config;
import :command.table;
import :support.prelude;

namespace clice {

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

    friend bool operator==(const StdModuleEntry&, const StdModuleEntry&) = default;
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

enum class StdlibKind : std::uint8_t { None, LibCXX, LibStdCXX, MSVC };

/// The C++ standard library identified in a command's header search list, with
/// the search directory that selected it.
struct DetectedStdlib {
    StdlibKind kind = StdlibKind::None;

    llvm::StringRef include_dir;
};

/// Identify the active C++ standard library and its selecting directory from
/// `search`.
DetectedStdlib detect_stdlib(const SearchConfig& search);

/// Parse a P3286 standard library module manifest (`libc++.modules.json`,
/// `libstdc++.modules.json`, MSVC `modules.json`). Relative paths resolve
/// against `manifest_path`'s directory; only `"std"` and `"std.compat"` are kept.
std::expected<StdModuleManifest, std::string>
    parse_std_module_manifest(llvm::StringRef json_text, llvm::StringRef manifest_path);

/// Discover MSVC standard library modules beside `include_dir`
/// (`<toolset>/modules/modules.json`, else `std.ixx` and `std.compat.ixx`).
std::expected<StdModuleManifest, std::string> find_msvc_std_modules(llvm::StringRef include_dir);

/// Probe a toolchain for its standard library module manifest and return the
/// entries whose interface source files exist on disk, or an error on a
/// transient driver/read failure. `driver_argv` holds the command's driver and
/// semantic flags as `Toolchain::query_argv` renders them.
async::task<std::expected<StdModuleManifest, std::string>>
    query_std_modules(const Command& command,
                      llvm::ArrayRef<const char*> driver_argv,
                      const DetectedStdlib& stdlib,
                      std::string cwd);

/// Strip `importer` down to the semantic flags a standard library module build
/// inherits (deduplicated in `commands`).
CommandID base_std_command(CommandTable& commands, CommandID importer, bool cwd_sensitive);

/// Synthesize a compile command in `commands` for `entry` compatible with
/// `importer`, carrying its semantic flags, any `-I` matching `stdlib_dir`,
/// and `entry`'s local arguments.
CommandID std_module_command(CommandTable& commands,
                             CommandID importer,
                             const StdModuleEntry& entry,
                             bool cwd_sensitive,
                             llvm::StringRef stdlib_dir = {});

}  // namespace clice
