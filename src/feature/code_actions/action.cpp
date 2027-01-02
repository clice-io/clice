module clice;

import :compile.compilation;
import :feature.code_actions;
import :feature.code_actions.action;
import :semantic.decls;
import :semantic.display;
import :semantic.semantics;
import :support.text;
import :syntax.lexer;
import :syntax.lexical_scan;
import :vfs.file_system;

namespace clice::feature::action {

const clang::Decl* entity_of(const clang::NamedDecl* decl) {
    decl = decl->getUnderlyingDecl();
    if(auto* alias = llvm::dyn_cast<clang::NamespaceAliasDecl>(decl)) {
        decl = alias->getNamespace();
    } else if(auto* described = llvm::dyn_cast<clang::ClassTemplateDecl>(decl)) {
        decl = described->getTemplatedDecl();
    } else if(auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(decl);
              record && record->isInjectedClassName()) {
        decl = llvm::cast<clang::CXXRecordDecl>(record->getDeclContext());
    }
    return decl->getCanonicalDecl();
}

namespace {

/// Declarators bind to their type: `T* p`, `const T& r`, never `T *p`.
std::string bind_declarators(std::string text) {
    for(auto at = text.find(' '); at != std::string::npos; at = text.find(' ', at + 1)) {
        auto next = at + 1;
        if(next >= text.size() || (text[next] != '*' && text[next] != '&')) {
            continue;
        }
        text.erase(at, 1);
        auto after = text.find_first_not_of("*&", at);
        if(after != std::string::npos && clang::isAsciiIdentifierContinue(text[after])) {
            text.insert(after, 1, ' ');
        }
    }
    return text;
}

/// The name a class template's parameter is spelled with out of line. An
/// unnamed one needs a name the class qualifier can refer to: `T<index>`,
/// made unlike every identifier the classes enclosing it spell (the
/// parameters of their templates and member templates, the names their
/// members use), every name ever defined as a macro and the names given
/// to the parameters of the templates enclosing this one.
std::string parameter_name(const clang::NamedDecl* param, std::size_t index) {
    if(!param->getName().empty()) {
        return param->getNameAsString();
    }
    auto& context = param->getASTContext();
    auto identifier = [](char c) {
        return llvm::isAlnum(c) || c == '_';
    };
    llvm::StringSet<> taken;
    for(const auto* scope = param->getDeclContext();
        auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(scope);
        scope = scope->getParent()) {
        // A nested class defined out of its enclosing class lies outside
        // that class's text: every class of the chain is read.
        const clang::Decl* spelled = record;
        if(auto* described = record->getDescribedClassTemplate()) {
            spelled = described;
        }
        llvm::StringRef text = clang::Lexer::getSourceText(
            clang::CharSourceRange::getTokenRange(spelled->getSourceRange()),
            context.getSourceManager(),
            context.getLangOpts());
        while(!text.empty()) {
            text = text.drop_until(identifier);
            auto word = text.take_while(identifier);
            taken.insert(word);
            text = text.drop_front(word.size());
        }
        auto* params = record->getDescribedTemplateParams();
        if(scope == param->getDeclContext() || !params) {
            continue;
        }
        for(auto [other_index, other]: views::enumerate(*params)) {
            taken.insert(parameter_name(other, static_cast<std::size_t>(other_index)));
        }
    }
    auto name = std::format("T{}", index);
    while(taken.contains(name) || context.Idents.get(name).hadMacroDefinition()) {
        name += '_';
    }
    return name;
}

/// A record as a qualifier component: its name with the arguments of a
/// specialization as written, or the parameters of a class template as
/// arguments.
std::string record_component(const clang::RecordDecl* record) {
    std::string name = display::name_of(record, {.qualified = false});
    if(auto* cxx = llvm::dyn_cast<clang::CXXRecordDecl>(record)) {
        if(llvm::isa<clang::ClassTemplateSpecializationDecl>(cxx)) {
            return name + bind_declarators(display::template_args(*cxx));
        }
        if(auto* described = cxx->getDescribedClassTemplate()) {
            llvm::raw_string_ostream os(name);
            os << '<';
            for(auto [index, param]: views::enumerate(*described->getTemplateParameters())) {
                if(index) {
                    os << ", ";
                }
                os << parameter_name(param, static_cast<std::size_t>(index));
                if(param->isParameterPack()) {
                    os << "...";
                }
            }
            os << '>';
        }
    }
    return name;
}

/// The entities a lookup found; normalized, sorted and unique, they
/// compare as sets.
using Entities = llvm::SmallVector<const clang::Decl*, 2>;

void add_found(Entities& entities, clang::DeclContext::lookup_result found) {
    for(const auto* decl: found) {
        entities.push_back(entity_of(decl));
    }
}

Entities normalized(Entities entities) {
    ranges::sort(entities);
    entities.erase(ranges::unique(entities).begin(), entities.end());
    return entities;
}

using Namespaces = llvm::SmallVector<const clang::NamespaceDecl*, 4>;

/// Add `ns` and the namespaces its using-directives nominate, transitively.
void add_nominated(Namespaces& nominated, const clang::NamespaceDecl* ns) {
    ns = ns->getCanonicalDecl();
    if(ranges::contains(nominated, ns)) {
        return;
    }
    nominated.push_back(ns);
    for(const auto* directive: ns->using_directives()) {
        add_nominated(nominated, directive->getNominatedNamespace());
    }
}

/// Qualified lookup into a namespace or the global scope: its members,
/// else those of the namespaces its using-directives nominate.
Entities lookup_qualified(const clang::DeclContext* scope, clang::DeclarationName name) {
    Entities entities;
    add_found(entities, scope->lookup(name));
    if(entities.empty()) {
        Namespaces nominated;
        for(const auto* directive: scope->using_directives()) {
            add_nominated(nominated, directive->getNominatedNamespace());
        }
        for(const auto* ns: nominated) {
            add_found(entities, ns->lookup(name));
        }
    }
    return normalized(std::move(entities));
}

/// The members a scope declares under `name`; a class declaring none
/// inherits its bases'. Dependent bases stay unsearched, as unqualified
/// lookup in a template leaves them.
void add_members(Entities& entities, const clang::DeclContext* scope, clang::DeclarationName name) {
    // A function's own declarations stay off lookup tables: only the
    // parser's scopes held them.
    if(const auto* function = llvm::dyn_cast<clang::FunctionDecl>(scope)) {
        for(const auto* decl: function->decls()) {
            auto* named = llvm::dyn_cast<clang::NamedDecl>(decl);
            if(named && named->getDeclName() == name) {
                entities.push_back(entity_of(named));
            }
        }
        for(const auto* param: function->parameters()) {
            if(param->getDeclName() == name) {
                entities.push_back(param->getCanonicalDecl());
            }
        }
        return;
    }
    auto found = scope->lookup(name);
    if(!found.empty()) {
        add_found(entities, found);
        return;
    }
    const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(scope);
    if(!record || !record->hasDefinition()) {
        return;
    }
    for(const auto& base: record->getDefinition()->bases()) {
        if(const auto* base_record = base.getType()->getAsCXXRecordDecl()) {
            add_members(entities, base_record, name);
        }
    }
}

/// The parameters declared by the template heads a scope is written
/// under: its own template's, and the outer lists an out-of-line member
/// definition repeats for its classes.
void add_template_parameters(Entities& entities,
                             const clang::DeclContext* scope,
                             clang::DeclarationName name) {
    auto add = [&](const clang::TemplateParameterList* params) {
        for(const auto* param: *params) {
            if(param->getDeclName() == name) {
                entities.push_back(param->getCanonicalDecl());
            }
        }
    };
    const auto* decl = llvm::cast<clang::Decl>(scope);
    if(const auto* params = decl->getDescribedTemplateParams()) {
        add(params);
    }
    for(const auto* params: decls::outer_template_parameters(decl)) {
        add(params);
    }
}

/// The namespaces the using-directives of a function body nominate: a
/// directive at block scope belongs to no declaration context.
struct BlockDirectives : clang::RecursiveASTVisitor<BlockDirectives> {
    bool VisitUsingDirectiveDecl(clang::UsingDirectiveDecl* directive) {
        add_nominated(nominated, directive->getNominatedNamespace());
        return true;
    }

