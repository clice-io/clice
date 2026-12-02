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

/// Whether the class's objects can be copy-assigned, from anywhere.
bool copy_assignable(const clang::CXXRecordDecl* record) {
    return record->hasSimpleCopyAssignment() ||
           ranges::any_of(record->methods(), [](const clang::CXXMethodDecl* method) {
               return method->isCopyAssignmentOperator() && !method->isDeleted() &&
                      method->getAccess() == clang::AS_public;
           });
}

/// Whether the class's copy or move assignment is the compiler's, which a
/// reference member deletes.
bool assigns_by_default(const clang::CXXRecordDecl* record) {
    return record->hasSimpleCopyAssignment() || record->hasSimpleMoveAssignment() ||
           ranges::any_of(record->methods(), [](const clang::CXXMethodDecl* method) {
               return (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator()) &&
                      method->isDefaulted() && !method->isDeleted();
           });
}

/// Whether a member of class `held` works in `record` as the action
/// writes it: constructed from the parameter, moved when `moves`, else
/// copied; left to its default constructor in the class's other
/// constructors when there are `others`; copied, assigned and destroyed
/// wherever the class is now. A member's default constructor must be
/// public, as a base's need not.
bool holds(const clang::CXXRecordDecl* held,
           const clang::CXXRecordDecl* record,
           bool others,
           bool moves) {
    held = held->getDefinition();
    if(!held || held->isAbstract()) {
        return false;
    }
    if(const auto* destructor = held->getDestructor();
       destructor && (destructor->isDeleted() || destructor->getAccess() != clang::AS_public)) {
        return false;
    }
    bool defaults =
        default_constructible(held) &&
        ranges::none_of(held->ctors(), [](const clang::CXXConstructorDecl* other) {
            return other->isDefaultConstructor() && other->getAccess() != clang::AS_public;
        });
    bool copies = copy_constructible(held, record);
    return (moves ? move_constructible(held, record) : copies) && (!others || defaults) &&
           (copies || !copy_constructible(record, record)) &&
           (!copy_assignable(record) || copy_assignable(held));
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
    const auto* definition =
        llvm::dyn_cast_if_present<clang::CXXConstructorDecl>(ctor->getDefinition());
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
    if(record->isUnion() || !record->isThisDeclarationADefinition()) {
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
    // taken by value or by rvalue reference to non-const when nothing else
    // reads it, which the move would leave empty.
    bool moves = false;
    if(!type->isLValueReferenceType() || type.getNonReferenceType().isConstQualified()) {
        // No copy constructor takes a volatile object.
        if(type.getNonReferenceType().isVolatileQualified()) {
            return;
        }
        bool owned =
            !type->isLValueReferenceType() && !type.getNonReferenceType().isConstQualified();
        type = type.getNonReferenceType().getUnqualifiedType();
        moves = owned && !type->isScalarType() && !param->isReferenced();
    }
    // An array member is initialized from no array.
    if(type->isArrayType()) {
        return;
    }
    // The class must do with the member what it does today: construct it
    // from the parameter, leave it to default initialization in its other
    // constructors, and copy and assign as it does now.
    bool others = ranges::any_of(record->decls(), [&](const clang::Decl* decl) {
        const auto* other =
            llvm::dyn_cast_if_present<clang::CXXConstructorDecl>(decl->getAsFunction());
        return other && other->getCanonicalDecl() != ctor->getCanonicalDecl() &&
               !other->isImplicit() && !other->isDeleted() &&
               !(other->isCopyOrMoveConstructor() && other->isDefaulted());
    });
    if(type->isReferenceType()) {
        if(others || assigns_by_default(record)) {
            return;
        }
    } else if(type->isDependentType()) {
        // A type the class template's arguments decide: each instantiation
        // of the constructor in this compile holds its own.
        // One of a class nested in a template has its instantiations
        // elsewhere.
        const auto* pattern = record->getDescribedClassTemplate();
        if(!pattern) {
            return;
        }
        auto index = param->getFunctionScopeIndex();
        for(const auto* specialization: pattern->specializations()) {
            for(const auto* instance: specialization->ctors()) {
                const auto* from = instance->getInstantiatedFromMemberFunction();
                if(!from || from->getCanonicalDecl() != ctor->getCanonicalDecl()) {
                    continue;
                }
                // A template argument of an lvalue reference type makes the
                // member one, which no move initializes.
                auto instance_type = instance->getParamDecl(index)->getType();
                const auto* held = instance_type.getNonReferenceType()->getAsCXXRecordDecl();
                if((moves && instance_type->isLValueReferenceType() &&
                    !param->getType()->isLValueReferenceType()) ||
                   (held && !holds(held, specialization, others, moves))) {
                    return;
                }
            }
        }
    } else if(const auto* held = type->getAsCXXRecordDecl()) {
        // The member's class is complete where the member goes.
        held = held->getDefinition();
        if(!held ||
           !unit.before(held->getBraceRange().getEnd(), record->getBraceRange().getEnd())) {
            return;
        }
        moves = moves && move_constructible(held, record);
        if(!holds(held, record, others, moves)) {
            return;
        }
    }
    if(!declared_before(unit, type, record->getBraceRange().getEnd())) {
        return;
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
        // A pack expansion's `...` lies past the initializer's range.
        anchor = editable_file_range(unit,
                                     last->isPackExpansion() ? last->getEllipsisLoc()
                                                             : last->getSourceRange().getEnd());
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
