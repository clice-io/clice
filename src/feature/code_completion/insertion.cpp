module clice;

import :command.file_kind;
import :command.search_config;
import :feature.code_actions;
import :feature.code_completion;
import :feature.protocol;
import :index.query;
import :index.query.reach;
import :syntax.dependency_graph;
import :syntax.include_pragmas;
import :syntax.include_resolver;
import :syntax.lexer;
import :vfs.dir_cache;
import :vfs.file_system;
import :vfs.file_table;
import :vfs.path;

namespace clice::feature {

namespace {

/// `path` between the delimiters of an angled or a quoted include.
std::string delimit(llvm::StringRef path, bool angled) {
    return angled ? std::format("<{}>", path) : std::format(R"("{}")", path);
}

/// `argument`, quotes or brackets included, as an IWYU pragma names the
/// header to include instead: with the delimiters `delimiters` asks for,
/// else as written.
std::string pragma_argument(llvm::StringRef argument, const IncludeDelimiters& delimiters) {
    bool delimited = (argument.starts_with('"') && argument.ends_with('"')) ||
                     (argument.starts_with('<') && argument.ends_with('>'));
    if(argument.size() <= 2 || !delimited) {
        return argument.str();
    }
    auto path = argument.drop_front().drop_back();
    auto angled = delimiters.angled_for(path);
    return angled ? delimit(path, *angled) : argument.str();
}

/// The header, quotes or brackets included, an `#include` for `candidate`
/// names in `file`: a standard name's from the standard library's own
/// table (the C library's for a C file, `c`), another's the first of the
/// headers declaring it (index::declaring_headers) an include brings
/// (IncludeArguments). None when only a library's internal header is known.
std::optional<std::string> include_for(const index::IndexQuery& query,
                                       const ScopeCandidate& candidate,
                                       bool c,
                                       Fid file,
                                       IncludeArguments& arguments) {
    namespace stdlib = clang::tooling::stdlib;
    std::string qualifier;
    for(const auto& segment: candidate.scope) {
        qualifier += segment + "::";
    }
    if(auto symbol = stdlib::Symbol::named(qualifier,
                                           candidate.name,
                                           c ? stdlib::Lang::C : stdlib::Lang::CXX)) {
        if(auto header = symbol->header()) {
            return header->name().str();
        }
    }
    for(auto header: index::declaring_headers(query, candidate.symbol, file)) {
        if(auto argument = arguments.of(header)) {
            return argument;
        }
    }
    return std::nullopt;
}

bool exports_header(llvm::ArrayRef<std::string> exports,
                    llvm::StringRef exporter_path,
                    llvm::StringRef header_path) {
    for(llvm::StringRef name: exports) {
        auto beside = path::join(path::parent(exporter_path), name);
        path::normalize(beside);
        if(header_path == beside) {
            return true;
        }
        if(header_path.size() > name.size() && header_path.ends_with(name) &&
           path::is_separator(header_path[header_path.size() - name.size() - 1])) {
            return true;
        }
    }
    return false;
}

}  // namespace

std::optional<bool> IncludeDelimiters::angled_for(llvm::StringRef path) const {
    auto matches = [&](const kotatsu::GlobPattern& glob) {
        return glob.match(path);
    };
    if(ranges::any_of(quoted, matches)) {
        return false;
    }
    if(ranges::any_of(angled, matches)) {
        return true;
    }
    return std::nullopt;
}

std::optional<std::string> include_argument(IncludeNames& names,
                                            const IncludeDelimiters& delimiters,
                                            CanonicalRef header,
                                            bool exclude_toolchain) {
    auto name = names.of(header);
    if(!name || (exclude_toolchain && name->found == IncludeName::Found::Toolchain)) {
        return std::nullopt;
    }
    using enum IncludeName::Found;
    // LIMITATION: quotes for a header -I finds name another file where one
    // of the same path sits next to the including file or under -iquote
    // (a src/config.h beside an include/config.h), which quotes find
    // first. Only a project with two headers of one name meets it.
    bool angled = name->found == Toolchain ||
                  delimiters.angled_for(name->path).value_or(name->found == System);
    return delimit(name->path, angled);
}

IncludeArguments::IncludeArguments(const FileTable& files,
                                   const DependencyGraph& graph,
                                   Fid file,
                                   const SearchConfig& search,
                                   vfs::Scope& scope,
                                   const IncludeDelimiters& delimiters) :
    files(files), graph(graph), file(file), names(search, files.spelling(file), scope),
    delimiters(delimiters) {}

std::optional<std::string> IncludeArguments::of(Fid header, bool exclude_toolchain) {
    llvm::SmallVector<Fid, 4> visited;
    return follow(header, exclude_toolchain, visited);
}

const IncludePragmas& IncludeArguments::pragmas_of(Fid header) {
    auto [it, inserted] = pragmas.try_emplace(header);
    if(inserted) {
        auto path = files.resolve(header);
        if(auto read = vfs::read_observed(path)) {
            it->second = include_pragmas(read->text, dialect_of(path, std::nullopt));
        }
    }
    return it->second;
}

std::optional<std::string> IncludeArguments::follow(Fid header,
                                                    bool exclude_toolchain,
                                                    llvm::SmallVectorImpl<Fid>& visited) {
    auto path = files.resolve(header);
    if(header == file || is_context_header_path(path) || ranges::contains(visited, header)) {
        return std::nullopt;
    }
    visited.push_back(header);
    auto& own = pragmas_of(header);
    if(!own.include_instead.empty()) {
        return pragma_argument(own.include_instead, delimiters);
    }
    if(!own.is_private) {
        return include_argument(names, delimiters, path, exclude_toolchain);
    }
    // An export names the private header as its includer wrote it:
    // beside the includer, or under a search directory.
    for(auto includer: graph.get_includers(header)) {
        if(exports_header(pragmas_of(includer).exports, files.resolve(includer), path)) {
            if(auto argument = follow(includer, exclude_toolchain, visited)) {
                return argument;
            }
        }
    }
    return std::nullopt;
}

auto finish_completion(protocol::CompletionList list,
                       const IncludePlace& include,
                       llvm::ArrayRef<ScopeCandidate> candidates,
                       const index::IndexQuery& query,
                       const DependencyGraph& graph,
                       Fid file,
                       const SearchConfig& search,
                       const IncludeDelimiters& delimiters,
                       std::uint32_t limit) -> protocol::CompletionList {
    IncludeInsertion insertion{.opens_fragment = include.opens_fragment};
    vfs::Scope scope(query.file_table().dirs);
    IncludeArguments arguments(query.file_table(), graph, file, search, scope, delimiters);
    std::vector<protocol::CompletionItem> kept;
    kept.reserve(list.items.size());
    for(auto& item: list.items) {
        if(auto symbol = data_symbol(item.data)) {
            item.data.reset();
            auto candidate = ranges::find(candidates, *symbol, &ScopeCandidate::symbol);
            assert(candidate != candidates.end() && "the worker names a candidate it was given");
            auto header = include_for(query, *candidate, include.c, file, arguments);
            if(!header) {
                continue;
            }
            protocol::TextEdit edit{
                .range = {include.position, include.position},
                .new_text = insertion.text(*header),
            };
            item.additional_text_edits = std::vector{std::move(edit)};
        }
        kept.push_back(std::move(item));
    }
    auto limited = completion_list(std::move(kept), limit);
    limited.is_incomplete = limited.is_incomplete || list.is_incomplete;
    return limited;
}

}  // namespace clice::feature