    Namespaces nominated;
};

/// The scope lookup continues in: a friend function defined in a class
/// sits in the class's scope, not in its namespace's.
const clang::DeclContext* enclosing_scope(const clang::DeclContext* scope) {
    auto* function = llvm::dyn_cast<clang::FunctionDecl>(scope);
    if(function && function->getFriendObjectKind() != clang::Decl::FOK_None) {
        return scope->getLexicalParent();
    }
    return scope->getParent();
}

/// What an unqualified `name` written in `from` may find: the template
/// parameters and members of the innermost scope declaring it, together
/// with what the namespaces nominated by the using-directives of that
/// scope and those inside it declare, which lookup sees from somewhere at
/// or above the directive. Declarations later in the file count as seen
/// too: overcounting only ever keeps a qualifier that was not needed.
Entities lookup_unqualified(const clang::DeclContext* from, clang::DeclarationName name) {
    Entities entities;
    BlockDirectives directives;
    for(const auto* scope = from; scope && entities.empty(); scope = enclosing_scope(scope)) {
        if(scope->isTransparentContext()) {
            continue;
        }
        add_template_parameters(entities, scope, name);
        add_members(entities, scope, name);
        for(const auto* directive: scope->using_directives()) {
            add_nominated(directives.nominated, directive->getNominatedNamespace());
        }
        if(const auto* function = llvm::dyn_cast<clang::FunctionDecl>(scope)) {
            directives.TraverseStmt(function->getBody());
        }
    }
    for(const auto* ns: directives.nominated) {
        add_found(entities, ns->lookup(name));
    }
    return normalized(std::move(entities));
}

/// The declarations a type spells by name. A type is unnameable at `from`
/// when one of them is: another function's local type, a member type
/// `access` has no access to (friendship aside), an unnamed or closure
/// type, or an expression bound to a context, such as `this`.
struct SpelledNames : clang::RecursiveASTVisitor<SpelledNames> {
    SpelledNames(const clang::DeclContext* from, const clang::DeclContext* access) :
        from(from), access(access) {}

    bool VisitTagType(clang::TagType* type) {
        return name(type->getDecl());
    }

    bool VisitTypedefType(clang::TypedefType* type) {
        return name(type->getDecl());
    }

    bool VisitUsingType(clang::UsingType* type) {
        return name(type->getDecl());
    }

    bool VisitTemplateSpecializationType(clang::TemplateSpecializationType* type) {
        auto* decl = type->getTemplateName().getAsTemplateDecl();
        return !decl || name(decl);
    }

    bool VisitBuiltinType(clang::BuiltinType* type) {
        null_pointer |= type->getKind() == clang::BuiltinType::NullPtr;
        return true;
    }

    bool VisitPredefinedSugarType(clang::PredefinedSugarType* type) {
        predefined.push_back(type);
        return true;
    }

    bool VisitCXXThisExpr(clang::CXXThisExpr*) {
        return nameable = false;
    }

    /// An expression prints as written: an unqualified name in it must
    /// find its declaration where the type lands.
    bool VisitDeclRefExpr(clang::DeclRefExpr* expr) {
        auto* decl = expr->getDecl();
        if(!name(decl)) {
            return false;
        }
        if(!expr->hasQualifier() && !decl->isTemplateParameter() &&
           lookup_unqualified(from, decl->getDeclName()) != Entities{entity_of(decl)}) {
            return nameable = false;
        }
        return true;
    }

    /// A pointer or reference to a declaration, `Box<&C::x>`, names it.
    bool TraverseTemplateArgument(const clang::TemplateArgument& argument) {
        if(argument.getKind() == clang::TemplateArgument::Declaration &&
           !name(argument.getAsDecl())) {
            return false;
        }
        return clang::RecursiveASTVisitor<SpelledNames>::TraverseTemplateArgument(argument);
    }

    bool name(const clang::NamedDecl* decl) {
        if(decl->isTemplateParameter()) {
            return true;
        }
        // A variable, function or enumerator of a tag's name in the tag's
        // own scope hides it from any spelling but an elaborated one.
        if(auto* tag = llvm::dyn_cast<clang::TagDecl>(decl); tag && tag->getIdentifier()) {
            for(const auto* found:
                tag->getDeclContext()->getRedeclContext()->lookup(tag->getDeclName())) {
                if(llvm::isa<clang::ValueDecl, clang::FunctionTemplateDecl>(found)) {
                    return nameable = false;
                }
            }
        }
        const clang::NamedDecl* root = decl;
        for(const clang::Decl* member = decl;;) {
            // An unnamed unscoped enumeration passes its enumerators on to
            // the enclosing scope; any other unnamed tag has no spelling.
            auto* tag = llvm::dyn_cast<clang::TagDecl>(member);
            bool transparent = member != decl && llvm::isa<clang::EnumDecl>(member);
            if(tag && !tag->getIdentifier() && !tag->getTypedefNameForAnonDecl() && !transparent) {
                return nameable = false;
            }
            // A specialization prints its arguments in every name scoped
            // in it; one of a member template has the template's access.
            auto access = member->getAccess();
            if(auto* specialization =
                   llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(member)) {
                if(!TraverseTemplateArguments(specialization->getTemplateArgs().asArray())) {
                    return false;
                }
                access = specialization->getSpecializedTemplate()->getAccess();
            }
            const auto* context = member->getDeclContext();
            if(auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(context);
               record && !accessible(access, record)) {
                return nameable = false;
            }
            if(context->isFunctionOrMethod()) {
                return nameable = context->Encloses(from);
            }
            if(context->isTranslationUnit()) {
                roots.push_back({root->getName(), entity_of(root)});
                return true;
            }
            member = llvm::cast<clang::Decl>(context);
            auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(member);
            if(auto* named = llvm::dyn_cast<clang::NamedDecl>(member);
               named && !(ns && (ns->isAnonymousNamespace() || ns->isInline()))) {
                root = named;
            }
        }
    }

    bool accessible(clang::AccessSpecifier specifier, const clang::CXXRecordDecl* record) {
        if(specifier == clang::AS_public || specifier == clang::AS_none) {
            return true;
        }
        for(const auto* scope = access; scope; scope = scope->getParent()) {
            auto* enclosing = llvm::dyn_cast<clang::CXXRecordDecl>(scope);
            if(enclosing &&
               (enclosing->getCanonicalDecl() == record->getCanonicalDecl() ||
                (specifier == clang::AS_protected && enclosing->isDerivedFrom(record)))) {
                return true;
            }
        }
        return false;
    }

