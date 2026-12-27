module clice;

import :command.argument;
import :command.database;
import :command.file_kind;
import :command.table;
import :command.toolchain;
import :command.toolchains.own_options;
import :driver.driver;
import :driver.run;
import :project.project;
import :settings.rules;
import :settings.settings;
import :support.json;
import :vfs.file_system;
import :vfs.file_table;
import :vfs.path;

namespace clice::driver {

namespace {

/// A compilation database to convert.
KANNOTATE_TYPE(struct DatabaseToConvert, description = "a database");
struct DatabaseToConvert {
    KANNOTATE(
        &database,
        cli::positional = true,
        cli::meta_var = "<DATABASE>",
        description = "The compile_commands.json to convert, relative to the current directory")
    std::string database;
};

/// One command to convert, which runs in the current directory.
KANNOTATE_TYPE(struct CommandToConvert, description = "a command");
struct CommandToConvert {
    KANNOTATE(&command,
              cli::rest = true,
              presence = required,
              cli::meta_var = "<COMMAND>",
              description = "The command to convert")
    std::vector<std::string> command;

    KANNOTATE(&json,
              description = "Print the converted command as a database entry instead of text")
    bool json = false;
};

KANNOTATE_TYPE(struct Convert,
               description =
                   "Convert a compilation database, or one command, to the commands "
                   "clice compiles with");
struct Convert {
    KANNOTATE(&input, cli::exclusive = true, presence = required, description = "Convert")
    std::variant<DatabaseToConvert, CommandToConvert> input;

    ProjectOptions where;
};

KANNOTATE_TYPE(struct Command,
               description =
                   "Show the commands a file compiles with and the settings the rules "
                   "give it, or convert compile commands");
struct Command {
    /// Left out for an operation, else `run` answers with the usage.
    KANNOTATE(&path,
              cli::positional = true,
              cli::meta_var = "<PATH>",
              description = "The file, relative to the current directory or absolute")
    std::optional<std::string> path;

    KANNOTATE(&json, description = "Print the commands as JSON on stdout instead of text")
    bool json = false;

    ProjectOptions where;
    KANNOTATE(&operation, cli::meta_var = "<operation>")
    std::optional<std::variant<Convert>> operation;
};

/// An entry of a compile_commands.json as written: beyond `directory` and
/// `file`, strings in every entry clice reads, its fields stay the JSON
/// values they are, to be written back unchanged.
struct WrittenEntry {
    std::string directory;
    std::string file;
    protocol::optional<codec::raw_value> arguments;
    protocol::optional<codec::raw_value> command;
    protocol::optional<codec::raw_value> output;

    /// The command as clice reads it: the `arguments` when they are an
    /// array, else the `command` split as the host's shell splits it, or
    /// as sh does in a database written inside Cygwin or MSYS2.
    std::vector<std::string> argv() const {
        std::vector<std::string> argv;
        if(arguments && json::from_string(arguments->data, argv)) {
            return argv;
        }
        std::string text;
        if(command) {
            json::from_string(command->data, text);
        }
        auto sh = split_command(text, sys::cmd::Quoting::POSIX);
        return posix_entry(directory, sh) ? sh : split_command(text, sys::cmd::native_quoting);
    }
};

/// An entry of a compile_commands.json, its command as arguments.
struct DatabaseEntry {
    std::string directory;
    std::string file;
    std::vector<std::string> arguments;
    protocol::optional<codec::raw_value> output;
};

/// A command and where it runs.
struct CommandLine {
    std::string directory;
    std::vector<std::string> arguments;
};

/// One of a file's database entries and the command clice compiles the
/// file with under it.
struct EntryCommands {
    /// The compile_commands.json holding the entry.
    std::string database;

    /// The entry as written, a `command` split as clice splits it.
    DatabaseEntry entry;

    /// The entry's command with the rules applied and resolved through the
    /// compiler: what clice compiles with.
    CommandLine resolved;

    /// Why the compiler could not be queried, which leaves `resolved` the
    /// driver command clang's own driver reads in its place; absent on
    /// success.
    protocol::optional<std::string> toolchain_error;

