module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :feature.code_actions;
import :feature.formatting;

namespace clice::feature::action {

namespace {

/// Code as a fix's title shows it: its first line past the line breaks it
/// starts with, cut short.
std::string title_code(llvm::StringRef code) {
    if(code == "\n") {
        return R"(\n)";
    }
    code = code.ltrim("\r\n");
    auto shown = code.split('\n').first.take_front(50);
    return shown.size() == code.size() ? shown.str() : std::format("{}…", shown);
}

/// clangd's title for a one-edit fix — "change 'a' to 'b'", "remove 'a'",
/// "insert 'b'" — else the diagnostic's message.
std::string fix_title(llvm::StringRef content, const Diagnostic& diagnostic) {
    if(diagnostic.fix.size() != 1) {
        return diagnostic.message;
    }
    const auto& edit = diagnostic.fix.front();
    auto removed = content.substr(edit.range.begin, edit.range.length());
    std::string title;
    if(!removed.empty() && !edit.text.empty()) {
        title = std::format("change '{}' to '{}'", title_code(removed), title_code(edit.text));
    } else if(!removed.empty()) {
        title = std::format("remove '{}'", title_code(removed));
    } else if(!edit.text.empty()) {
        title = std::format("insert '{}'", title_code(edit.text));
    } else {
        return diagnostic.message;
    }
    ranges::replace(title, '\n', ' ');
    return title;
}

/// A fix's edits as the focus file takes them. clang-tidy inserts an
/// include into a file without one at its first byte, which in a module
/// unit is before its declaration, where no directive may go: there it
/// goes where an added include goes, the first one of an action opening
/// the global module fragment (`insertion`, shared by the fixes an action
/// applies together). And a check whose fix removes code counts on the
/// cleanup clang-tidy does as it applies the fix.
std::vector<TextReplacement> fix_edits(CompilationUnit& unit,
                                       const Diagnostic& main,
                                       llvm::ArrayRef<TextReplacement> fix,
                                       std::optional<IncludeInsertion>& insertion) {
    std::vector<TextReplacement> edits(fix.begin(), fix.end());
    if(unit.is_named_module()) {
        for(auto& edit: edits) {
            llvm::StringRef header = edit.text;
            if(edit.range.begin == 0 && edit.range.length() == 0 &&
               header.consume_front("#include ")) {
                // The fragment the first include opens holds the others.
                if(insertion) {
                    insertion->opens_fragment = false;
                } else {
                    insertion = include_insertion(unit);
                }
                edit = {
                    {insertion->offset, insertion->offset},
                    insertion->text(header.trim())
                };
            }
        }
    }
    // Only a removal leaves anything dangling: cleaning up after a mere
    // replacement drops the comma of an empty macro argument on its line.
    if(main.id.source != DiagnosticSource::ClangTidy ||
       ranges::none_of(edits, [](const TextReplacement& edit) { return edit.text.empty(); })) {
        return edits;
    }
    return cleanup_edits(unit.file_path(unit.focus_file().file()),
                         unit.focus_file().content(),
                         std::move(edits));
}

std::vector<TextReplacement> fix_edits(CompilationUnit& unit,
                                       const Diagnostic& main,
                                       llvm::ArrayRef<TextReplacement> fix) {
    std::optional<IncludeInsertion> insertion;
    return fix_edits(unit, main, fix, insertion);
}

/// The line an edit adds when it adds an include, whether it opens the
/// global module fragment for it or not; nullopt for any other edit.
std::optional<llvm::StringRef> added_include(const TextReplacement& edit) {
    llvm::StringRef text = edit.text;
    text.consume_front("module;\n");
    if(edit.range.length() != 0 || !text.starts_with("#include ")) {
        return std::nullopt;
    }
    return text;
}

/// Whether two edits of fixes computed apart cannot apply together: they
/// change the same text, or are made at one place, which leaves their
/// order to a guess. Includes added at one place all go there.
bool clash(const TextReplacement& kept, const TextReplacement& edit) {
    auto& one = kept.range;
    auto& other = edit.range;
    if(added_include(kept) && added_include(edit)) {
        return false;
    }
    return (one.begin < other.end && other.begin < one.end) || one.begin == other.begin;
}

/// The main fixes of `diagnostics` applied together, in the file's order:
/// a fix clashing with an earlier one is left for the next time, once the
/// file compiles again with the earlier one in place; an edit another fix
/// makes alike is made once.
std::vector<TextReplacement> merged_fixes(CompilationUnit& unit,
                                          llvm::ArrayRef<const Diagnostic*> diagnostics) {
    std::vector<const Diagnostic*> ordered(diagnostics.begin(), diagnostics.end());
    ranges::stable_sort(ordered, {}, [](const Diagnostic* diagnostic) {
        return diagnostic->range.begin;
    });

    auto same = [](const TextReplacement& kept, const TextReplacement& edit) {
        if(kept.range != edit.range) {
            return false;
        }
        auto line = added_include(edit);
        return line ? added_include(kept) == line : kept.text == edit.text;
    };
    std::optional<IncludeInsertion> insertion;
    std::vector<TextReplacement> merged;
    for(const auto* diagnostic: ordered) {
        auto opened = insertion;
        auto edits = fix_edits(unit, *diagnostic, diagnostic->fix, opened);
        std::erase_if(edits, [&](const TextReplacement& edit) {
            return ranges::any_of(merged, [&](const auto& kept) { return same(kept, edit); });
        });
        if(ranges::any_of(edits, [&](const TextReplacement& edit) {
               return ranges::any_of(merged, [&](const auto& kept) { return clash(kept, edit); });
           })) {
            continue;
        }
        insertion = opened;
        merged.append_range(std::move(edits));
    }
    ranges::stable_sort(merged, {}, [](const TextReplacement& edit) { return edit.range.begin; });
    return merged;
}

/// The focus file's diagnostics carrying a fix of their own.
auto fixable(CompilationUnit& unit) {
    return unit.diagnostics() | views::filter([&](const Diagnostic& diagnostic) {
               return unit.focus_file().contains(diagnostic.fid) && !diagnostic.fix.empty();
           }) |
           views::transform([](const Diagnostic& diagnostic) { return &diagnostic; });
}

}  // namespace

void fix_its(CompilationUnit& unit, LocalSourceRange selection, std::vector<CodeAction>& out) {
    auto content = unit.focus_file().content();
    // A kind is what an editor shows a diagnostic by: a check, a warning
    // option, else the diagnostic itself.
    llvm::StringSet<> offered;
    for(const auto& main: unit.diagnostics()) {
        if(!unit.focus_file().contains(main.fid) || !main.range.intersects(selection)) {
            continue;
        }
        if(!main.fix.empty()) {
            out.push_back(CodeAction{
                .title = fix_title(content, main),
                .kind = protocol::CodeActionKind::QuickFix,
                .edits = fix_edits(unit, main, main.fix),
            });
            auto code = main.id.diagnostic_code();
            auto same_kind = ranges::to<std::vector<const Diagnostic*>>(
                fixable(unit) | views::filter([&](const Diagnostic* diagnostic) {
                    return !diagnostic->error_by_default &&
                           diagnostic->id.source == main.id.source &&
                           diagnostic->id.diagnostic_code() == code;
                }));
            if(same_kind.size() > 1 && offered.insert(code).second) {
                out.push_back(CodeAction{
                    .title = std::format("Apply every '{}' fix in the file", code),
                    .kind = protocol::CodeActionKind::QuickFix,
                    .edits = merged_fixes(unit, same_kind),
                });
            }
        }
        // A note's fix is an alternative the note itself describes.
        for(const auto& note: main.notes) {
            if(!note.fix.empty()) {
                out.push_back(CodeAction{
                    .title = note.message,
                    .kind = protocol::CodeActionKind::QuickFix,
                    .edits = fix_edits(unit, main, note.fix),
                });
            }
        }
    }
}

void fix_all(CompilationUnit& unit, std::vector<CodeAction>& out) {
    // An error's fix is the compiler's guess at what was meant, a typo's
    // correction among them, which may well compile: each is the user's
    // call, as clang-tidy's `--fix` leaves them without `--fix-errors`.
    auto warnings = ranges::to<std::vector<const Diagnostic*>>(
        fixable(unit) |
        views::filter([](const Diagnostic* diagnostic) { return !diagnostic->error_by_default; }));
    auto edits = merged_fixes(unit, warnings);
    if(!edits.empty()) {
        out.push_back(CodeAction{
            .title = "Apply every fix in the file",
            .kind = protocol::CodeActionKind::SourceFixAll,
            .edits = std::move(edits),
        });
    }
}

}  // namespace clice::feature::action