    struct Root {
        llvm::StringRef name;
        const clang::Decl* entity;
    };

    const clang::DeclContext* from;
    const clang::DeclContext* access;
    bool nameable = true;
    /// The first component of each name printed from the global scope,
    /// with the entity it denotes there.
    llvm::SmallVector<Root, 4> roots;
    /// `std::nullptr_t` is printed for the type of `nullptr`, declared or not.
    bool null_pointer = false;
    /// The compiler's names for the types of `sizeof` and pointer
    /// differences (`__size_t`), which no user can spell.
    llvm::SmallVector<const clang::PredefinedSugarType*, 1> predefined;
};

/// A type local to a function is printed with the function as a scope
/// when nested in a local class ("f()::Local::Nested"); no spelling can
/// name a function, and nameable such types are seen without it.
struct LocalScopes : clang::PrintingCallbacks {
    bool isScopeVisible(const clang::DeclContext* scope) const override {
        return scope->isFunctionOrMethod();
    }
};

/// `std::name`, else `name`, when either declares `type` before `at`. An
/// implicit typedef (MSVC compatibility declares `size_t`) has no location
/// and is seen everywhere.
std::optional<std::string> standard_name(clang::ASTContext& context,
                                         clang::QualType type,
                                         llvm::StringRef name,
                                         const clang::DeclContext* from,
                                         clang::SourceLocation at) {
    auto declares = [&](const Entities& found) {
        auto* alias =
            found.size() == 1 ? llvm::dyn_cast<clang::TypedefNameDecl>(found[0]) : nullptr;
        return alias && context.hasSameType(alias->getUnderlyingType(), type) &&
               (alias->getLocation().isInvalid() ||
                context.getSourceManager().isBeforeInTranslationUnit(alias->getLocation(), at));
    };
    auto* member = &context.Idents.get(name);
    auto* std_name = &context.Idents.get("std");
    auto std_scope = lookup_qualified(context.getTranslationUnitDecl(), std_name);
    auto* ns = std_scope.size() == 1 ? llvm::dyn_cast<clang::NamespaceDecl>(std_scope[0]) : nullptr;
    if(ns && lookup_unqualified(from, std_name) == std_scope &&
       declares(lookup_qualified(ns, member))) {
        return ("std::" + name).str();
    }
    if(declares(lookup_unqualified(from, member))) {
        return name.str();
    }
    return std::nullopt;
}

/// The replacement of each compiler-internal name a type prints, by the
/// printed name; nullopt when `from` sees no standard name for one declared
/// before `at`.
std::optional<llvm::StringMap<std::string>> standard_spellings(clang::ASTContext& context,
                                                               const SpelledNames& names,
                                                               const clang::DeclContext* from,
                                                               clang::SourceLocation at) {
    llvm::StringMap<std::string> spellings;
    for(const auto* sugar: names.predefined) {
        std::optional<std::string> spelling;
        switch(sugar->getKind()) {
            case clang::PredefinedSugarType::Kind::SizeT:
                spelling = standard_name(context, clang::QualType(sugar, 0), "size_t", from, at);
                break;
            case clang::PredefinedSugarType::Kind::PtrdiffT:
                spelling = standard_name(context, clang::QualType(sugar, 0), "ptrdiff_t", from, at);
                break;
            case clang::PredefinedSugarType::Kind::SignedSizeT: break;
        }
        if(!spelling) {
            return std::nullopt;
        }
        spellings[sugar->getIdentifier()->getName()] = std::move(*spelling);
    }
    if(names.null_pointer) {
        spellings["std::nullptr_t"] =
            standard_name(context, context.NullPtrTy, "nullptr_t", from, at)
                .value_or("decltype(nullptr)");
    }
    return spellings;
}

std::optional<std::string> spell_name(clang::ASTContext& context,
                                      const llvm::StringMap<std::string>& spellings,
                                      const SpelledNames& names,
                                      llvm::ArrayRef<const clang::NamespaceDecl*> namespaces,
                                      const clang::DeclContext* from,
                                      llvm::ArrayRef<llvm::StringRef> components) {
    auto full = llvm::join(components, "::");
    if(auto spelling = spellings.find(full); spelling != spellings.end()) {
        return spelling->second;
    }
    const auto* root = ranges::find(names.roots, components[0], &SpelledNames::Root::name);
    if(root == names.roots.end()) {
        return full;
    }
    for(auto depth = std::min(namespaces.size(), components.size() - 1); depth > 0; depth -= 1) {
        auto prefix = namespaces.take_front(depth);
        if(!ranges::equal(prefix,
                          components.take_front(depth),
                          {},
                          &clang::NamespaceDecl::getName)) {
            continue;
        }
        auto* name = &context.Idents.get(components[depth]);
        auto expected = lookup_qualified(prefix.back(), name);
        if(expected.size() == 1 && lookup_unqualified(from, name) == expected) {
            return llvm::join(components.drop_front(depth), "::");
        }
    }
    auto* first = &context.Idents.get(components[0]);
    Entities expected{root->entity};
    if(lookup_unqualified(from, first) == expected) {
        return full;
    }
    // Where a variable or function hides the name in its own scope,
    // only an elaborated specifier could reach it.
    if(lookup_qualified(context.getTranslationUnitDecl(), first) == expected) {
        return "::" + full;
    }
    return std::nullopt;
}

/// Respell the names of a type printed fully qualified for `from`. A name
/// drops the namespaces enclosing `from` when the shortened name still
/// finds the same entity there, and is anchored at the global scope when
/// even its full spelling would find another. The compiler's internal
/// names become their standard spellings; nullopt when `from` sees none
/// declared before `at`.
std::optional<std::string> respell(clang::ASTContext& context,
                                   llvm::StringRef printed,
                                   const SpelledNames& names,
                                   const clang::DeclContext* from,
                                   clang::SourceLocation at) {
    auto spellings = standard_spellings(context, names, from, at);
    if(!spellings) {
        return std::nullopt;
    }
    llvm::SmallVector<const clang::NamespaceDecl*, 4> namespaces;
    for(const auto* scope = from; scope; scope = scope->getParent()) {
        auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(scope);
        if(ns && !ns->isAnonymousNamespace() && !ns->isInline()) {
            namespaces.push_back(ns);
        }
    }
    ranges::reverse(namespaces);

    // A name after `::`, `.` or `->` continues a name or an expression
    // already respelled.
    std::string result;
    std::uint32_t copied = 0;
    for(const auto& name: printed_names(printed, context.getLangOpts())) {
        result += printed.slice(copied, name.range.begin);
        if(name.continues) {
            result += printed.slice(name.range.begin, name.range.end);
        } else if(auto spelled =
                      spell_name(context, *spellings, names, namespaces, from, name.components)) {
            result += *spelled;
        } else {
            return std::nullopt;
        }
        copied = name.range.end;
    }
    result += printed.drop_front(copied);
    return result;
}

/// A type constraint: its concept spelled for `from`, which may lie
/// outside the concept's namespace, and its arguments as written. The
/// concept is named from the global scope when the first name of its
/// spelling finds something else at `from`, or is that of a template
/// parameter among `hidden`.
void print_constraint(llvm::raw_ostream& os,
                      CompilationUnit& unit,
                      const clang::ConceptReference* reference,
                      const clang::DeclContext* from,
                      const llvm::StringSet<>& hidden) {
    auto* named = reference->getNamedConcept();
    const clang::NamedDecl* root = named;
    for(const auto* context = named->getDeclContext();
        !context->isTranslationUnit() && !(from && context->Encloses(from));
        context = context->getParent()) {
        auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(context);
        if(ns && !ns->isAnonymousNamespace() && !ns->isInline()) {
            root = ns;
        }
    }
    auto qualifier = qualifier_at(named->getDeclContext(), from);
    if(hidden.contains(root->getName()) ||
       (from && lookup_unqualified(from, root->getDeclName()) != Entities{entity_of(root)})) {
        qualifier = "::" + qualifier_at(named->getDeclContext(), nullptr);
    }
    os << qualifier << named->getName();
    // A placeholder's constraint carries an empty argument list even when
    // none is written; only a written one has its angle brackets.
    auto* arguments = reference->getTemplateArgsAsWritten();
    if(!arguments || arguments->getRAngleLoc().isInvalid()) {
        return;
    }
    if(auto text = spelled_text(unit, {arguments->getLAngleLoc(), arguments->getRAngleLoc()})) {
        os << *text;
        return;
    }
    os << '<';
    for(auto [index, argument]: views::enumerate(arguments->arguments())) {
        if(index) {
            os << ", ";
        }
        argument.getArgument().print(unit.context().getPrintingPolicy(), os, false);
    }
    os << '>';
}

/// One "template <...>" head of `record`, the parameters spelled without
/// defaults, followed by the requires-clause when the list has one.
std::string template_head(CompilationUnit& unit,
                          const clang::TemplateParameterList* params,
                          const clang::CXXRecordDecl* record,
                          const clang::DeclContext* from,
                          clang::SourceLocation at) {
    llvm::StringSet<> parameters;
    for(const clang::DeclContext* context = record;
        auto* enclosing = llvm::dyn_cast<clang::CXXRecordDecl>(context);
        context = context->getParent()) {
        if(auto* list = enclosing->getDescribedTemplateParams()) {
            for(const auto* param: *list) {
                parameters.insert(param->getName());
            }
        }
    }
    std::string head;
    llvm::raw_string_ostream os(head);
    os << "template <";
    for(auto [index, param]: views::enumerate(*params)) {
        if(index) {
            os << ", ";
        }
        auto* type = llvm::dyn_cast<clang::TemplateTypeParmDecl>(param);
        if(auto* value = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(param)) {
            auto placeholder = value->getTypeSourceInfo()->getTypeLoc().getAs<clang::AutoTypeLoc>();
            if(placeholder && placeholder.isConstrained()) {
                print_constraint(os, unit, placeholder.getConceptReference(), from, parameters);
                os << (placeholder.getTypePtr()->isDecltypeAuto() ? " decltype(auto)" : " auto");
            } else {
                os << type_name(unit.context(), value->getType(), from, at, {}, record)
                          .value_or("auto");
            }
            if(value->isParameterPack()) {
                os << "...";
            }
        } else if(type && type->hasTypeConstraint()) {
            print_constraint(os,
                             unit,
                             type->getTypeConstraint()->getConceptReference(),
                             from,
                             parameters);
            if(type->isParameterPack()) {
                os << "...";
            }
        } else {
            os << display::template_param_type(param).text;
        }
        os << ' ' << parameter_name(param, static_cast<std::size_t>(index));
    }
    os << '>';
    // FIXME: constraint arguments and the requires-clause are copied as
    // written: a name in them that does not resolve where the definition goes
    // (outside its namespace, past an `#undef`) breaks the build.
    if(auto* requires_clause = params->getRequiresClause()) {
        // LIMITATION: a requires-clause a macro writes (`template <class T>
        // REQUIRES(Small<T>) struct Holder`) is left out, and clang rejects the
        // definition this head opens; the action should not be offered then.
        if(auto text = spelled_text(unit, requires_clause->getSourceRange())) {
            os << " requires " << *text;
        }
    }
    return head;
}

/// The access of members appended at the end of the class body.
clang::AccessSpecifier trailing_access(const clang::CXXRecordDecl* record) {
    auto access =
        record->getTagKind() == clang::TagTypeKind::Class ? clang::AS_private : clang::AS_public;
    for(const auto* member: record->decls()) {
        if(auto* specifier = llvm::dyn_cast<clang::AccessSpecDecl>(member)) {
            access = specifier->getAccess();
        }
    }
    return access;
}

/// The lines a declaration spanning `range` of `content` owns: the
/// comments directly above it, each on lines of its own, through the end of
/// its last line.
LocalSourceRange owned_lines(llvm::StringRef content,
                             llvm::ArrayRef<LexicalInfo::Comment> comments,
                             LocalSourceRange range) {
    auto begin = range.begin;
    // Comments directly above the declaration go with it: each on lines of
    // its own, separated from what follows by nothing but whitespace
    // holding a single line break. A comment trailing the previous
    // declaration's line belongs to that line.
    auto it = ranges::lower_bound(comments, begin, {}, [](const LexicalInfo::Comment& comment) {
        return comment.range.begin;
    });
    while(it != comments.begin()) {
        --it;
        auto [comment_begin, comment_end] = it->range;
        auto gap = content.substr(comment_end, begin - comment_end);
        if(comment_end > begin || !gap.trim().empty() || gap.count('\n') != 1 ||
           !begins_line(content, comment_begin)) {
            break;
        }
        begin = comment_begin;
    }
    if(begins_line(content, begin)) {
        begin = line_begin(content, begin);
    }
    return {begin, line_end(content, range.end - 1)};
}

/// The range removing whole `lines` of `content` takes: the blank line
/// after them too where a blank line or the file's start comes before them,
/// so that no two blank lines are left in a row.
LocalSourceRange removed_lines(llvm::StringRef content, LocalSourceRange lines) {
    auto before = lines.begin == 0
                      ? llvm::StringRef()
                      : content.slice(line_begin(content, lines.begin - 1), lines.begin);
    auto after = content.slice(lines.end, line_end(content, lines.end));
    if(before.trim().empty() && !after.empty() && after.trim().empty()) {
        lines.end += after.size();
    }
    return lines;
}

/// Whether `stmt` ends with a `;` its range leaves out: an expression, an
/// `asm` statement, a jump, a `do` loop, or a statement ending in one of
/// them.
bool leaves_out_semicolon(const clang::Stmt* stmt) {
    while(true) {
        if(const auto* last = trailing_statement(stmt)) {
            stmt = last;
        } else if(auto* branch = llvm::dyn_cast<clang::SwitchStmt>(stmt)) {
            stmt = branch->getBody();
        } else if(auto* label = llvm::dyn_cast<clang::LabelStmt>(stmt)) {
            stmt = label->getSubStmt();
        } else if(auto* label = llvm::dyn_cast<clang::SwitchCase>(stmt)) {
            stmt = label->getSubStmt();
        } else if(auto* attributed = llvm::dyn_cast<clang::AttributedStmt>(stmt)) {
            stmt = attributed->getSubStmt();
        } else {
            return llvm::isa<clang::Expr,
                             clang::AsmStmt,
                             clang::ReturnStmt,
                             clang::CoreturnStmt,
                             clang::SEHLeaveStmt,
                             clang::BreakStmt,
                             clang::ContinueStmt,
                             clang::GotoStmt,
                             clang::IndirectGotoStmt,
                             clang::DoStmt>(stmt);
        }
    }
}

}  // namespace

std::vector<PrintedName> printed_names(llvm::StringRef text, const clang::LangOptions& dialect) {
    // A copy: the lexer reads up to a NUL terminator, which a slice lacks.
    auto copy = text.str();
    std::vector<PrintedName> names;
    std::optional<TokenKind> previous;
    Lexer lexer(copy, dialect);
    for(auto token = lexer.advance(); !token.is_eof();) {
        if(!token.is_identifier()) {
            previous = token.kind;
            token = lexer.advance();
            continue;
        }
        PrintedName name{
            .range = token.range,
            .continues = previous == clang::tok::coloncolon || previous == clang::tok::period ||
                         previous == clang::tok::arrow,
        };
        name.components.push_back(token.text(text));
        token = lexer.advance();
        while(token.kind == clang::tok::coloncolon && token.range.begin == name.range.end &&
              lexer.next().is_identifier() && lexer.next().range.begin == token.range.end) {
            auto component = lexer.advance();
            name.components.push_back(component.text(text));
            name.range.end = component.range.end;
            token = lexer.advance();
        }
        previous = clang::tok::identifier;
        names.push_back(std::move(name));
    }
    return names;
}

std::optional<LocalSourceRange> editable_range(CompilationUnit& unit, clang::SourceRange range) {
    // LIMITATION: code written in a macro argument is edited only by the
    // actions checking the argument (replaceable_range): `auto` in
    // `WRAP(auto q = make_widget();)` gets no "Replace 'auto'", though a node
    // written whole in an argument expanded once could take one.
    if(range.getBegin().isMacroID() || range.getEnd().isMacroID()) {
        return std::nullopt;
    }
    return unit.focus_file().written_range(range);
}

std::optional<FileRange> editable_file_range(CompilationUnit& unit, clang::SourceRange range) {
    if(range.getBegin().isMacroID() || range.getEnd().isMacroID()) {
        return std::nullopt;
    }
    if(auto focus = unit.focus_file().written_range(range)) {
        return FileRange{unit.focus_file().file(), *focus};
    }
    auto written = unit.written_range(range);
    if(!written || unit.is_builtin_file(written->file) || unit.in_library(range.getBegin()) ||
       unit.from_context(written->file)) {
        return std::nullopt;
    }
    return written;
}

void add_edits(CompilationUnit& unit, CodeAction& action, std::vector<Edit> edits) {
    auto focus = unit.focus_file().file();
    for(auto& edit: edits) {
        if(edit.file == focus) {
            action.edits.push_back(std::move(edit.replacement));
            continue;
        }
        auto path = unit.file_path(edit.file);
        auto file = ranges::find(action.files, path, &FileEdits::path);
        if(file == action.files.end()) {
            file = action.files.insert(action.files.end(),
                                       FileEdits{
                                           .path = path.str(),
                                           .hash = vfs::content_hash(unit.file_content(edit.file)),
                                       });
        }
        file->edits.push_back(std::move(edit.replacement));
    }
    auto by_offset = [](const TextReplacement& edit) {
        return std::pair(edit.range.begin, edit.range.end);
    };
    ranges::stable_sort(action.edits, {}, by_offset);
    for(auto& file: action.files) {
        ranges::stable_sort(file.edits, {}, by_offset);
    }
}

bool holds_directive(const LexicalInfo& lexical, LocalSourceRange range) {
    return ranges::any_of(lexical.directives, [&](const LexicalInfo::Directive& directive) {
        return range.contains(directive.range.begin);
    });
}

bool splits_conditional(const LexicalInfo& lexical, LocalSourceRange range) {
    using enum LexicalInfo::Directive::Kind;
    for(const auto& directive: lexical.directives) {
        if(ranges::contains(std::array{If, Else, EndIf}, directive.kind) &&
           range.contains(directive.range.begin)) {
            return true;
        }
    }
    return false;
}

std::optional<LocalSourceRange> declaration_removal(llvm::StringRef content,
                                                    const LexicalInfo& lexical,
                                                    llvm::ArrayRef<LexicalInfo::Comment> comments,
                                                    LocalSourceRange range) {
    auto end = range.end;
    auto after = lexical.code_from(end);
    if(after.begin() != after.end()) {
        // A comma after it: it shares its statement with another
        // declarator (`void removed(), kept();`).
        if(after.begin()->kind == clang::tok::comma) {
            return std::nullopt;
        }
        if(after.begin()->kind == clang::tok::semi) {
            end = after.begin()->range.end;
        }
    }
    LocalSourceRange removed{range.begin, end};
    if(auto lines = owned_lines(content, comments, removed);
       lines.begin == line_begin(content, lines.begin) &&
       content.slice(end, line_end(content, end)).trim().empty()) {
        removed = removed_lines(content, {lines.begin, line_end(content, end)});
    }
    if(holds_directive(lexical, removed)) {
        return std::nullopt;
    }
    return removed;
}

LocalSourceRange removed_text(llvm::StringRef content, LocalSourceRange range) {
    if(begins_line(content, range.begin) &&
       content.slice(range.end, line_end(content, range.end)).trim().empty()) {
        return removed_lines(content,
                             {line_begin(content, range.begin), line_end(content, range.end)});
    }
    auto after = content.drop_front(range.end);
    range.end += static_cast<std::uint32_t>(after.size() - after.ltrim(" \t").size());
    return range;
}

std::optional<FileRange> declaration_extent(CompilationUnit& unit, const clang::Decl* decl) {
    auto range = editable_file_range(unit, decl->getSourceRange());
    if(!range) {
        return std::nullopt;
    }
    const auto& lexical = unit.lexical(range->file);
    auto& tokens = lexical.tokens;
    auto begin = range->range.begin;
    // Attribute specifiers right before the declaration (`[[deprecated]]`
    // on a line of its own, or a macro spelling one) lie outside its
    // range.
    auto code_index = [&](std::uint32_t offset) {
        return static_cast<std::size_t>(lexical.token_at(offset));
    };
    std::size_t first = code_index(begin);
    const auto* attributed = decl->getAsFunction() ? decl->getAsFunction() : decl;
    while(auto previous = code_before(tokens, first)) {
        if(auto second = code_before(tokens, *previous);
           second && tokens[*previous].kind == clang::tok::r_square &&
           tokens[*second].kind == clang::tok::r_square) {
            std::uint32_t depth = 0;
            auto open = *previous;
            while(true) {
                if(tokens[open].kind == clang::tok::r_square) {
                    depth += 1;
                } else if(tokens[open].kind == clang::tok::l_square) {
                    depth -= 1;
                }
                auto earlier = depth == 0 ? std::nullopt : code_before(tokens, open);
                if(!earlier) {
                    break;
                }
                open = *earlier;
            }
            auto inner = code_after(tokens, open);
            if(depth != 0 || !inner || tokens[*inner].kind != clang::tok::l_square) {
                break;
            }
            first = open;
            continue;
        }
        std::optional<clang::SourceLocation> invocation;
        for(const auto* attr: attributed->attrs()) {
            if(attr->getLocation().isMacroID()) {
                auto expansion = unit.produced_bounds(attr->getLocation());
                auto end = unit.seen_at(expansion.getEnd());
                if(end.file == range->file && end.offset == tokens[*previous].range.begin) {
                    invocation = expansion.getBegin();
                }
            }
        }
        if(!invocation) {
            break;
        }
        first = code_index(unit.seen_at(*invocation).offset);
    }
    return FileRange{
        range->file,
        {tokens[first].range.begin, range->range.end}
    };
}

std::optional<FileRange> declaration_lines(CompilationUnit& unit, const clang::Decl* decl) {
    auto extent = declaration_extent(unit, decl);
    if(!extent) {
        return std::nullopt;
    }
    auto lines =
        owned_lines(unit.file_content(extent->file), unit.comments(extent->file), extent->range);
    const auto& directives = unit.lexical(extent->file).directives;
    if(ranges::any_of(directives, [&](const LexicalInfo::Directive& directive) {
           return directive.opening != LexicalInfo::none && lines.contains(directive.range.begin) &&
                  directives[directive.opening].range.begin < lines.begin;
       })) {
        return std::nullopt;
    }
    return FileRange{extent->file, lines};
}

std::string focus_lines(CompilationUnit& unit, llvm::ArrayRef<std::uint32_t> offsets) {
    auto positions = unit.focus_file().positions();
    llvm::SmallVector<std::uint32_t, 4> lines;
    for(auto offset: offsets) {
        lines.push_back(positions.position(offset, PositionEncoding::UTF8)->line + 1);
    }
    ranges::sort(lines);
    lines.erase(ranges::unique(lines).begin(), lines.end());
    constexpr std::size_t shown = 3;
    auto listed =
        llvm::join(views::transform(llvm::ArrayRef(lines).take_front(shown),
                                    [](std::uint32_t line) { return std::to_string(line); }),
                   ", ");
    return std::format("line{} {}{}",
                       lines.size() == 1 ? "" : "s",
                       listed,
                       lines.size() > shown ? " and more" : "");
}

std::optional<llvm::StringRef> spelled_text(CompilationUnit& unit, clang::SourceRange range) {
    if(range.getBegin().isMacroID() || range.getEnd().isMacroID()) {
        return std::nullopt;
    }
    auto written = unit.written_range(range);
    if(!written || unit.is_builtin_file(written->file)) {
        return std::nullopt;
    }
    return unit.file_content(written->file).substr(written->range.begin, written->range.length());
}

std::string separated(CompilationUnit& unit, LocalSourceRange range, std::string text) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    const auto& lexical = focus.lexical();
    const auto& tokens = lexical.tokens;
    std::optional<llvm::StringRef> before;
    std::optional<llvm::StringRef> after;
    if(auto index = lexical.token_at(range.begin);
       index > 0 && tokens[index - 1].range.end == range.begin && !tokens[index - 1].is_eod()) {
        before = tokens[index - 1].text(content);
    }
    if(auto index = lexical.token_at(range.end);
       index < tokens.size() && tokens[index].range.begin == range.end) {
        after = tokens[index].text(content);
    }
    const auto& dialect = unit.lang_options();
    auto run_together = [&dialect](llvm::StringRef left, llvm::StringRef right) {
        auto joined = (left + right).str();
        Lexer lexer(joined, dialect, {.keep_comments = true});
        for(auto token = lexer.advance(); !token.is_eof() && token.range.begin < left.size();
            token = lexer.advance()) {
            if(token.range.end > left.size()) {
                return true;
            }
        }
        return false;
    };
    if(text.empty()) {
        return before && after && run_together(*before, *after) ? " " : "";
    }
    if(before && run_together(*before, text)) {
        text.insert(text.begin(), ' ');
    }
    if(after && run_together(text, *after)) {
        text += ' ';
    }
    return text;
}

