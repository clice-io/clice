module clice;

import :command.file_kind;
import :feature.counterparts;
import :feature.query;
import :index.project_index;
import :index.query;
import :index.shard;
import :index.symbol;
import :semantic.symbol;
import :syntax.dependency_graph;
import :syntax.scan;
import :vfs.file_table;
import :vfs.path;

namespace clice::feature {

namespace {

/// Which side of the split between declaring and defining a file is on.
enum class Side : std::uint8_t {
    /// Headers, module interface units, and the internal partitions the
    /// index finds imported.
    Interface,
    /// Sources, module implementation units, the other internal partitions,
    /// and the template definitions a header pulls in (`.inl`, `.tpp`,
    /// ...).
    Implementation,
    /// `.inc` and `.def` files: pieces of their includers' text, with no
    /// counterpart of their own.
    Fragment,
};

Side classify(FileTable& files,
              const DependencyGraph& graph,
              const index::ProjectIndex& project,
              Fid file) {
    llvm::StringRef path = files.resolve(file);
    auto extension = path::extension(path);
    if(extension == ".inc" || extension == ".def") {
        return Side::Fragment;
    }
    if(is_context_header_path(path)) {
        return Side::Implementation;
    }
    // An internal partition the other units of its module import declares
    // for them, as a header does; one none imports can only define what its
    // module declares, as an implementation unit does.
    if(graph.internal_partition(file)) {
        bool imported = false;
        project.for_each_importer(file, [&](Fid) { imported = true; });
        return imported ? Side::Interface : Side::Implementation;
    }
    if(is_header_path(path) || !graph.module_of(file).empty()) {
        return Side::Interface;
    }
    return Side::Implementation;
}

constexpr unsigned shared_bit = 4;
constexpr unsigned name_bit = 2;
constexpr unsigned module_bit = 1;

/// The kinds of evidence a candidate has as bits, a stronger kind a higher
/// bit.
unsigned signals(const CounterpartCandidate& candidate) {
    return (candidate.overlap > 0 ? shared_bit : 0) | (candidate.same_name ? name_bit : 0) |
           (candidate.module.empty() ? 0 : module_bit);
}

/// The search for a file's counterparts: each way of pairing adds the
/// candidates it finds to `found`, with what pairs them.
struct Pairing {
    query::Context& ctx;
    FileTable& files;
    const DependencyGraph& graph;
    llvm::ArrayRef<Fid> members;
    Fid file;
    CanonicalRef self;
    Side side;

    llvm::DenseMap<Fid, Side> sides{};
    llvm::DenseMap<Fid, const index::Shard*> shards{};
    llvm::DenseMap<Fid, CounterpartCandidate> found{};

    /// How many of the file's declarations (on the interface side) or
    /// definitions (on the implementation side) some candidate shares.
    std::uint32_t paired = 0;

    Side side_of(Fid other) {
        auto [it, inserted] = sides.try_emplace(other);
        if(inserted) {
            it->second = classify(files, graph, ctx.query.project(), other);
        }
        return it->second;
    }

    const index::Shard* shard_of(Fid other) {
        auto [it, inserted] = shards.try_emplace(other);
        if(inserted) {
            it->second = ctx.query.declaring_shard(other);
        }
        return it->second;
    }

    /// The module declaration of a unit's text as the build last saw it.
    const ScanResult* declaration_of(Fid unit) {
        auto hash = files.disk.seen_hash(unit);
        if(!hash) {
            return nullptr;
        }
        auto& scans = graph.quick_scans.results;
        auto it = scans.find({unit, *hash});
        return it != scans.end() ? it->second.get() : nullptr;
    }

    /// Directory steps from the file's directory to `other`'s.
    std::uint32_t distance_to(CanonicalRef other) const {
        auto from = path::components(path::parent(self));
        auto to = path::components(path::parent(other));
        auto [a, b] = ranges::mismatch(from, to);
        return static_cast<std::uint32_t>(ranges::distance(a, from.end()) +
                                          ranges::distance(b, to.end()));
    }

