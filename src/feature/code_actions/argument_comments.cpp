module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :semantic.decls;
import :semantic.display;
import :support.text;

namespace clice::feature::action {

namespace {

/// The identifier a block comment holds alone, `/* display */`, with a
/// trailing `=` when `assigning`: `/*width=*/`; empty when it holds
/// anything else.
llvm::StringRef commented_name(llvm::StringRef comment, bool assigning) {
    if(!comment.consume_front("/*") || !comment.consume_back("*/")) {
        return {};
    }
    comment = comment.trim();
    if(assigning && !comment.consume_back("=")) {
        return {};
    }
    comment = comment.rtrim();
    if(comment.empty() || !clang::isAsciiIdentifierStart(comment.front()) ||
       !ranges::all_of(comment, [](char c) { return clang::isAsciiIdentifierContinue(c); })) {
        return {};
    }
    return comment;
}

/// The name the declarations of a function give its parameter: spelled,
/// else written in a comment right after an unnamed one, as headers that
/// leave their parameters unnamed often do (`Display* /* display */`).
/// Leading underscores, which standard libraries reserve, are dropped.
std::string parameter_name(CompilationUnit& unit, const clang::ParmVarDecl* param) {
    if(auto named = decls::named_parameters(*param); !named.empty()) {
        return named.front()->getName().ltrim('_').str();
    }
    const auto* function = llvm::dyn_cast<clang::FunctionDecl>(param->getDeclContext());
    if(!function) {
        return {};
    }
    auto index = param->getFunctionScopeIndex();
    for(const auto* redecl: function->redecls()) {
        if(index >= redecl->getNumParams()) {
            continue;
        }
        auto end = redecl->getParamDecl(index)->getEndLoc();
        if(end.isInvalid() || end.isMacroID()) {
            continue;
        }
        auto written = unit.written_at(end);
        if(unit.is_builtin_file(written.file)) {
            continue;
        }
        auto after = unit.file_content(written.file)
                         .drop_front(written.offset + unit.token_length(end))
                         .ltrim();
        if(auto close = after.find("*/");
           after.starts_with("/*") && close != llvm::StringRef::npos) {
            if(auto name = commented_name(after.take_front(close + 2), false); !name.empty()) {
                return name.ltrim('_').str();
            }
        }
    }
    return {};
}

/// Names compared as clang-tidy's bugprone-argument-comment does by
/// default: ignoring case, and underscores at either end.
bool same_name(llvm::StringRef left, llvm::StringRef right) {
    return left.trim('_').equals_insensitive(right.trim('_'));
}

/// The call an action on the selection is about: the innermost one around
/// it, up to the statement holding it, that calls a function or a
/// constructor by name with an argument list written out, but no operator
/// written as one.
struct Call {
    const clang::FunctionDecl* callee = nullptr;
    llvm::ArrayRef<const clang::Expr*> arguments;

    /// Whether the explicit object parameter is passed before the name, out
    /// of the arguments (`s.draw(10)` calling `draw(this S& self, int)`).
    bool object_outside = false;
};

std::optional<Call> call_at(const SelectionTree::Node& node) {
    for(const auto* current = &node; current && current->get<clang::Expr>();
        current = current->parent) {
        if(const auto* call = current->get<clang::CallExpr>()) {
            if(llvm::isa<clang::CXXOperatorCallExpr, clang::UserDefinedLiteral>(call) ||
               !call->getDirectCallee()) {
                return std::nullopt;
            }
            llvm::ArrayRef<const clang::Expr*> arguments(call->getArgs(), call->getNumArgs());
            if(call->usesMemberSyntax()) {
                arguments = arguments.drop_front();
            }
            return Call{call->getDirectCallee(), arguments, call->usesMemberSyntax()};
        }
        if(const auto* construct = current->get<clang::CXXConstructExpr>()) {
            const auto* ctor = construct->getConstructor();
            if(construct->getParenOrBraceRange().isInvalid() || ctor->isCopyOrMoveConstructor()) {
                continue;
            }
            return Call{
                ctor,
                {construct->getArgs(), construct->getNumArgs()}
            };
        }
    }
    return std::nullopt;
}

}  // namespace

void argument_comments(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto call = call_at(ctx.node);
    if(!call || call->callee->isTemplated()) {
        return;
    }
    auto forwarded = decls::resolve_forwarding_params(call->callee);
    llvm::ArrayRef<const clang::ParmVarDecl*> params(forwarded);
    if(call->object_outside) {
        params = params.drop_front();
    }

    auto content = unit.focus_file().content();
    auto comments = unit.comments(unit.focus_file().file());
    std::vector<TextReplacement> inserted;
    std::vector<TextReplacement> corrected;
    std::string corrected_title;
    for(auto [param, argument]: views::zip(params, call->arguments)) {
        if(llvm::isa<clang::CXXDefaultArgExpr, clang::PackExpansionExpr>(argument) ||
           decls::underlying_pack_type(param)) {
            break;
        }
        auto name = parameter_name(unit, param);
        auto range = editable_range(unit, argument->getSourceRange());
        if(name.empty() || !range) {
            continue;
        }
        // The comment right before the argument, nothing but whitespace
        // between.
        auto after = ranges::lower_bound(comments, range->begin, {}, [](const auto& comment) {
            return comment.range.begin;
        });
        if(after != comments.begin()) {
            auto comment = std::prev(after)->range;
            if(content.slice(comment.end, range->begin).trim().empty()) {
                auto text = content.slice(comment.begin, comment.end);
                auto written = commented_name(text, true);
                if(!written.empty() && !same_name(written, name)) {
                    auto fixed = std::format("/*{}=*/", name);
                    corrected_title = std::format("Change '{}' to '{}'", text, fixed);
                    corrected.push_back({comment, std::move(fixed)});
                }
                continue;
            }
        }
        if(display::identifier_of(argument) == name) {
            continue;
        }
        inserted.push_back({
            {range->begin, range->begin},
            std::format("/*{}=*/", name)
        });
    }
    if(!inserted.empty()) {
        out.push_back(CodeAction{
            .title = "Add argument name comments",
            .kind = action_kind::argument_comments,
            .edits = std::move(inserted),
        });
    }
    if(!corrected.empty()) {
        out.push_back(CodeAction{
            .title = corrected.size() == 1
                         ? std::move(corrected_title)
                         : std::format("Fix {} argument name comments", corrected.size()),
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = std::move(corrected),
        });
    }
}

}  // namespace clice::feature::action