llvm::StringRef line_indent(llvm::StringRef content, std::uint32_t offset) {
    auto line = content.substr(line_begin(content, offset));
    return line.take_while([](char c) { return c == ' ' || c == '\t'; });
}

std::string reindented(llvm::StringRef text,
                       llvm::StringRef from,
                       llvm::StringRef to,
                       const clang::LangOptions& dialect) {
    // A copy: the lexer reads up to a NUL terminator, which a slice lacks.
    auto raw_strings = lexical_scan(text.str(), dialect).raw_strings;
    std::string result;
    std::uint32_t offset = 0;
    for(auto line: llvm::split(text, '\n')) {
        bool first = offset == 0;
        bool in_raw = ranges::any_of(raw_strings, [&](LocalSourceRange string) {
            return string.begin < offset && offset < string.end;
        });
        offset += static_cast<std::uint32_t>(line.size()) + 1;
        if(!first) {
            result += '\n';
            if(!in_raw) {
                line.consume_front(from);
                if(!line.trim().empty()) {
                    result += to;
                }
            }
        }
        result += line;
    }
    return result;
}

bool is_cv(TokenKind kind) {
    return kind == clang::tok::kw_const || kind == clang::tok::kw_volatile;
}

bool declares_in_scope(const clang::CompoundStmt* block) {
    return ranges::any_of(block->body(), [](const clang::Stmt* statement) {
        return llvm::isa<clang::DeclStmt>(statement->stripLabelLikeStatements());
    });
}

