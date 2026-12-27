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
        llvm::StringRef text = edit.text;
        if(text.starts_with("module;\n")) {
            if(opened_gmf) {
                edit.text.erase(0, llvm::StringRef("module;\n").size());
            } else {
                opened_gmf = true;
            }
        }
        if(!merged.empty() && merged.back().range.end == edit.range.begin) {
            merged.back().range.end = edit.range.end;
            merged.back().text += edit.text;
            continue;
        }
        merged.push_back(std::move(edit));
    }
    return merged;
}

std::vector<TextReplacement> remove_all_edits(const IncludeCleanerResults& results) {
    std::vector<TextReplacement> edits;
    edits.reserve(results.unused.size());
    for(const auto& item: results.unused) {
        edits.push_back({item.remove_range, ""});
    }
    return combine_edits(std::move(edits));
}

std::vector<TextReplacement> add_all_edits(const IncludeCleanerResults& results) {
    llvm::StringSet<> seen;
    std::vector<TextReplacement> edits;
    for(const auto& item: results.missing) {
        if(seen.insert(item.spelling).second) {
            edits.push_back(item.edit);
        }
    }
    return combine_edits(std::move(edits));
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
            .edits = {{{item.range.end, item.range.end}, "  // IWYU pragma: keep"}},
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

    auto remove_all = remove_all_edits(results);
    auto add_all = add_all_edits(results);
    if(matched_unused && results.unused.size() > 1) {
        out.push_back(CodeAction{
            .title = "Remove all unused includes",
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = remove_all,
        });
    }
    if(matched_missing && !add_all.empty()) {
        llvm::StringSet<> distinct_missing;
        for(const auto& item: results.missing) {
            distinct_missing.insert(item.spelling);
        }
        if(distinct_missing.size() > 1) {
            out.push_back(CodeAction{
                .title = "Add all missing includes",
                .kind = protocol::CodeActionKind::QuickFix,
                .edits = add_all,
            });
        }
    }
    if(!results.unused.empty() && !results.missing.empty()) {
        std::vector<TextReplacement> both;
        both.reserve(remove_all.size() + add_all.size());
        both.append_range(remove_all);
        both.append_range(add_all);
        out.push_back(CodeAction{
            .title = "Fix all includes",
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = combine_edits(std::move(both)),
        });
    }
}

}  // namespace clice::feature::action
