module clice;

import :compile.compilation;
import :feature.code_actions.action;

namespace clice::feature::action {

namespace {

/// The field a written element of a designated list initializes; null
/// for any other designator: an array's, or a chain naming a member of a
/// member (C's `.a.b = 1`).
const clang::FieldDecl* designated_field(const clang::Expr* element) {
    const auto* designated = llvm::dyn_cast<clang::DesignatedInitExpr>(element);
    if(!designated || designated->size() != 1 ||
       !designated->getDesignator(0)->isFieldDesignator()) {
        return nullptr;
    }
    return designated->getDesignator(0)->getFieldDecl();
}

}  // namespace

void designated_initializers(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto& dialect = unit.lang_options();
    if(dialect.CPlusPlus ? !dialect.CPlusPlus20 : !dialect.C99) {
        return;
    }
    const auto* list = ctx.node.get<clang::InitListExpr>();
    const auto* semantic = list->isSemanticForm() ? list : list->getSemanticForm();
    const auto* written =
        list->isSemanticForm() && list->getSyntacticForm() ? list->getSyntacticForm() : list;
    if(!semantic || semantic->containsErrors() || semantic->isTypeDependent() ||
       semantic->isValueDependent()) {
        return;
    }
    // A union initializes one member, and a base no designator names.
    const auto* record = semantic->getType()->getAsRecordDecl();
    const auto* cxx_record = llvm::dyn_cast_if_present<clang::CXXRecordDecl>(record);
    if(!record || record->isUnion() || (cxx_record && cxx_record->getNumBases() != 0)) {
        return;
    }
    llvm::SmallVector<const clang::FieldDecl*> fields;
    for(const auto* field: record->fields()) {
        if(field->isUnnamedBitField()) {
            continue;
        }
        if(field->getName().empty()) {
            return;
        }
        fields.push_back(field);
    }

    // Each written element with the field it initializes: positional ones
    // in order, which elides no braces of a member's own list.
    auto elements = written->inits();
    bool designated = !elements.empty() && llvm::isa<clang::DesignatedInitExpr>(elements.front());
    llvm::SmallVector<std::pair<const clang::Expr*, const clang::FieldDecl*>> initialized;
    for(auto [index, element]: views::enumerate(elements)) {
        const clang::FieldDecl* field = nullptr;
        if(designated) {
            field = designated_field(element);
        } else if(!llvm::isa<clang::DesignatedInitExpr>(element) &&
                  static_cast<std::size_t>(index) < fields.size()) {
            field = fields[index];
            // An element of a member's own list, its braces elided.
            auto type = field->getType();
            if(llvm::isa<clang::PackExpansionExpr>(element) ||
               (type->isAggregateType() && !llvm::isa<clang::InitListExpr>(element) &&
                !unit.context().hasSameUnqualifiedType(element->getType(), type))) {
                return;
            }
        }
        if(!field) {
            return;
        }
        initialized.emplace_back(element, field);
    }
    // C lets a designator name a member again, which overrides the first.
    if(designated && ranges::adjacent_find(initialized, [](const auto& left, const auto& right) {
                         return left.second->getFieldIndex() >= right.second->getFieldIndex();
                     }) != initialized.end()) {
        return;
    }

    auto brace = editable_range(unit, written->getRBraceLoc());
    if(!brace) {
        return;
    }
    // A member nothing initializes takes `{}` from its place in the order,
    // as it did left out; one with a default member initializer is left
    // out, as that initializer is what it takes.
    auto empty = [&](const clang::FieldDecl* field) -> llvm::StringRef {
        if(dialect.CPlusPlus) {
            return "{}";
        }
        return field->getType()->isScalarType() ? "0" : "{0}";
    };
    std::vector<TextReplacement> edits;
    llvm::SmallVector<std::string> missing;
    std::size_t next = 0;
    for(const auto* field: fields) {
        if(next == initialized.size() || initialized[next].second != field) {
            // A flexible array member takes no initializer of its own.
            if(!field->hasInClassInitializer() && !field->getType()->isIncompleteArrayType()) {
                missing.push_back(std::format(".{} = {}", field->getName(), empty(field)));
            }
            continue;
        }
        auto range = editable_range(unit, initialized[next].first->getSourceRange());
        if(!range) {
            return;
        }
        std::string text;
        for(auto& designator: missing) {
            text += designator + ", ";
        }
        missing.clear();
        if(!designated) {
            text += std::format(".{} = ", field->getName());
        }
        if(!text.empty()) {
            edits.push_back({
                {range->begin, range->begin},
                std::move(text)
            });
        }
        next += 1;
    }
    if(!missing.empty()) {
        auto at = brace->begin;
        std::string text = llvm::join(missing, ", ");
        if(!initialized.empty()) {
            auto last = editable_range(unit, initialized.back().first->getSourceRange());
            if(!last) {
                return;
            }
            at = last->end;
            text.insert(0, ", ");
        }
        edits.push_back({
            {at, at},
            std::move(text)
        });
    }
    if(edits.empty()) {
        return;
    }
    out.push_back(CodeAction{
        .title = "Use designated initializers",
        .kind = action_kind::designated_initializers,
        .edits = std::move(edits),
    });
}

}  // namespace clice::feature::action