const clang::Stmt* trailing_statement(const clang::Stmt* statement) {
    if(const auto* if_stmt = llvm::dyn_cast<clang::IfStmt>(statement)) {
        return if_stmt->getElse() ? if_stmt->getElse() : if_stmt->getThen();
    }
    if(const auto* loop = llvm::dyn_cast<clang::WhileStmt>(statement)) {
        return loop->getBody();
    }
    if(const auto* loop = llvm::dyn_cast<clang::ForStmt>(statement)) {
        return loop->getBody();
    }
    if(const auto* loop = llvm::dyn_cast<clang::CXXForRangeStmt>(statement)) {
        return loop->getBody();
    }
    return nullptr;
}

bool takes_else(const clang::Stmt* statement) {
    for(; statement; statement = trailing_statement(statement)) {
        if(const auto* if_stmt = llvm::dyn_cast<clang::IfStmt>(statement);
           if_stmt && !if_stmt->getElse()) {
            return true;
        }
    }
    return false;
}

clang::SourceRange with_semicolon(CompilationUnit& unit, const clang::Stmt* statement) {
    auto range = statement->getSourceRange();
    if(!leaves_out_semicolon(statement)) {
        return range;
    }
    const auto& tokens = unit.focus_file().tokens();
    auto spanned = tokens.expanded(range);
    if(!spanned.empty() && spanned.end() != tokens.expanded().end() &&
       spanned.end()->kind() == clang::tok::semi) {
        range.setEnd(spanned.end()->location());
    }
    return range;
}

