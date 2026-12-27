module clice;

import :command.file_kind;
import :compile.compilation;
import :feature.code_actions;
import :feature.code_actions.action;
import :feature.formatting;
import :semantic.selection;

namespace clice::feature {

namespace action {

namespace {

constexpr std::array specs = {
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::FunctionDecl>(),
         .reach = Reach::Ancestors,
         .run = define,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::CXXRecordDecl>(),
         .reach = Reach::Innermost,
         .run = define,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::FunctionDecl>(),
         .reach = Reach::Ancestors,
         .run = declare,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::CXXRecordDecl>(),
         .reach = Reach::Innermost,
         .run = define_missing,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::FunctionDecl>(),
         .reach = Reach::Ancestors,
         .run = define_missing,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::CXXRecordDecl>(),
         .reach = Reach::Innermost,
         .run = implement_pure_virtuals,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::CXXRecordDecl>(),
         .reach = Reach::Innermost,
         .run = memberwise_constructor,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::CXXRecordDecl>(),
         .reach = Reach::Innermost,
         .run = special_members,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::CXXRecordDecl>(),
         .reach = Reach::Innermost,
         .run = reorder_definitions,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::FunctionDecl>(),
         .reach = Reach::Ancestors,
         .run = reorder_definitions,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::FunctionDecl>(),
         .reach = Reach::Ancestors,
         .run = change_signature,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::SwitchStmt>(),
         .reach = Reach::Ancestors,
         .run = populate_switch,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::TypeLoc>(),
         .reach = Reach::Innermost,
         .run = expand_deduced_type,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::FunctionDecl>(),
         .reach = Reach::Innermost,
         .run = remove_function,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::ParmVarDecl>(),
         .reach = Reach::Innermost,
         .run = member_from_parameter,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::UsingDirectiveDecl>(),
         .reach = Reach::Ancestors,
         .run = using_directive,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::TypeLoc>(),
         .reach = Reach::Ancestors,
         .run = add_using,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::DeclRefExpr>(),
         .reach = Reach::Ancestors,
         .run = add_using,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::UsingDecl>(),
         .reach = Reach::Ancestors,
         .run = drop_qualifiers,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::TypedefNameDecl>(),
         .reach = Reach::Ancestors,
         .run = drop_qualifiers,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::InitListExpr>(),
         .reach = Reach::Ancestors,
         .run = designated_initializers,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::Expr>(),
         .reach = Reach::Ancestors,
         .run = argument_comments,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::EnumDecl>(),
         .reach = Reach::Innermost,
         .run = scopify_enum,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::BinaryOperator>(),
         .reach = Reach::Ancestors,
         .run = swap_operands,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::Expr>(),
         .reach = Reach::Innermost,
         .run = extract_variable,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::Stmt>(),
         .reach = Reach::Innermost,
         .run = extract_function,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::VarDecl>(),
         .reach = Reach::Innermost,
         .run = extract_function,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::VarDecl>(),
         .reach = Reach::Innermost,
         .run = inline_variable,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::DeclRefExpr>(),
         .reach = Reach::Innermost,
         .run = inline_variable,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::Stmt>(),
         .reach = Reach::Innermost,
         .run = remove_braces,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::IfStmt>(),
         .reach = Reach::Ancestors,
         .run = swap_if_branches,
         .format = true},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::StringLiteral>(),
         .reach = Reach::Innermost,
         .run = toggle_raw_string,
         .format = false},
    Spec{.anchor = clang::ASTNodeKind::getFromNodeKind<clang::UserDefinedLiteral>(),
         .reach = Reach::Innermost,
         .run = toggle_raw_string,
         .format = false},
};

void format_actions(CompilationUnit& unit, std::vector<CodeAction>& actions, std::size_t from) {
    auto path = unit.file_path(unit.focus_file().file());
    for(auto& action: views::drop(actions, from)) {
        if(!action.edits.empty()) {
            action.edits = format_edits(path, unit.focus_file().content(), std::move(action.edits));
        }
        for(auto& file: action.files) {
            file.edits = format_edits(file.path,
                                      unit.file_content(unit.file_id(file.path)),
                                      std::move(file.edits));
        }
    }
}

/// Walk the ancestor chain of the selection's innermost node and offer
/// each spec its innermost matching node, once.
void enumerate(CompilationUnit& unit,
               const SelectionTree& tree,
               LocalSourceRange selection,
               bool focus_is_header,
               std::vector<CodeAction>& out) {
    const auto* innermost = tree.common_ancestor();
    if(!innermost) {
        return;
    }

    std::bitset<specs.size()> fired;
    for(const auto* node = innermost; node; node = node->parent) {
        auto kind = node->data.getNodeKind();
        for(auto [index, spec]: views::enumerate(specs)) {
            if(fired[index] || (spec.reach == Reach::Innermost && node != innermost) ||
               !spec.anchor.isBaseOf(kind)) {
                continue;
            }
            fired[index] = true;
            auto before = out.size();
            spec.run(Context{unit, *node, *innermost, selection, focus_is_header}, out);
            if(spec.format) {
                format_actions(unit, out, before);
            }
        }
    }
}

}  // namespace

}  // namespace action

auto code_actions(CompilationUnit& unit,
                  LocalSourceRange selection,
                  llvm::ArrayRef<protocol::CodeActionKind> only,
                  const IncludeCleanerResults* include_cleaner) -> std::vector<CodeAction> {
    std::vector<CodeAction> out;
    // An editor saving the file asks for this one alone.
    if(admits(only, protocol::CodeActionKind::SourceFixAll)) {
        action::fix_all(unit, out);
    }
    if(ranges::none_of(code_action_kinds, [&](std::string_view kind) {
           return kind != protocol::CodeActionKind::SourceFixAll && admits(only, kind);
       })) {
        return out;
    }
    auto path = unit.file_path(unit.focus_file().file());
    bool focus_is_header = is_header_path(path);
    action::fix_its(unit, selection, out);
    if(include_cleaner) {
        action::include_cleaner_fixes(*include_cleaner, selection, out);
    }
    action::add_include(unit, selection, out);
    action::using_for_correction(unit, selection, focus_is_header, out);
    action::nested_definition(unit, selection, out);
    auto created = out.size();
    action::create_from_usage(unit, selection, out);
    action::format_actions(unit, out, created);

    SelectionTree::create_each(unit, selection, [&](SelectionTree tree) {
        auto before = out.size();
        action::enumerate(unit, tree, selection, focus_is_header, out);
        return out.size() > before;
    });

    auto before = out.size();
    action::expand_macro(unit, selection, out);
    action::format_actions(unit, out, before);
    assert(ranges::all_of(out, [](const CodeAction& action) {
        return ranges::any_of(code_action_kinds,
                              [&](llvm::StringRef kind) { return kind == action.kind; });
    }));
    return out;
}

}  // namespace clice::feature