    /// The files on the other side sharing the file's declarations and
    /// definitions: where each declaration is defined, and which interface
    /// files declare a definition's symbol — open buffers, and the files
    /// the symbol record lists as referencing it.
    void pair_by_declarations() {
        auto* own = shard_of(file);
        if(!own) {
            return;
        }
        constexpr std::uint8_t declares = 1;
        constexpr std::uint8_t defines = 2;
        llvm::DenseMap<index::SymbolHash, std::uint8_t> written;
        own->for_each_relation([&](index::SymbolHash hash, const index::Relation& relation) {
            if(relation.kind == RelationKind::Declaration) {
                written[hash] |= declares;
            } else if(relation.kind == RelationKind::Definition) {
                written[hash] |= defines;
            }
            return true;
        });
        // The kinds whose declaration and definition can sit in separate
        // files.
        constexpr SymbolKind separable[] = {
            SymbolKind::Class,
            SymbolKind::Struct,
            SymbolKind::Union,
            SymbolKind::Enum,
            SymbolKind::Function,
            SymbolKind::Method,
            SymbolKind::Operator,
            SymbolKind::Variable,
        };
        for(auto [hash, bits]: written) {
            auto symbol = ctx.query.symbol_info(hash, file);
            if(!symbol || !ranges::contains(separable, symbol->kind)) {
                continue;
            }
            if(side == Side::Interface) {
                if(bits != declares) {
                    continue;
                }
                auto definer = ctx.query.definition_file(hash);
                if(definer.valid() && definer != file && side_of(definer) == Side::Implementation) {
                    found[definer].overlap += 1;
                    paired += 1;
                }
                continue;
            }
            if(!(bits & defines)) {
                continue;
            }
            llvm::SmallDenseSet<Fid, 4> declaring;
            auto consider = [&](Fid other) {
                return other != file && side_of(other) == Side::Interface;
            };
            ctx.query.for_each_live_file(hash, RelationKind::Declaration, [&](Fid other) {
                if(consider(other)) {
                    declaring.insert(other);
                }
            });
            ctx.query.project().for_each_file(hash, index::SymbolFiles::Declaring, [&](Fid other) {
                auto* other_shard = consider(other) ? shard_of(other) : nullptr;
                if(!other_shard) {
                    return;
                }
                other_shard->relations_of(hash,
                                          RelationKind::Declaration,
                                          [&](const index::Relation&) {
                                              declaring.insert(other);
                                              return false;
                                          });
            });
            for(auto other: declaring) {
                found[other].overlap += 1;
            }
            paired += declaring.empty() ? 0 : 1;
        }
    }

    /// The module a unit on the implementation side implements: an
    /// implementation unit's, or that of an internal partition the index
    /// finds no unit importing; empty for any other file.
    llvm::StringRef implemented_module(Fid unit) {
        if(graph.internal_partition(unit)) {
            return side_of(unit) == Side::Implementation ? graph.module_of(unit).split(':').first
                                                         : llvm::StringRef();
        }
        auto* declared = declaration_of(unit);
        return declared && declared->is_implementation_unit()
                   ? llvm::StringRef(declared->module_name)
                   : llvm::StringRef();
    }

    /// A unit implementing a module pairs with the interface of its module,
    /// a primary module interface with every unit implementing it.
    void pair_by_module() {
        if(auto module = implemented_module(file); !module.empty()) {
            for(auto interface: graph.lookup_module(module)) {
                if(!graph.is_std_module(interface)) {
                    found[interface].module = module.str();
                }
            }
            return;
        }
        auto provided = graph.module_of(file);
        if(provided.empty() || provided.contains(':')) {
            return;
        }
        for(auto unit: members) {
            if(implemented_module(unit) == provided) {
                found[unit].module = provided.str();
            }
        }
    }

    /// Whether one of the two files includes the other, or reads it through
    /// other headers from a directory named as the other's:
    /// `lib/Sema/Sema.cpp` reaches `include/clang/Sema/Sema.h` through
    /// `SemaInternal.h`, while nearly every source of a project reads its
    /// `Support/` headers that way.
    bool linked(Fid other, llvm::StringRef other_path) const {
        auto includes = [&](Fid includer, Fid target) {
            return ranges::contains(graph.get_all_includes(includer), target);
        };
        if(includes(file, other) || includes(other, file)) {
            return true;
        }
        return path::shared_trailing_directories(self, other_path) > 0 &&
               (graph.reaches(other, file) || graph.reaches(file, other));
    }