bool at_file_scope(const clang::DeclContext* context) {
    return context->isFileContext() ||
           llvm::isa<clang::LinkageSpecDecl, clang::ExportDecl>(context);
}

std::string qualifier_at(const clang::DeclContext* target, const clang::DeclContext* from) {
    llvm::SmallVector<std::string, 4> components;
    for(const auto* context = target; context && !context->isTranslationUnit();
        context = context->getParent()) {
        if(from && context->Encloses(from)) {
            break;
        }
        if(auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(context)) {
            if(!ns->isAnonymousNamespace() && !ns->isInline()) {
                components.push_back(ns->getNameAsString());
            }
        } else if(auto* record = llvm::dyn_cast<clang::RecordDecl>(context)) {
            components.push_back(record_component(record));
        } else if(auto* en = llvm::dyn_cast<clang::EnumDecl>(context)) {
            if(en->isScoped()) {
                components.push_back(en->getNameAsString());
            }
        } else if(!llvm::isa<clang::LinkageSpecDecl, clang::ExportDecl>(context)) {
            // A function-local context: nothing outside it can qualify
            // its members.
            break;
        }
    }
    std::string qualifier;
    for(auto& component: views::reverse(components)) {
        qualifier += component;
        qualifier += "::";
    }
    return qualifier;
}

