module clice;

import :compile.include_cleaner;
import :feature.document_links;
import :index.format;
import :index.indexing.tu_index;
import :support.text;
import :syntax.token;
import :vfs.file_system;
import :worker.preamble_index;

namespace clice::worker {

namespace {

template <template <typename> typename Seq>
struct LinkOf {
    LocalSourceRange range;
    Seq<char> target;
};

template <template <typename> typename Seq>
struct IncludeOf {
    Seq<char> spelled;
    Seq<char> resolved;
    std::uint32_t hash_offset = 0;
    std::uint32_t line = 0;
    std::uint8_t angled = 0;
};

template <template <typename> typename Seq>
struct MacroRefOf {
    Seq<char> name;
    Seq<char> def_file;
    std::uint32_t def_offset = 0;
    std::uint32_t ref_offset = 0;
    std::uint8_t explicit_ref = 1;
};

template <template <typename> typename Seq>
struct StringPairOf {
    Seq<char> key;
    Seq<char> value;
};

template <template <typename> typename Seq>
struct ExporterListOf {
    Seq<char> key;
    Seq<Seq<char>> exporters;
};

template <template <typename> typename Seq>
struct IncludeRecordOf {
    Seq<IncludeOf<Seq>> includes;
    Seq<MacroRefOf<Seq>> macro_refs;
    Seq<StringPairOf<Seq>> iwyu_public;
    Seq<ExporterListOf<Seq>> iwyu_export_by;
    Seq<ExporterListOf<Seq>> std_iwyu_export_by;
    Seq<Seq<char>> non_self_contained;
    Seq<Seq<char>> should_keep;
    std::uint32_t open_keep_blocks = 0;
    std::uint32_t open_export_blocks = 0;
};

/// The state before the TU index in a `.pch.idx`.
template <template <typename> typename Seq>
struct PreambleStateOf {
    /// index::index_format_version: the TU index after it is read by the
    /// same build.
    std::uint32_t format_version = 0;
    std::uint64_t text_hash = 0;
    std::uint32_t text_size = 0;
    Seq<LinkOf<Seq>> links;
    Seq<std::uint32_t> inactive_regions;
    Seq<std::uint8_t> open_conditionals;
    Seq<char> diagnostics;
    IncludeRecordOf<Seq> includes;
    /// 1 for a preamble `.pch.idx` carrying a trailing TU index; 0 for a
    /// whole-file base PCH carrying include-cleaner pragmas alone.
    std::uint8_t has_index = 1;
};

using PreambleState = PreambleStateOf<codec::blob::Owned>;
using OwnedIncludeRecord = IncludeRecordOf<codec::blob::Owned>;

void pack_pragmas(OwnedIncludeRecord& out, const include_cleaner::Pragmas& pragmas) {
    out.iwyu_public.reserve(pragmas.iwyu_public.size());
    for(const auto& [k, v]: pragmas.iwyu_public) {
        out.iwyu_public.push_back({.key = k, .value = v});
    }
    out.iwyu_export_by.reserve(pragmas.iwyu_export_by.size());
    for(const auto& [k, list]: pragmas.iwyu_export_by) {
        out.iwyu_export_by.push_back({.key = k, .exporters = list});
    }
    out.std_iwyu_export_by.reserve(pragmas.std_iwyu_export_by.size());
    for(const auto& [k, list]: pragmas.std_iwyu_export_by) {
        out.std_iwyu_export_by.push_back({.key = k, .exporters = list});
    }
    out.non_self_contained = pragmas.non_self_contained;
    out.should_keep = pragmas.should_keep;
}

OwnedIncludeRecord pack_includes(const include_cleaner::PreambleRecord& record) {
    OwnedIncludeRecord out;
    out.includes.reserve(record.includes.size());
    for(const auto& inc: record.includes) {
        out.includes.push_back({
            .spelled = inc.spelled,
            .resolved = inc.resolved,
            .hash_offset = inc.hash_offset,
            .line = inc.line,
            .angled = static_cast<std::uint8_t>(inc.angled ? 1 : 0),
        });
    }
    out.macro_refs.reserve(record.macro_refs.size());
    for(const auto& macro: record.macro_refs) {
        out.macro_refs.push_back({
            .name = macro.name,
            .def_file = macro.def_file,
            .def_offset = macro.def_offset,
            .ref_offset = macro.ref_offset,
            .explicit_ref = static_cast<std::uint8_t>(macro.explicit_ref ? 1 : 0),
        });
    }
    pack_pragmas(out, record.pragmas);
    out.open_keep_blocks = record.open_blocks.keep;
    out.open_export_blocks = record.open_blocks.exports;
    return out;
}

template <typename View>
include_cleaner::PreambleRecord unpack_includes(const View& view) {
    include_cleaner::PreambleRecord out;
    out.includes.reserve(view.includes.size());
    for(std::uint32_t i = 0; i < view.includes.size(); i += 1) {
        auto& inc = view.includes[i];
        out.includes.push_back({
            .spelled = std::string(llvm::StringRef(inc.spelled)),
            .resolved = std::string(llvm::StringRef(inc.resolved)),
            .hash_offset = inc.hash_offset,
            .line = inc.line,
            .angled = inc.angled != 0,
        });
    }
    out.macro_refs.reserve(view.macro_refs.size());
    for(std::uint32_t i = 0; i < view.macro_refs.size(); i += 1) {
        auto& macro = view.macro_refs[i];
        out.macro_refs.push_back({
            .name = std::string(llvm::StringRef(macro.name)),
            .def_file = std::string(llvm::StringRef(macro.def_file)),
            .def_offset = macro.def_offset,
            .ref_offset = macro.ref_offset,
            .explicit_ref = macro.explicit_ref != 0,
        });
    }
    out.pragmas.iwyu_public.reserve(view.iwyu_public.size());
    for(std::uint32_t i = 0; i < view.iwyu_public.size(); i += 1) {
        auto& entry = view.iwyu_public[i];
        out.pragmas.iwyu_public.emplace_back(std::string(llvm::StringRef(entry.key)),
                                             std::string(llvm::StringRef(entry.value)));
    }
    out.pragmas.iwyu_export_by.reserve(view.iwyu_export_by.size());
    for(std::uint32_t i = 0; i < view.iwyu_export_by.size(); i += 1) {
        auto& entry = view.iwyu_export_by[i];
        std::vector<std::string> exporters;
        exporters.reserve(entry.exporters.size());
        for(std::uint32_t j = 0; j < entry.exporters.size(); j += 1) {
            exporters.emplace_back(llvm::StringRef(entry.exporters[j]));
        }
        out.pragmas.iwyu_export_by.emplace_back(std::string(llvm::StringRef(entry.key)),
                                                std::move(exporters));
    }
    out.pragmas.std_iwyu_export_by.reserve(view.std_iwyu_export_by.size());
    for(std::uint32_t i = 0; i < view.std_iwyu_export_by.size(); i += 1) {
        auto& entry = view.std_iwyu_export_by[i];
        std::vector<std::string> exporters;
        exporters.reserve(entry.exporters.size());
        for(std::uint32_t j = 0; j < entry.exporters.size(); j += 1) {
            exporters.emplace_back(llvm::StringRef(entry.exporters[j]));
        }
        out.pragmas.std_iwyu_export_by.emplace_back(std::string(llvm::StringRef(entry.key)),
                                                    std::move(exporters));
    }
    out.pragmas.non_self_contained.reserve(view.non_self_contained.size());
    for(std::uint32_t i = 0; i < view.non_self_contained.size(); i += 1) {
        out.pragmas.non_self_contained.emplace_back(llvm::StringRef(view.non_self_contained[i]));
    }
    out.pragmas.should_keep.reserve(view.should_keep.size());
    for(std::uint32_t i = 0; i < view.should_keep.size(); i += 1) {
        out.pragmas.should_keep.emplace_back(llvm::StringRef(view.should_keep[i]));
    }
    out.open_blocks = {.keep = view.open_keep_blocks, .exports = view.open_export_blocks};
    return out;
}

/// The file: the state's size in the first `header` bytes, the state, then
/// the TU index, each starting where a blob is read in place.
constexpr std::size_t header = std::max<std::size_t>(codec::blob::alignment, sizeof(std::uint64_t));

std::size_t aligned(std::size_t offset) {
    return (offset + codec::blob::alignment - 1) / codec::blob::alignment * codec::blob::alignment;
}

std::vector<std::byte> frame_state(const PreambleState& state, llvm::ArrayRef<std::byte> index) {
    auto encoded = index::encode(state);
    std::vector<std::byte> bytes(aligned(header + encoded.size()));
    std::uint64_t size = encoded.size();
    std::memcpy(bytes.data(), &size, sizeof(size));
    std::memcpy(bytes.data() + header, encoded.data(), encoded.size());
    bytes.insert(bytes.end(), index.begin(), index.end());
    return bytes;
}

}  // namespace

std::vector<std::byte> encode_preamble_index(llvm::StringRef preamble_text,
                                             llvm::ArrayRef<std::byte> index,
                                             llvm::ArrayRef<feature::DocumentLink> links,
                                             llvm::ArrayRef<std::uint32_t> inactive_regions,
                                             llvm::ArrayRef<std::uint8_t> open_conditionals,
                                             llvm::StringRef diagnostics,
                                             const include_cleaner::PreambleRecord& includes) {
    PreambleState state{
        .format_version = index::index_format_version,
        .text_hash = llvm::xxh3_64bits(preamble_text),
        .text_size = static_cast<std::uint32_t>(preamble_text.size()),
        .inactive_regions = inactive_regions.vec(),
        .open_conditionals = open_conditionals.vec(),
        .diagnostics = diagnostics.str(),
        .includes = pack_includes(includes),
    };
    for(auto& link: links) {
        state.links.push_back({.range = link.range, .target = link.target});
    }
    return frame_state(state, index);
}

std::vector<std::byte> encode_base_pch_index(const include_cleaner::Pragmas& pragmas) {
    PreambleState state{
        .format_version = index::index_format_version,
        .has_index = 0,
    };
    pack_pragmas(state.includes, pragmas);
    return frame_state(state, {});
}

std::shared_ptr<PreambleIndex> open_preamble_index(llvm::StringRef path, bool verified) {
    if(path.empty()) {
        return nullptr;
    }
    auto file = fs::File::open(path);
    if(!file) {
        return nullptr;
    }
    auto buffer = llvm::MemoryBuffer::getOpenFile(file->native_handle(),
                                                  path,
                                                  /*FileSize=*/-1,
                                                  /*RequiresNullTerminator=*/false,
                                                  /*IsVolatile=*/false);
    if(!buffer) {
        return nullptr;
    }
    // A stale or truncated pair must never crash the server: both parts are
    // deep-verified, and every embedded shard blob once — queries then run
    // unchecked. Anything failing reads as "pair missing" and the PCH is
    // rebuilt.
    auto bytes = (*buffer)->getBuffer();
    std::uint64_t size = 0;
    if(bytes.size() < header) {
        return nullptr;
    }
    std::memcpy(&size, bytes.data(), sizeof(size));
    if(size > bytes.size() - header) {
        return nullptr;
    }
    auto* state = index::verify_root<PreambleState>(bytes.substr(header, size), "preamble state");
    if(!state) {
        return nullptr;
    }
    auto tail_offset = aligned(header + size);
    if(tail_offset > bytes.size()) {
        return nullptr;
    }
    auto tail = bytes.substr(tail_offset);
    auto result = std::make_shared<PreambleIndex>();
    if(state->has_index != 0) {
        result->index = index::TUIndex::from_bytes(tail);
        if(!result->index.loaded() || (!verified && !result->index.verify_shards())) {
            return nullptr;
        }
        result->mapped = std::move(*buffer);
    } else if(!tail.empty()) {
        return nullptr;
    }
    result->text_hash = state->text_hash;
    result->text_size = state->text_size;
    for(std::uint32_t i = 0; i < state->links.size(); i += 1) {
        auto& link = state->links[i];
        result->links.push_back({.range = link.range, .target = std::string(link.target)});
    }
    result->inactive_regions = llvm::ArrayRef<std::uint32_t>(state->inactive_regions).vec();
    result->open_conditionals = llvm::ArrayRef<std::uint8_t>(state->open_conditionals).vec();
    result->diagnostics = std::string(llvm::StringRef(state->diagnostics));
    result->includes = unpack_includes(state->includes);
    return result;
}

}  // namespace clice::worker