    /// The project's files of the same name on the other side: in the
    /// file's own directory, or elsewhere in the project when the two are
    /// linked — a header under `include/` and the source under `src/`
    /// including it, not two files of separate parts sharing a name, nor a
    /// system header and a project source. Of those the nearest — by
    /// directory steps, then by the directory names the two end in alike,
    /// as `clang/lib/Driver/` beats `clang/tools/driver/` for
    /// `clang/include/clang/Driver/Driver.h` — and any other the evidence so
    /// far already holds.
    void pair_by_name() {
        auto stem = path::stem(self);
        auto directory = path::parent(self);
        auto root = ctx.root;
        bool rooted = !root.empty() && path::is_within(self, root);
        using Nearness = std::pair<std::uint32_t, std::size_t>;
        llvm::SmallVector<std::pair<Fid, Nearness>> named;
        for(auto other: graph.all_files()) {
            auto other_path = files.resolve(other);
            if(other == file || !llvm::StringRef(path::stem(other_path)).equals_insensitive(stem)) {
                continue;
            }
            auto other_side = side_of(other);
            if(other_side == Side::Fragment || other_side == side) {
                continue;
            }
            if(path::parent(other_path) != directory &&
               !(rooted && path::is_within(other_path, root) && linked(other, other_path))) {
                continue;
            }
            // Includers keep naming a header deleted from disk.
            if(!fs::is_file(other_path)) {
                continue;
            }
            named.emplace_back(other,
                               Nearness(distance_to(other_path),
                                        path::shared_trailing_directories(self, other_path)));
        }
        if(named.empty()) {
            return;
        }
        auto nearer = [](const Nearness& a, const Nearness& b) {
            return std::pair(a.first, b.second) < std::pair(b.first, a.second);
        };
        auto nearest = ranges::min(views::values(named), nearer);
        for(auto [other, nearness]: named) {
            if(nearness == nearest || found.contains(other)) {
                found[other].same_name = true;
            }
        }
    }
};

Pairing pairing_of(query::Context& ctx,
                   const DependencyGraph& graph,
                   llvm::ArrayRef<Fid> members,
                   Fid file) {
    auto& files = ctx.query.file_table();
    return {
        .ctx = ctx,
        .files = files,
        .graph = graph,
        .members = members,
        .file = file,
        .self = files.resolve(file),
        .side = classify(files, graph, ctx.query.project(), file),
    };
}

/// The candidates every way of pairing finds that are on disk, ranked; none
/// for a fragment.
CounterpartRanking ranked(Pairing& pairing) {
    if(pairing.side == Side::Fragment) {
        return {};
    }
    pairing.pair_by_declarations();
    pairing.pair_by_module();
    pairing.pair_by_name();
    std::vector<CounterpartCandidate> candidates;
    for(auto& [other, candidate]: pairing.found) {
        auto other_path = pairing.files.resolve(other);
        if(!fs::is_file(other_path)) {
            continue;
        }
        candidate.file = other;
        candidate.path = pairing.files.display(other);
        candidate.distance = pairing.distance_to(other_path);
        candidates.push_back(std::move(candidate));
    }
    return rank_counterparts(std::move(candidates));
}

}  // namespace

CounterpartRanking rank_counterparts(std::vector<CounterpartCandidate> candidates) {
    ranges::sort(candidates, [](const CounterpartCandidate& a, const CounterpartCandidate& b) {
        if(signals(a) != signals(b)) {
            return signals(a) > signals(b);
        }
        if(a.overlap != b.overlap) {
            return a.overlap > b.overlap;
        }
        if(a.distance != b.distance) {
            return a.distance < b.distance;
        }
        return a.path < b.path;
    });
    auto beats = [](const CounterpartCandidate& a, const CounterpartCandidate& b) {
        auto has = signals(a) & ~module_bit;
        auto other = signals(b) & ~module_bit;
        if((has & other) != other || a.overlap < b.overlap) {
            return false;
        }
        if(has != other) {
            return true;
        }
        if(b.overlap > 0) {
            return a.overlap >= 2 * b.overlap;
        }
        return !a.module.empty() && b.module.empty();
    };
    bool decisive =
        !candidates.empty() &&
        ranges::all_of(views::drop(candidates, 1), [&](const CounterpartCandidate& candidate) {
            return beats(candidates.front(), candidate);
        });
    return {.candidates = std::move(candidates), .decisive = decisive};
}

query::Result<CounterpartsResult> counterparts(query::Context& ctx,
                                               const DependencyGraph& graph,
                                               llvm::ArrayRef<Fid> members,
                                               const Spelling& path) {
    if(!fs::is_file(path)) {
        return std::unexpected(std::format("no such file: {}", path));
    }
    auto& files = ctx.query.file_table();
    auto file = files.intern(path);
    CounterpartsResult result{.file = files.display(file)};
    auto pairing = pairing_of(ctx, graph, members, file);
    if(pairing.side == Side::Fragment) {
        return result;
    }
    if(!ctx.query.project().shard(file)) {
        ctx.unindexed.push_back(result.file);
    }
    auto ranking = ranked(pairing);
    bool interface = pairing.side == Side::Interface;
    for(auto& candidate: ranking.candidates) {
        CounterpartEntry entry{.path = std::move(candidate.path)};
        if(candidate.overlap > 0) {
            entry.reasons.push_back(std::format("{} {} of {} {}{}",
                                                interface ? "defines" : "declares",
                                                candidate.overlap,
                                                pairing.paired,
                                                interface ? "declaration" : "definition",
                                                pairing.paired == 1 ? "" : "s"));
        }
        if(candidate.same_name) {
            entry.reasons.emplace_back("same name");
        }
        if(!candidate.module.empty()) {
            entry.reasons.push_back(
                interface ? std::format("implements module {}", candidate.module)
                          : std::format("interface of module {}", candidate.module));
        }
        result.candidates.push_back(std::move(entry));
    }
    if(ranking.decisive) {
        result.preferred = result.candidates.front().path;
    }
    return result;
}

std::vector<ModuleUnit> module_units(query::Context& ctx,
                                     const DependencyGraph& graph,
                                     llvm::ArrayRef<Fid> members,
                                     Fid file,
                                     llvm::StringRef module) {
    auto pairing = pairing_of(ctx, graph, members, file);
    llvm::DenseMap<Fid, ModuleUnit::Kind> units;
    for(auto& entry: graph.modules()) {
        auto [owner, partition] = entry.getKey().split(':');
        if(owner != module) {
            continue;
        }
        for(auto provider: entry.getValue()) {
            if(graph.is_std_module(provider)) {
                continue;
            }
            units[provider] = graph.internal_partition(provider)
                                  ? ModuleUnit::Kind::InternalPartition
                                  : ModuleUnit::Kind::Interface;
        }
    }
    for(auto unit: members) {
        auto* scanned = pairing.declaration_of(unit);
        if(scanned && scanned->is_implementation_unit() && scanned->module_name == module) {
            units[unit] = ModuleUnit::Kind::Implementation;
        }
    }
    units.erase(file);

    pairing.pair_by_declarations();
    pairing.pair_by_name();
    std::vector<CounterpartCandidate> candidates;
    for(auto [unit, kind]: units) {
        auto unit_path = pairing.files.resolve(unit);
        if(!fs::is_file(unit_path)) {
            continue;
        }
        auto candidate = pairing.found.lookup(unit);
        candidate.file = unit;
        candidate.path = pairing.files.display(unit);
        candidate.module = module.str();
        candidate.distance = pairing.distance_to(unit_path);
        candidates.push_back(std::move(candidate));
    }
    std::vector<ModuleUnit> ranked;
    for(auto& candidate: rank_counterparts(std::move(candidates)).candidates) {
        ranked.push_back({.file = candidate.file, .kind = units.lookup(candidate.file)});
    }
    return ranked;
}

llvm::SmallVector<Fid> counterpart_files(query::Context& ctx,
                                         const DependencyGraph& graph,
                                         llvm::ArrayRef<Fid> members,
                                         Fid file) {
    auto pairing = pairing_of(ctx, graph, members, file);
    return ranges::to<llvm::SmallVector<Fid>>(ranked(pairing).candidates |
                                              views::transform(&CounterpartCandidate::file));
}

}  // namespace clice::feature