std::optional<std::string> type_name(clang::ASTContext& context,
                                     clang::QualType type,
                                     const clang::DeclContext* from,
                                     clang::SourceLocation at,
                                     llvm::StringRef name,
                                     const clang::DeclContext* access) {
    // A deduced type keeps its `auto` as sugar, one layer per deduction
    // chained through, and a decltype names its type by an expression
    // `from` may not see: print the type beneath.
    while(true) {
        const auto* sugar = type.getTypePtr();
        clang::QualType beneath;
        if(auto* deduced = llvm::dyn_cast<clang::DeducedType>(sugar);
           deduced && deduced->isSugared()) {
            beneath = deduced->getDeducedType();
        } else if(auto* decltype_type = llvm::dyn_cast<clang::DecltypeType>(sugar);
                  decltype_type && decltype_type->isSugared()) {
            beneath = decltype_type->getUnderlyingType();
        } else {
            break;
        }
        type = context.getQualifiedType(beneath, type.getLocalQualifiers());
    }

    SpelledNames names(from, access ? access : from);
    names.TraverseType(type);
    if(!names.nameable) {
        return std::nullopt;
    }

    clang::PrintingPolicy policy = context.getPrintingPolicy();
    policy.SuppressScope = false;
    policy.SuppressUnwrittenScope = true;
    policy.FullyQualifiedName = true;
    LocalScopes local_scopes;
    policy.Callbacks = &local_scopes;
    // The declarator name is printed as a control character, which a
    // printed type escapes even in its literals, and put in last.
    std::string printed;
    llvm::raw_string_ostream os(printed);
    type.print(os, policy, name.empty() ? "" : "\x01");
    auto spelled = respell(context, printed, names, from, at);
    if(!spelled) {
        return std::nullopt;
    }
    if(!name.empty()) {
        spelled->replace(spelled->find('\x01'), 1, name);
    }
    return bind_declarators(std::move(*spelled));
}

std::string template_heads(CompilationUnit& unit,
                           const clang::Decl* decl,
                           const clang::DeclContext* from) {
    llvm::SmallVector<std::pair<const clang::TemplateParameterList*, const clang::CXXRecordDecl*>,
                      2>
        lists;
    for(const auto* context = decl->getDeclContext(); context && !context->isTranslationUnit();
        context = context->getParent()) {
        if(from && context->Encloses(from)) {
            break;
        }
        auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(context);
        if(auto* params = record ? record->getDescribedTemplateParams() : nullptr) {
            lists.emplace_back(params, record);
        }
    }
    std::string heads;
    for(auto [params, record]: views::reverse(lists)) {
        heads += template_head(unit, params, record, from, decl->getBeginLoc());
        heads += '\n';
    }
    return heads;
}

std::optional<Edit> insert_members(CompilationUnit& unit,
                                   const clang::CXXRecordDecl* record,
                                   llvm::ArrayRef<Member> members) {
    auto brace_range = editable_file_range(unit, record->getBraceRange().getEnd());
    auto head_range = editable_file_range(unit, record->getBeginLoc());
    if(!brace_range || !head_range || head_range->file != brace_range->file) {
        return std::nullopt;
    }
    auto file = brace_range->file;
    auto* brace = &brace_range->range;
    auto* head = &head_range->range;
    auto content = unit.file_content(file);
    auto record_indent = line_indent(content, head->begin);
    bool own_line = begins_line(content, brace->begin);

    std::string indent;
    for(const auto* member: record->decls()) {
        if(member->isImplicit()) {
            continue;
        }
        if(auto range = editable_file_range(unit, member->getBeginLoc());
           range && range->file == file) {
            indent = line_indent(content, range->range.begin).str();
            break;
        }
    }
    if(indent.empty()) {
        indent = record_indent.str() + "    ";
    }

    std::string text;
    if(!own_line) {
        text += '\n';
    }
    auto access = trailing_access(record);
    for(const auto& member: members) {
        if(member.access != access) {
            access = member.access;
            text += record_indent;
            text += clang::getAccessSpelling(access);
            text += ":\n";
        }
        for(auto line: llvm::split(member.text, '\n')) {
            if(!line.empty()) {
                text += indent;
            }
            text += line;
            text += '\n';
        }
    }
    if(!own_line) {
        text += record_indent;
    }
    auto offset = own_line ? line_begin(content, brace->begin) : brace->begin;
    return Edit{
        file,
        {{offset, offset}, std::move(text)}
    };
}

void for_each_file_scope_decl(CompilationUnit& unit,
                              llvm::function_ref<void(const clang::Decl*)> visit) {
    auto entries = unit.get<Semantics>().node_entries();
    for(std::uint32_t i = 0; i < entries.size();) {
        const auto& node = entries[i];
        if(!node.node.is_ast()) {
            break;
        }
        const auto* decl = node.node.get<clang::Decl>();
        if(!decl || node.flags.in_instantiation) {
            i = node.subtree_end;
            continue;
        }
        if(llvm::isa<clang::NamespaceDecl, clang::LinkageSpecDecl, clang::ExportDecl>(decl)) {
            i += 1;
            continue;
        }
        visit(decl);
        i = node.subtree_end;
    }
}

std::vector<WrittenName> written_names(CompilationUnit& unit, LocalSourceRange range) {
    auto focus = unit.focus_file();
    std::vector<WrittenName> names;
    for(const auto& entry: unit.get<Semantics>().node_entries()) {
        if(!entry.node.is_ast()) {
            break;
        }
        if(entry.flags.in_instantiation) {
            continue;
        }
        for(auto& reference: resolve_references(entry.node)) {
            if(reference.location.isInvalid() || reference.later_piece) {
                continue;
            }
            auto seen = focus.offset(reference.location);
            if(!seen || !range.contains(*seen)) {
                continue;
            }
            auto offset = reference.location.isFileID() ? seen : std::nullopt;
            names.push_back({reference, &entry.node, *seen, offset});
        }
    }
    return names;
}

const clang::Decl* with_unbraced_wrapper(const clang::Decl* decl) {
    while(true) {
        const auto* scope = decl->getLexicalDeclContext();
        const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(scope);
        const auto* exported = llvm::dyn_cast<clang::ExportDecl>(scope);
        if(linkage && !linkage->hasBraces()) {
            decl = linkage;
        } else if(exported && !exported->hasBraces()) {
            decl = exported;
        } else {
            return decl;
        }
    }
}

const clang::Decl* file_scope_decl_at(CompilationUnit& unit, std::uint32_t offset) {
    const clang::Decl* found = nullptr;
    for_each_file_scope_decl(unit, [&](const clang::Decl* decl) {
        auto range = editable_range(unit, decl->getSourceRange());
        if(!found && range && range->begin <= offset && offset < range->end) {
            found = with_unbraced_wrapper(decl);
        }
    });
    return found;
}

