module clice;

import :compile.compilation;
import :feature.code_actions;
import :feature.code_actions.action;
import :feature.include_cleaner;

namespace clice::feature::action {

namespace {

/// Combine non-overlapping deletions and insertions (possibly sharing the
/// same offset or boundary) into disjoint, ordered edits that every LSP
/// client applies deterministically.
std::vector<TextReplacement> combine_edits(std::vector<TextReplacement> edits) {
    ranges::stable_sort(edits, [](const TextReplacement& a, const TextReplacement& b) {
        return std::tuple(a.range.begin, a.range.end) < std::tuple(b.range.begin, b.range.end);
    });
    std::vector<TextReplacement> merged;
    bool opened_gmf = false;
    for(auto& edit: edits) {
        // HeaderIncludes::insert runs per missing header against the unchanged
        // buffer, so each replacement in a module unit without a GMF prepends
        // `module;\n`; keep it once when combining edits.
        if(llvm::StringRef(edit.text).starts_with("module;\n")) {
            if(opened_gmf) {
                edit.text.erase(0, llvm::StringRef("module;\n").size());
            } else {
                opened_gmf = true;
            }
        }
        if(!merged.empty() && edit.range.begin <= merged.back().range.end) {
            merged.back().range.end = std::max(merged.back().range.end, edit.range.end);
            merged.back().text += edit.text;
            continue;
        }
        merged.push_back(std::move(edit));
    }
    return merged;
}

std::vector<TextReplacement> raw_remove_edits(const IncludeCleanerResults& results) {
    std::vector<TextReplacement> edits;
    edits.reserve(results.unused.size());
    for(const auto& item: results.unused) {
        edits.push_back({item.remove_range, ""});
    }
    return edits;
}

std::vector<TextReplacement> raw_add_edits(const IncludeCleanerResults& results) {
    llvm::StringSet<> seen;
    std::vector<TextReplacement> edits;
    for(const auto& item: results.missing) {
        if(seen.insert(item.spelling).second) {
            edits.push_back(item.edit);
        }
    }
    return edits;
}

}  // namespace

void include_cleaner_fixes(const IncludeCleanerResults& results,
                           LocalSourceRange selection,
                           std::vector<CodeAction>& out) {
    if(results.empty()) {
        return;
    }

    bool matched_unused = false;
    for(const auto& item: results.unused) {
        if(!item.range.intersects(selection)) {
            continue;
        }
        matched_unused = true;
        out.push_back(CodeAction{
            .title = std::format("Remove #include {}", item.header),
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = {{item.remove_range, ""}},
        });
        out.push_back(CodeAction{
            .title = "Add // IWYU pragma: keep",
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = {item.keep_edit},
        });
    }

    bool matched_missing = false;
    llvm::StringSet<> offered_missing;
    for(const auto& item: results.missing) {
        if(!item.range.intersects(selection)) {
            continue;
        }
        matched_missing = true;
        if(offered_missing.insert(item.spelling).second) {
            out.push_back(CodeAction{
                .title = std::format("Add #include {}", item.spelling),
                .kind = protocol::CodeActionKind::QuickFix,
                .edits = {item.edit},
            });
        }
    }

    if(!matched_unused && !matched_missing) {
        return;
    }

    auto raw_removes = raw_remove_edits(results);
    auto raw_adds = raw_add_edits(results);
    if(matched_unused && raw_removes.size() > 1) {
        out.push_back(CodeAction{
            .title = "Remove all unused includes",
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = combine_edits(raw_removes),
        });
    }
    if(matched_missing && raw_adds.size() > 1) {
        out.push_back(CodeAction{
            .title = "Add all missing includes",
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = combine_edits(raw_adds),
        });
    }
    if(!raw_removes.empty() && !raw_adds.empty()) {
        std::vector<TextReplacement> both;
        both.reserve(raw_removes.size() + raw_adds.size());
        both.append_range(raw_removes);
        both.append_range(raw_adds);
        out.push_back(CodeAction{
            .title = "Fix all includes",
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = combine_edits(std::move(both)),
        });
    }
}

}  // namespace clice::feature::action
