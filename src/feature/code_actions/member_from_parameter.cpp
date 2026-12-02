module clice;

import :compile.compilation;
import :feature.code_actions.action;

namespace clice::feature::action {

namespace {

/// The name a member holding the parameter takes: the parameter's, after
/// the convention every named field of the class follows, a trailing `_`
/// or a leading `m_`.
std::string member_name(const clang::CXXRecordDecl* record, llvm::StringRef parameter) {
    std::size_t named = 0;
    std::size_t suffixed = 0;
    std::size_t prefixed = 0;
    for(const auto* field: record->fields()) {
        auto name = field->getName();
        if(name.empty()) {
            continue;
        }
        named += 1;
        suffixed += name.size() > 1 && name.ends_with("_");
        prefixed += name.size() > 2 && name.starts_with("m_");
    }
    if(named != 0 && suffixed == named) {
        return std::format("{}_", parameter);
    }
    if(named != 0 && prefixed == named) {
        return std::format("m_{}", parameter);
    }
    return parameter.str();
}

}  // namespace

void member_from_parameter(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto& context = unit.context();
    const auto* param = ctx.node.get<clang::ParmVarDecl>();
    const auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(param->getDeclContext());
    if(!ctor || param->getName().empty() || param->isParameterPack() || param->isInvalidDecl()) {
        return;
    }
    // The definition takes the initializer, wherever this compile reads it.
    const auto* definition = llvm::dyn_cast_if_present<clang::CXXConstructorDecl>(
        ctor->getDefinition());
    if(!definition || !definition->getBody() || definition->isDelegatingConstructor() ||
       definition->isDefaulted() || llvm::isa<clang::CXXTryStmt>(definition->getBody())) {
        return;
    }
    // The definition's parameter is the one its body reads, under the name
    // the definition gives it.
    param = definition->getParamDecl(param->getFunctionScopeIndex());
    if(param->getName().empty()) {
        return;
    }
    const auto* record = ctor->getParent();
    if(record->isUnion() || record->isLambda() || !record->isThisDeclarationADefinition()) {
        return;
    }
    // A type naming the constructor's own template parameters has no
    // spelling in the class.
    auto type = param->getType();
    if(ctor->getDescribedFunctionTemplate() && type->isDependentType()) {
        return;
    }

    // No name the class's code looks up may find the member instead of
    // what it finds now.
    auto name = member_name(record, param->getName());
    auto* identifier = &context.Idents.get(name);
    if(!unqualified_lookup(record, identifier).empty()) {
        return;
    }

    // A reference to non-const is kept as one, anything else held as a
    // value: copied from a reference to const, moved from a parameter
    // taken by value or by rvalue reference when nothing else reads it,
    // which the move would leave empty.
    bool moves = false;
    if(!type->isLValueReferenceType() || type.getNonReferenceType().isConstQualified()) {
        bool owned = !type->isLValueReferenceType();
        type = type.getNonReferenceType().getUnqualifiedType();
        moves = owned && !type->isScalarType() && !param->isReferenced();
    }
    auto line = type_name(context, type, record, record->getBraceRange().getEnd(), name);
    if(!line) {
        return;
    }
    auto access = record->isClass() ? clang::AS_private : clang::AS_public;
    auto member = insert_members(unit, record, Member{access, *line + ";"});
    if(!member) {
        return;
    }

    // The initializer goes last: the member is declared last.
    auto value = moves ? std::format("std::move({})", param->getName()) : param->getName().str();
    auto initializer = std::format("{}({})", name, value);
    const clang::CXXCtorInitializer* last = nullptr;
    for(const auto* init: definition->inits()) {
        if(init->isWritten() && (!last || init->getSourceOrder() > last->getSourceOrder())) {
            last = init;
        }
    }
    std::optional<FileRange> anchor;
    std::string text;
    if(last) {
        anchor = editable_file_range(unit, last->getSourceRange());
        if(anchor) {
            anchor->range.begin = anchor->range.end;
        }
        text = ", " + initializer;
    } else {
        anchor = editable_file_range(unit, definition->getBody()->getBeginLoc());
        if(anchor) {
            anchor->range.end = anchor->range.begin;
        }
        text = std::format(": {} ", initializer);
    }
    if(!anchor) {
        return;
    }
    std::vector<Edit> edits{
        std::move(*member),
        {anchor->file, {anchor->range, std::move(text)}},
    };
    if(moves && !declares_std_move(unit, definition->getBeginLoc())) {
        if(anchor->file != unit.focus_file().file()) {
            return;
        }
        auto insertion = include_insertion(unit);
        edits.push_back({
            anchor->file,
            {{insertion.offset, insertion.offset}, insertion.text("<utility>")}
        });
    }
    CodeAction action{
        .title = std::format("Initialize member '{}' from '{}'", name, param->getName()),
        .kind = action_kind::member_from_parameter,
    };
    add_edits(unit, action, std::move(edits));
    out.push_back(std::move(action));
}

}  // namespace clice::feature::action