const clang::Decl* written_declaration(const clang::FunctionDecl* decl) {
    if(auto* described = decl->getDescribedFunctionTemplate()) {
        return described;
    }
    return decl;
}

llvm::SmallVector<const clang::Decl*, 4> requirements(clang::ASTContext& context,
                                                      const clang::NamedDecl* decl) {
    llvm::SmallVector<const clang::Decl*, 4> out{decl->getCanonicalDecl()};
    auto add = [&](const clang::Decl* definition) {
        if(definition) {
            out.push_back(definition);
        }
    };
    auto complete = [&](clang::QualType type) {
        if(auto* tag = type->getBaseElementTypeUnsafe()->getAsTagDecl()) {
            add(tag->getDefinition());
        }
    };
    if(auto* described = llvm::dyn_cast<clang::RedeclarableTemplateDecl>(decl)) {
        decl = described->getTemplatedDecl();
    }
    if(auto* tag = llvm::dyn_cast<clang::TagDecl>(decl)) {
        add(tag->getDefinition());
    } else if(auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
        if(function->isConstexpr() ||
           function->getDeclaredReturnType()->getContainedDeducedType()) {
            add(function->getDefinition());
        }
        complete(function->getReturnType());
        for(const auto* parameter: function->parameters()) {
            complete(parameter->getType());
        }
    } else if(auto* variable = llvm::dyn_cast<clang::VarDecl>(decl)) {
        if(variable->isUsableInConstantExpressions(context)) {
            add(variable->getInitializingDeclaration());
        }
        complete(variable->getType());
    } else if(auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(decl)) {
        complete(alias->getUnderlyingType());
    }
    return out;
}

bool in_conditional(const LexicalInfo& lexical, std::uint32_t offset) {
    const auto& guard = lexical.include_guard;
    std::uint32_t depth = 0;
    for(auto [index, directive]: views::enumerate(lexical.directives)) {
        if(directive.range.begin >= offset) {
            break;
        }
        if(guard && (static_cast<std::uint32_t>(index) == guard->opening ||
                     static_cast<std::uint32_t>(index) == guard->closing)) {
            continue;
        }
        using enum LexicalInfo::Directive::Kind;
        if(directive.kind == If) {
            depth += 1;
        } else if(directive.kind == EndIf && depth > 0) {
            depth -= 1;
        }
    }
    return depth > 0;
}

std::optional<std::vector<NamespaceBlock>> namespace_blocks(llvm::StringRef content,
                                                            const LexicalInfo& lexical) {
    /// A brace open around the tokens read.
    struct Frame {
        /// A namespace block's, of the names it opens; else another's.
        bool is_namespace = false;
        /// An inline or unnamed namespace's: what is in it is not where its
        /// names say.
        bool opaque = false;
        bool exported = false;
        /// An `export` block's.
        bool export_block = false;
        llvm::SmallVector<llvm::StringRef, 2> names;
        std::uint32_t begin = 0;
    };

    std::vector<NamespaceBlock> blocks;
    llvm::SmallVector<Frame, 8> frames;
    auto& tokens = lexical.tokens;
    const auto& guard = lexical.include_guard;
    std::uint32_t depth = 0;
    std::size_t directive = 0;
    // The head of the namespace block being read, from its keyword on.
    std::optional<Frame> head;
    bool exporting = false;
    bool inlining = false;
    std::optional<std::uint32_t> exported_at;
    for(std::uint32_t index = 0; index < tokens.size(); index += 1) {
        if(directive < lexical.directives.size() && index == lexical.directives[directive].first) {
            const auto& line = lexical.directives[directive];
            bool guarding = guard && (directive == guard->opening || directive == guard->closing);
            if(!guarding && line.kind == LexicalInfo::Directive::Kind::If) {
                depth += 1;
            } else if(!guarding && line.kind == LexicalInfo::Directive::Kind::EndIf && depth > 0) {
                depth -= 1;
            }
            index = line.last;
            directive += 1;
            continue;
        }
        const auto& token = tokens[index];
        if(token.kind == clang::tok::comment || token.is_eod()) {
            continue;
        }
        auto text = token.text(content);
        bool brace = token.kind == clang::tok::l_brace || token.kind == clang::tok::r_brace;
        if(brace && depth > 0) {
            return std::nullopt;
        }
        bool enclosing_exported = !frames.empty() && frames.back().exported;
        if(head) {
            if(token.kind == clang::tok::l_brace) {
                head->opaque |=
                    head->names.empty() ||
                    (!frames.empty() && (frames.back().opaque || !frames.back().is_namespace) &&
                     !frames.back().export_block);
                head->exported |= enclosing_exported;
                frames.push_back(std::move(*head));
                head.reset();
            } else if(text == "inline") {
                head->opaque = true;
            } else if(token.is_identifier()) {
                head->names.push_back(text);
            } else if(token.kind != clang::tok::coloncolon) {
                // An alias, `namespace a = b;`, or what is no namespace's
                // head.
                head.reset();
            }
            continue;
        }
        if(text == "namespace") {
            head = Frame{
                .is_namespace = true,
                .opaque = inlining,
                .exported = exporting,
                .begin = exported_at.value_or(token.range.begin),
            };
            exporting = inlining = false;
            exported_at.reset();
            continue;
        }
        if(text == "export") {
            exporting = true;
            exported_at = token.range.begin;
            continue;
        }
        if(text == "inline") {
            inlining = true;
            continue;
        }
        if(token.kind == clang::tok::l_brace) {
            frames.push_back({
                .exported = exporting || enclosing_exported,
                .export_block = exporting,
            });
        } else if(token.kind == clang::tok::r_brace) {
            if(frames.empty()) {
                return std::nullopt;
            }
            auto frame = frames.pop_back_val();
            bool at_file_scope = ranges::all_of(frames, [](const Frame& outer) {
                return outer.export_block || (outer.is_namespace && !outer.opaque);
            });
            if(frame.is_namespace && !frame.opaque && at_file_scope) {
                NamespaceBlock block{
                    .begin = frame.begin,
                    .close = token.range.begin,
                    .exported = frame.exported,
                };
                for(const auto& outer: frames) {
                    block.names.append(outer.names.begin(), outer.names.end());
                }
                block.names.append(frame.names.begin(), frame.names.end());
                blocks.push_back(std::move(block));
            }
        }
        exporting = inlining = false;
        exported_at.reset();
    }
    if(!frames.empty()) {
        return std::nullopt;
    }
    return blocks;
}

TextReplacement before_brace(llvm::StringRef content, std::uint32_t close, llvm::StringRef text) {
    auto begin = line_begin(content, close);
    if(content.slice(begin, close).trim().empty()) {
        return {
            {begin, begin},
            text.str()
        };
    }
    return {
        {close, close},
        "\n" + text.str()
    };
}

std::vector<const clang::FunctionDecl*>
    out_of_line_definitions(CompilationUnit& unit, const clang::CXXRecordDecl* record) {
    std::vector<const clang::FunctionDecl*> definitions;
    const auto* canonical = record->getCanonicalDecl();
    for_each_file_scope_decl(unit, [&](const clang::Decl* decl) {
        const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(decl->getAsFunction());
        if(method && method->isThisDeclarationADefinition() && method->isOutOfLine() &&
           method->getParent()->getCanonicalDecl() == canonical) {
            definitions.push_back(method);
        }
    });
    return definitions;
}

}  // namespace clice::feature::action
