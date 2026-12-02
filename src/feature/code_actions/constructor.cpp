module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :semantic.template_resolver;

namespace clice::feature::action {

namespace {

/// Whether a derived class's constructor can leave `record` to its
/// default constructor: one it declares must be neither deleted nor
/// private; the implicit one exists only without user-declared
/// constructors, and is deleted by a reference member or a const one
/// that is not const-default-constructible without an initializer, or
/// by a base or member that cannot default-construct itself.
bool default_constructible(const clang::CXXRecordDecl* record) {
    record = record->getDefinition();
    if(!record || record->isInvalidDecl()) {
        return false;
    }
    for(const auto* ctor: record->ctors()) {
        if(ctor->isDefaultConstructor()) {
            return !ctor->isDeleted() && ctor->getAccess() != clang::AS_private;
        }
    }
    if(record->hasUserDeclaredConstructor()) {
        return false;
    }
    for(const auto& base: record->bases()) {
        const auto* base_record = base.getType()->getAsCXXRecordDecl();
        if(!base_record || !default_constructible(base_record)) {
            return false;
        }
    }
    for(const auto* field: record->fields()) {
        if(field->hasInClassInitializer()) {
            continue;
        }
        auto type = field->getASTContext().getBaseElementType(field->getType());
        if(type->isReferenceType()) {
            return false;
        }
        const auto* member = type->getAsCXXRecordDecl();
        if(member && !default_constructible(member)) {
            return false;
        }
        if(type.isConstQualified() && (!member || !member->allowConstDefaultInit())) {
            return false;
        }
    }
    return true;
}

}  // namespace

void memberwise_constructor(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    const auto* record = ctx.node.get<clang::CXXRecordDecl>();
    // A class still being typed has no closing brace for the constructor
    // to go before.
    if(!record->isThisDeclarationADefinition() || record->isInvalidDecl() || record->isUnion() ||
       record->getName().empty() || record->getBraceRange().getEnd().isInvalid()) {
        return;
    }
    // A base without a usable default constructor would need its own
    // initializer; the constructor initializes the fields alone.
    for(const auto& base: record->bases()) {
        const auto* base_record = base.getType()->getAsCXXRecordDecl();
        if(!base_record || !default_constructible(base_record)) {
            return;
        }
    }

    std::vector<const clang::FieldDecl*> fields;
    for(const auto* field: record->fields()) {
        if(field->getName().empty() || field->getType()->isArrayType()) {
            return;
        }
        fields.push_back(field);
    }
    if(fields.empty()) {
        return;
    }
    for(const auto* ctor: record->ctors()) {
        if(!ctor->isImplicit() && ctor->getNumParams() == fields.size()) {
            return;
        }
    }

    auto& context = unit.context();
    std::string parameters;
    std::string initializers;
    bool moves_any = false;
    for(auto [index, field]: views::enumerate(fields)) {
        auto type = field->getType();
        bool moves = type->isRValueReferenceType();
        if(!type->isReferenceType()) {
            type = type.getUnqualifiedType();
            const auto* tag = llvm::dyn_cast_if_present<clang::CXXRecordDecl>(
                unit.get<types::TemplateResolver>().resolve_tag(type));
            const auto* member = tag ? tag->getDefinition() : nullptr;
            bool copies = !member || copy_constructible(member, record);
            if(!copies && !move_constructible(member, record)) {
                return;
            }
            // Whether a dependent type copies, only its instantiation
            // tells: by value and moved, the parameter takes copyable and
            // move-only arguments alike.
            // FIXME: an instantiation with a reference (`Box<int&>`) then
            // fails: the moved parameter cannot bind the reference member;
            // `std::forward<T>` would take both, in an unusual spelling.
            if(!copies || (type->isDependentType() && !type->isScalarType())) {
                moves = true;
            } else if(!type->isScalarType()) {
                type = context.getLValueReferenceType(type.withConst());
            }
        }
        auto name = field->getName();
        auto parameter = type_name(context, type, record, record->getBraceRange().getEnd(), name);
        if(!parameter) {
            return;
        }
        if(index) {
            parameters += ", ";
            initializers += ", ";
        }
        parameters += *parameter;
        initializers +=
            moves ? std::format("{0}(std::move({0}))", name) : std::format("{0}({0})", name);
        moves_any |= moves;
    }
    auto line = std::format("{}{}({}) : {} {{}}",
                            fields.size() == 1 ? "explicit " : "",
                            record->getName(),
                            parameters,
                            initializers);

    auto members = insert_members(unit, record, Member{clang::AS_public, line});
    if(!members) {
        return;
    }
    std::vector<TextReplacement> edits;
    if(moves_any && !declares_std_move(unit, record->getBeginLoc())) {
        auto insertion = include_insertion(unit);
        edits.push_back({
            .range = {insertion.offset, insertion.offset},
            .text = insertion.text("<utility>")
        });
    }
    edits.push_back(std::move(*members));
    out.push_back(CodeAction{
        .title = std::format("Generate a memberwise constructor for '{}'", record->getName()),
        .kind = action_kind::memberwise_constructor,
        .edits = std::move(edits),
    });
}

}  // namespace clice::feature::action