    /// The files in the directories `resolved` searches that clice's
    /// compiles of it do not see; absent for none.
    protocol::optional<vfs::HiddenFiles> hidden;
};

/// A setting the rules give a file, and the rule deciding it.
struct FileSetting {
    std::string name;
    std::string value;

    /// Where the deciding rule is written; absent when no rule sets it.
    protocol::optional<std::string> rule;
};

struct FileCommands {
    std::string file;
    std::vector<EntryCommands> commands;
    std::vector<FileSetting> settings;
};

/// The settings the rules give the file at `path`, in the order the rule
/// fields are documented.
std::vector<FileSetting> file_settings(const Rules& rules, const RulePath& path) {
    std::vector<FileSetting> settings;
    auto add = [&](llvm::StringRef name, auto field, std::string value) {
        auto* rule = rules.deciding(path, field);
        settings.push_back({.name = name.str(),
                            .value = std::move(value),
                            .rule = rule ? std::optional(rule->origin) : std::nullopt});
    };
    auto boolean = [](bool value) {
        return std::string(value ? "true" : "false");
    };
    auto tristate = [&](std::optional<bool> value) {
        return value ? boolean(*value) : std::string("unset");
    };
    auto* skip = rules.deciding(path, &CompiledRule::skip_function_body);
    auto* index = rules.deciding(path, &CompiledRule::index_function_body);
    add("query_toolchain",
        &CompiledRule::query_toolchain,
        boolean(rules.edits({path}).query_toolchain));
    add("background_index", &CompiledRule::background_index, boolean(rules.indexable(path)));
    add("skip_function_body",
        &CompiledRule::skip_function_body,
        tristate(skip ? skip->skip_function_body : std::nullopt));
    add("index_function_body",
        &CompiledRule::index_function_body,
        tristate(index ? index->index_function_body : std::nullopt));
    add("readonly",
        &CompiledRule::readonly,
        llvm::StringRef(std::format("{}", rules.readonly(path))).lower());
    add("self_contained", &CompiledRule::self_contained, tristate(rules.self_contained(path)));
    add("other_contexts", &CompiledRule::other_contexts, boolean(rules.other_contexts(path)));
    add("lint", &CompiledRule::lint, boolean(rules.lintable(path)));
    add("format", &CompiledRule::format, boolean(rules.formattable(path)));
    return settings;
}

/// A compile_commands.json as one read found it: its entries, each as
/// written, and the hash of its bytes, which a load of the same bytes
/// records (CompilationDatabase::inputs). Only then do the load's entries
/// pair with these by position.
struct DatabaseText {
    std::vector<codec::raw_value> entries;
    std::uint64_t hash = 0;

    bool loaded_by(const CompilationDatabase& cdb, SourceID source) const {
        return cdb.inputs(source).front().hash == hash;
    }
};

std::expected<DatabaseText, std::string> read_database(const Spelling& path) {
    auto observed = vfs::read_observed(path);
    if(!observed) {
        return std::unexpected(std::format("{}", observed.error()));
    }
    DatabaseText text{.hash = observed->obs.hash};
    auto repaired = repaired_database_text(observed->text);
    if(auto result = json::from_string(repaired ? llvm::StringRef(*repaired)
                                                : llvm::StringRef(observed->text),
                                       text.entries);
       !result) {
        return std::unexpected(
            std::format("{} holds no array of entries: {}", path, result.error().message));
    }
    return text;
}

/// The command a ref compiles with, as `clice command` shows it.
struct ShownCommand {
    std::vector<std::string> arguments;

    /// Why the compiler could not be queried, which leaves `arguments` the
    /// driver command clang's own driver reads in its place.
    std::optional<std::string> error;

    vfs::HiddenFiles hidden;
};

ShownCommand shown_command(Project& project,
                           const CommandRef& ref,
                           const RenderOptions& opts = {}) {
    auto sp = ref.spelling.valid() ? ref.spelling : project.file_table.default_spelling(ref.file);
    auto path = project.file_table.spelling(sp);
    auto resolution = project.toolchain.resolve(ref.command, ref.language);
    if(resolution && resolution->query_failure.empty()) {
        // The resolution is cached: rendering resolves it the same.
        auto rendered = project.toolchain.render(ref, path, opts);
        return {
            .arguments = {rendered.argv.begin(), rendered.argv.end()},
            .hidden = std::move(rendered.hidden),
        };
    }
    // Shown as clang's own driver reads it, a command whose compiler could
    // not be queried reads the same on every machine; its cc1 names the
    // machine's own headers.
    auto argv = project.toolchain.render_for_clang(ref, path);
    return {
        .arguments = {argv.begin(), argv.end()},
        .error = resolution ? std::move(resolution->query_failure) : std::move(resolution.error()),
    };
}

/// A loaded entry as its database writes it; nullopt when the database
/// changed since it loaded.
std::optional<DatabaseEntry> written_entry(const CompilationDatabase& cdb,
                                           const CompilationEntry& loaded) {
    auto text = read_database(Spelling::absolute(cdb.source_path(loaded.source)));
    if(!text || !text->loaded_by(cdb, loaded.source)) {
        return std::nullopt;
    }
    WrittenEntry entry;
    if(!json::from_string(text->entries[loaded.ordinal].data, entry)) {
        return std::nullopt;
    }
    return DatabaseEntry{.directory = std::move(entry.directory),
                         .file = std::move(entry.file),
                         .arguments = entry.argv(),
                         .output = std::move(entry.output)};
}

void print_text(const FileCommands& commands) {
    for(std::size_t i = 0; i < commands.commands.size(); i += 1) {
        auto& [database, entry, resolved, error, hidden] = commands.commands[i];
        if(i != 0) {
            driver::println();
        }
        driver::println("{}:", database);
        driver::println("  directory: {}", resolved.directory);
        driver::println("  command:   {}", join_command(entry.arguments));
        driver::println("  resolved:  {}", join_command(resolved.arguments));
        if(error) {
            driver::println("  error:     the compiler could not be queried: {}", *error);
        }
        if(hidden) {
            for(auto& dir: hidden->dirs) {
                driver::println("  hidden:    {} of the files in {}", dir.names.size(), dir.path);
            }
        }
    }
    if(!commands.commands.empty()) {
        driver::println();
    }
    // The settings a rule decides; the JSON lists every one.
    bool decided = false;
    for(auto& setting: commands.settings) {
        if(setting.rule) {
            driver::println("{:<11}{} = {} ({})",
                            decided ? "" : "settings:",
                            setting.name,
                            setting.value,
                            *setting.rule);
            decided = true;
        }
    }
    driver::println("{}", decided ? "           the rest by default" : "settings:  the defaults");
}

int run(Command& opts) {
    if(!opts.path) {
        cli::print_usage<Command>("clice command");
        return 2;
    }
    auto read = read_project(opts.where);
    if(!read) {
        return print_error(read.error());
    }
    auto& [root, loaded] = *read;
    Spelling path(*opts.path, Spelling::cwd());
    if(!fs::is_file(path)) {
        LOG_ERROR("no such file: {}", path);
        return 1;
    }
    auto opened =
        open_at(root,
                std::move(loaded),
                {.load = Project::OpenOptions::Load::Databases, .files = {CanonicalPath(path)}});
    auto& project = opened->project;
    auto& files = project.file_table;
    auto file = files.intern(path);
    FileCommands commands{.file = files.display(file),
                          .settings = file_settings(project.rules, rule_path(files, file))};
    auto print = [&] {
        if(opts.json) {
            print_json(commands);
        } else {
            print_text(commands);
        }
    };
    auto entries = project.entries(file);
    if(entries.empty()) {
        LOG_ERROR("No compilation database lists {}", files.display(file));
        print();
        return 1;
    }
    llvm::SmallVector<CommandRef> refs;
    for(auto& entry: entries) {
        refs.push_back(project.apply_rules(file,
                                           {.base = entry.command,
                                            .source = CommandSource::Database,
                                            .spelling = entry.spelling}));
    }
    project.toolchain.warm(refs);
    assert(ranges::size(entries) == ranges::size(refs));
    for(auto [entry, ref]: views::zip(entries, refs)) {
        auto written = written_entry(project.cdb, entry);
        auto database = Spelling::absolute(project.cdb.source_path(entry.source));
        if(!written) {
            LOG_ERROR("{} changed while it was read; run the command again", database);
            return 2;
        }
        auto rendered = shown_command(project, ref);
        auto directory = Spelling::absolute(project.commands.get(ref.command).directory);
        commands.commands.push_back({
            .database = files.display(CanonicalPath(database)),
            .entry = std::move(*written),
            .resolved = {.directory = files.display(CanonicalPath(directory)),
                         .arguments = std::move(rendered.arguments)},
            .toolchain_error = std::move(rendered.error),
        });
        if(!rendered.hidden.dirs.empty()) {
            commands.commands.back().hidden = std::move(rendered.hidden);
        }
    }
    print();
    return 0;
}

/// The C-family sources `command` names among its arguments, as its
/// driver reads them: a file clang knows as C-family code by its suffix or
/// by the language selector before it, anchored where the compile runs,
/// `directory` moved by -working-directory.
llvm::SmallVector<Spelling> compiled_sources(llvm::ArrayRef<std::string> command,
                                             const Spelling& directory) {
    if(command.empty()) {
        return {};
    }
    auto family = ranges::contains(command, "--driver-mode=cl") ? CompilerFamily::ClangCL
                                                                : driver_family(command.front());
    std::vector<std::string> args(command.begin() + 1, command.end());
    auto options =
        cli::ParseOptions{.dash_dash_parsing = true, .visibility = family_visibility(family)};
    auto anchor = directory;
    std::string language;
    llvm::SmallVector<std::string> inputs;
    for(auto& parsed: parse_arguments(args, family, options)) {
        if(!parsed) {
            continue;
        }
        auto id = parsed->id;
        if(id == clang_options::OPT_working_directory) {
            anchor = Spelling(llvm::StringRef(parsed->values[0]), directory);
        } else if(id == clang_options::OPT_x) {
            llvm::StringRef selected(parsed->values[0]);
            language = selected == "none" ? "" : selected.str();
        } else if(id == clang_options::OPT__SLASH_Tc || id == clang_options::OPT__SLASH_Tp) {
            inputs.push_back(llvm::StringRef(parsed->values[0]).str());
        } else if(id == clang_options::OPT_INPUT) {
            auto input = parsed->values.empty() ? llvm::StringRef(parsed->spelling)
                                                : llvm::StringRef(parsed->values[0]);
            if(language.empty() ? is_c_family_file(input)
                                : is_c_family_type(clang::driver::types::lookupTypeForTypeSpecifier(
                                      language.c_str()))) {
                inputs.push_back(input.str());
            }
        }
    }
    llvm::SmallVector<Spelling> sources;
    for(auto& input: inputs) {
        sources.emplace_back(input, anchor);
    }
    return sources;
}

/// Convert the command given after --, which runs in the current
/// directory.
int convert_command(Project& project, llvm::ArrayRef<std::string> command, bool json) {
    auto directory = Spelling::cwd();
    auto sources = compiled_sources(command, directory);
    if(sources.size() != 1) {
        LOG_ERROR("The command names {} among its arguments; convert takes a command compiling one",
                  sources.empty()
                      ? "no C-family source"
                      : std::format("{} C-family sources ({})",
                                    sources.size(),
                                    llvm::join(views::transform(
                                                   sources,
                                                   [](const Spelling& source) -> llvm::StringRef {
                                                       return source;
                                                   }),
                                               ", ")));
        return 2;
    }
    auto entry = project.cdb.add_command(directory, sources.front(), command);
    if(!entry) {
        LOG_ERROR("Not a compile command: {}", join_command(command));
        return 2;
    }
    auto ref = project.apply_rules(
        entry->file,
        {.base = entry->command, .source = CommandSource::Database, .spelling = entry->spelling});
    project.toolchain.warm(ref);
    auto rendered = shown_command(project, ref, {.shadowed_dirs = false});
    if(json) {
        print_json(DatabaseEntry{.directory = directory.str(),
                                 .file = sources.front().str(),
                                 .arguments = rendered.arguments});
    } else {
        driver::println("{}", join_command(rendered.arguments));
    }
    if(rendered.error) {
        LOG_ERROR("The command stays a driver command: {}", *rendered.error);
        return 1;
    }
    return 0;
}

/// Convert every entry of the database `path` names, a .json file or a
/// directory holding a compile_commands.json, printing the database of
/// converted entries.
int convert_database(Project& project, const Spelling& path) {
    if(path::extension(path) != ".json" && !fs::is_directory(path)) {
        LOG_ERROR(
            "{}: a compilation database is a .json file, or a directory holding a "
            "compile_commands.json",
            path);
        return 2;
    }
    auto& cdb = project.cdb;
    auto& files = project.file_table;
    auto source = cdb.add_source(path);
    auto database = Spelling::absolute(cdb.source_path(source));
    auto written = read_database(database);
    if(!written) {
        LOG_ERROR("{}", written.error());
        return 2;
    }
    if(!cdb.load_source(source)) {
        LOG_ERROR("{} cannot be loaded; the warning above says why", database);
        return 2;
    }
    if(!written->loaded_by(cdb, source)) {
        LOG_ERROR("{} changed while it was read; run the command again", database);
        return 2;
    }

    llvm::DenseMap<std::uint32_t, CommandRef> refs;
    std::vector<CommandRef> all;
    for(auto& entry: cdb.entries()) {
        auto ref = project.apply_rules(
            entry.file,
            {.base = entry.command, .source = CommandSource::Database, .spelling = entry.spelling});
        refs.try_emplace(entry.ordinal, ref);
        all.push_back(ref);
    }
    project.toolchain.warm(all);

    // A relative directory is relative to the database's own; written out,
    // the database is read from anywhere.
    auto base = database.parent();
    std::size_t unconverted = 0;
    std::vector<codec::raw_value> converted;
    converted.reserve(written->entries.size());
    for(std::uint32_t index = 0; index < written->entries.size(); index += 1) {
        auto& value = written->entries[index];
        WrittenEntry entry;
        // A malformed entry, which clice skips, is left as it is.
        if(!json::from_string(value.data, entry)) {
            converted.push_back(std::move(value));
            continue;
        }
        auto ref = refs.find(index);
        if(!posix_entry(entry.directory, entry.argv())) {
            entry.directory = Spelling(entry.directory, base).str();
        } else if(ref != refs.end()) {
            // A database written inside Cygwin or MSYS2 converts to the
            // Windows paths clice read it as.
            entry.directory = project.commands.get(ref->second.command).directory;
            auto sp = ref->second.spelling.valid() ? ref->second.spelling
                                                   : files.default_spelling(ref->second.file);
            entry.file = files.spelling(sp).str();
        }
        // The command of one clice does not compile, another language's
        // source, is left as it is too.
        if(ref != refs.end()) {
            auto rendered = shown_command(project, ref->second, {.shadowed_dirs = false});
            if(rendered.error) {
                unconverted += 1;
            }
            entry.arguments = to_raw(rendered.arguments);
            entry.command = std::nullopt;
        }
        converted.push_back(to_raw(entry));
    }
    print_json(converted);
    if(unconverted != 0) {
        LOG_ERROR("{} of the entries stay driver commands: the warnings above say why",
                  unconverted);
        return 1;
    }
    return 0;
}

int run(Convert& convert) {
    auto read = read_project(convert.where);
    if(!read) {
        return print_error(read.error());
    }
    auto& [root, loaded] = *read;
    // The rules alone: what converts is the database or the command given.
    auto opened = open_at(root, std::move(loaded), {.load = Project::OpenOptions::Load::Rules});
    auto& project = opened->project;
    if(auto* given = std::get_if<CommandToConvert>(&convert.input)) {
        return convert_command(project, given->command, given->json);
    }
    auto& database = std::get<DatabaseToConvert>(convert.input).database;
    return convert_database(project, Spelling(database, Spelling::cwd()));
}

[[maybe_unused]] const bool added = cli::add_command<Subcommands>(dispatch<Command>);

}  // namespace

}  // namespace clice::driver
