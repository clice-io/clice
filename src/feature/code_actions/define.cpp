module clice;

import :command.file_kind;
import :compile.compilation;
import :compile.diagnostic;
import :compile.directive;
import :feature.code_actions;
import :feature.code_actions.action;
import :feature.formatting;
import :semantic.decls;
import :semantic.display;
import :semantic.identity;
import :semantic.semantics;
import :support.text;
import :syntax.lexer;
import :syntax.lexical_scan;
import :syntax.source_text;

namespace clice::feature::action {

namespace {

/// `void f(), g();` declares two functions in one declaration: the text
/// belongs to both, so neither can be rewritten on its own.
bool shares_declaration(const clang::FunctionDecl* decl) {
    return ranges::any_of(decl->getDeclContext()->decls(), [&](const clang::Decl* sibling) {
        return sibling != decl && !sibling->isImplicit() &&
               sibling->getBeginLoc() == decl->getBeginLoc();
    });
}

/// Whether the declaration wants a definition this TU does not have. A
/// function declared through a typedef of its type (`Handler on_event;`)
/// spells no parameter list a definition could reuse.
bool definable(const clang::FunctionDecl* decl) {
    return !decl->isImplicit() && !decl->isInvalidDecl() && !decl->isThisDeclarationADefinition() &&
           !decl->isDefined() && !decl->isPureVirtual() &&
           decl->getFriendObjectKind() == clang::Decl::FOK_None &&
           decl->getTemplateSpecializationKind() != clang::TSK_ExplicitSpecialization &&
           !llvm::isa<clang::CXXDeductionGuideDecl>(decl) && decl->getFunctionTypeLoc() &&
           !shares_declaration(decl);
}

/// Whether a definition can name the function from file scope: a member
/// of a local or unnamed class cannot be defined out of line.
bool qualifiable(const clang::FunctionDecl* decl) {
    for(const auto* context = decl->getDeclContext(); !at_file_scope(context);
        context = context->getParent()) {
        auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(context);
        if(!record || record->isLocalClass() || record->getName().empty()) {
            return false;
        }
    }
    return true;
}

/// Whether the program holds one definition of the function, which then
/// belongs in a source file: templates and inline functions are defined
/// in every TU that uses them, a function without external linkage in
/// every TU that declares it. Written in a header, that one definition
/// needs `inline`.
bool defined_once(const clang::FunctionDecl* decl) {
    return !decl->isTemplated() &&
           ranges::none_of(
               decl->redecls(),
               [](const clang::FunctionDecl* each) { return each->isInlineSpecified(); }) &&
           !decl->isConstexpr() && !decl->isConsteval() && decl->isExternallyVisible();
}

/// The name a definition spells: a constructor or destructor is named
/// after its class, not after the type its declaration name carries.
std::string function_name(const clang::FunctionDecl* decl) {
    if(auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(decl)) {
        return ctor->getParent()->getNameAsString();
    }
    if(auto* dtor = llvm::dyn_cast<clang::CXXDestructorDecl>(decl)) {
        return "~" + dtor->getParent()->getNameAsString();
    }
    return display::name_of(decl, {.qualified = false});
}

/// The declaration's continuation lines carry the indentation of its
/// original context; drop the first line's indentation from them.
std::string reindent(llvm::StringRef text, llvm::StringRef indent) {
    std::string out;
    bool first = true;
    for(llvm::StringRef line: llvm::split(text, '\n')) {
        if(!first) {
            out += '\n';
            line.consume_front(indent);
        }
        first = false;
        out += line;
    }
    return out;
}

/// A replacement inside the declaration's text, offsets relative to it.
struct Patch {
    std::uint32_t begin;
    std::uint32_t end;
    std::string text;
};

/// The declaration's source with the patches applied. The patches touch
/// disjoint parts of the declaration by construction: specifiers outside
/// the return type, which absorbs the ones among its tokens, the return
/// type before the name, defaults inside the parameters, `override` past
/// them. Insertions at one offset keep the order they were made in.
std::string apply(llvm::StringRef text, std::vector<Patch> patches) {
    ranges::stable_sort(patches, {}, [](const Patch& patch) {
        return std::pair(patch.begin, patch.end);
    });
    std::string result;
    std::uint32_t cursor = 0;
    for(const auto& patch: patches) {
        assert(patch.begin >= cursor && "overlapping patches");
        result += text.substr(cursor, patch.begin - cursor);
        result += patch.text;
        cursor = patch.end;
    }
    result += text.substr(cursor);
    return result;
}

clang::SourceRange default_argument_range(const clang::NamedDecl* param) {
    if(auto* type = llvm::dyn_cast<clang::TemplateTypeParmDecl>(param)) {
        if(type->hasDefaultArgument() && !type->defaultArgumentWasInherited()) {
            return type->getDefaultArgument().getSourceRange();
        }
    } else if(auto* value = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(param)) {
        if(value->hasDefaultArgument() && !value->defaultArgumentWasInherited()) {
            return value->getDefaultArgument().getSourceRange();
        }
    } else if(auto* tmpl = llvm::dyn_cast<clang::TemplateTemplateParmDecl>(param)) {
        if(tmpl->hasDefaultArgument() && !tmpl->defaultArgumentWasInherited()) {
            return tmpl->getDefaultArgument().getSourceRange();
        }
    }
    return {};
}

/// The keywords a function's decl-specifiers may mix with its return type.
bool is_specifier(TokenKind kind) {
    switch(kind) {
        case clang::tok::kw_static:
        case clang::tok::kw_virtual:
        case clang::tok::kw_inline:
        case clang::tok::kw_constexpr:
        case clang::tok::kw_consteval:
        case clang::tok::kw_extern: return true;
        default: return false;
    }
}

/// `virtual`, `static` and `explicit` are declaration-only.
bool declaration_only(TokenKind kind) {
    return kind == clang::tok::kw_virtual || kind == clang::tok::kw_static ||
           kind == clang::tok::kw_explicit;
}

/// Where what a definition's body takes along when it moves begins: its
/// function-try-block's `try`, the `:` of its constructor initializers,
/// else its brace.
clang::SourceLocation body_begin(CompilationUnit& unit, const clang::FunctionDecl* decl) {
    const auto* body = decl->getBody();
    if(llvm::isa<clang::CXXTryStmt>(body)) {
        return body->getBeginLoc();
    }
    if(const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(decl)) {
        for(const auto* init: constructor->inits()) {
            if(!init->isWritten() || init->getSourceOrder() != 0) {
                continue;
            }
            if(init->getSourceLocation().isMacroID()) {
                return {};
            }
            auto colon = unit.previous_token(init->getSourceLocation());
            return colon && colon->is(clang::tok::colon) ? colon->getLocation()
                                                         : clang::SourceLocation();
        }
    }
    return body->getBeginLoc();
}

/// How a declaration turns into another declaration of its function.
struct Options {
    /// Mark the definition `inline`: it stays in a header.
    bool mark_inline = false;

    /// Spell a deduced return type as the type deduced: the text goes
    /// where no definition comes before the function's uses.
    bool spell_deduced = false;

    /// Keep the default arguments: the text declares the function, and
    /// takes them from its definition.
    bool keep_defaults = false;

    /// What follows the head: an empty body, the body moved, or the `;`
    /// ending a declaration.
    llvm::StringRef tail = " {\n}";
};

/// The source transform turning a declaration's head, up to its body,
/// into the head of another declaration of the function, spelled for
/// insertion into `from`.
class Transform {
public:
    Transform(CompilationUnit& unit,
              const clang::FunctionDecl* decl,
              const clang::DeclContext* from,
              Options options) : unit(unit), decl(decl), from(from), options(options) {}

    std::optional<std::string> run() {
        auto name = lex();
        if(!name) {
            return std::nullopt;
        }
        if(options.mark_inline && !add_inline()) {
            return std::nullopt;
        }
        if(!qualify_return_type(*name, false)) {
            return std::nullopt;
        }
        if(!drop_override_attributes() || !drop_specifiers(*name) ||
           (!options.keep_defaults && !drop_default_arguments()) || !qualify_name(*name)) {
            return std::nullopt;
        }

        auto indent = line_indent(unit.file_content(fid), base);
        return template_heads(unit, decl, from) +
               reindent(apply(source, std::move(patches)) + options.tail.str(), indent) + "\n";
    }

    /// The edits of the declaration where it is written, `from` being its
    /// own scope, in the file holding it: `inline` added, a deduced return
    /// type spelled as the type deduced and the default arguments dropped,
    /// as the options say; nullopt where that cannot be written.
    std::optional<std::pair<clang::FileID, std::vector<TextReplacement>>> edits_in_place() {
        auto name = lex();
        if(!name || (options.mark_inline && !add_inline()) || !qualify_return_type(*name, true) ||
           (!options.keep_defaults && !drop_default_arguments())) {
            return std::nullopt;
        }
        std::vector<TextReplacement> edits;
        for(auto& patch: patches) {
            edits.push_back({
                {base + patch.begin, base + patch.end},
                std::move(patch.text)
            });
        }
        return std::pair(fid, std::move(edits));
    }

private:
    /// Read the head's tokens; the offset of the name, nullopt when a
    /// macro spells the head. A definition's head ends where its body
    /// begins (body_begin).
    std::optional<std::uint32_t> lex() {
        auto range = written_declaration(decl)->getSourceRange();
        // An out-of-line member's head begins after the template heads of
        // its classes.
        if(!decl->getTemplateParameterLists().empty() && !decl->getDescribedFunctionTemplate()) {
            range.setBegin(decl->getInnerLocStart());
        }
        auto text = spelled_text(unit, range);
        if(!text) {
            return std::nullopt;
        }
        auto begin = unit.written_at(range.getBegin());
        fid = begin.file;
        base = begin.offset;
        source = *text;
        auto content = unit.file_content(fid);
        for(const auto& token: unit.lexical(fid).code_from(base)) {
            if(token.range.begin >= base + source.size()) {
                break;
            }
            if(token.is_eod()) {
                continue;
            }
            auto& added = tokens.emplace_back(token);
            added.kind = lexed_kind(token, content, unit.keywords());
            added.range = {token.range.begin - base, token.range.end - base};
        }
        // A definition's head ends at its last token before the body: a
        // comment between them would hold what follows the head.
        if(decl->doesThisDeclarationHaveABody()) {
            auto body = offset_of(body_begin(unit, decl));
            if(!body) {
                return std::nullopt;
            }
            std::erase_if(tokens, [&](const Token& token) { return token.range.begin >= *body; });
            source = source.take_front(tokens.back().range.end);
        }
        return offset_of(decl->getNameInfo().getBeginLoc());
    }

    /// A location of the declaration relative to its text; nullopt when
    /// a macro spells it.
    std::optional<std::uint32_t> offset_of(clang::SourceLocation location) {
        if(!location.isFileID()) {
            return std::nullopt;
        }
        auto [file, offset] = unit.written_at(location);
        if(file != fid) {
            return std::nullopt;
        }
        return offset - base;
    }

    /// The end of a token at `offset`, with the spaces following it.
    std::uint32_t past_spaces(std::uint32_t offset) {
        while(offset < source.size() && source[offset] == ' ') {
            offset += 1;
        }
        return offset;
    }

    std::uint32_t before_spaces(std::uint32_t offset) {
        while(offset > 0 && source[offset - 1] == ' ') {
            offset -= 1;
        }
        return offset;
    }

    /// The index of the token closing the bracket opened at `open`, a `(`
    /// or a `[`; nullopt when a macro spells it.
    std::optional<std::size_t> closing(std::size_t open) {
        auto kind = tokens[open].kind;
        auto close = kind == clang::tok::l_paren ? clang::tok::r_paren : clang::tok::r_square;
        std::uint32_t depth = 0;
        for(auto index = open; index < tokens.size(); index += 1) {
            if(tokens[index].kind == kind) {
                depth += 1;
            } else if(tokens[index].kind == close) {
                depth -= 1;
                if(depth == 0) {
                    return index;
                }
            }
        }
        return std::nullopt;
    }

    /// `inline` joins the decl-specifiers, which only the declaration's
    /// `[[...]]` attributes may precede.
    bool add_inline() {
        std::size_t index = 0;
        while(tokens[index].kind == clang::tok::l_square &&
              tokens[index + 1].kind == clang::tok::l_square) {
            auto close = closing(index);
            if(!close) {
                return false;
            }
            index = *close + 1;
        }
        auto offset = tokens[index].range.begin;
        patches.push_back({offset, offset, "inline "});
        return true;
    }

    /// `virtual`, `static` and `explicit`, with the condition of an
    /// `explicit(...)`, outside the return type, which drops its own.
    bool drop_specifiers(std::uint32_t name) {
        for(std::size_t index = 0; index < tokens.size(); index += 1) {
            auto offset = tokens[index].range.begin;
            if(offset >= name) {
                break;
            }
            if(!declaration_only(tokens[index].kind) ||
               (return_type && offset >= return_type->first && offset < return_type->second)) {
                continue;
            }
            auto last = index;
            if(tokens[index].kind == clang::tok::kw_explicit &&
               tokens[index + 1].kind == clang::tok::l_paren) {
                auto close = closing(index + 1);
                if(!close) {
                    return false;
                }
                last = *close;
            }
            patches.push_back({offset, past_spaces(tokens[last].range.end), ""});
            index = last;
        }
        return true;
    }

    /// False when a macro spells one.
    bool drop_override_attributes() {
        for(const auto* attr: decl->attrs()) {
            if(!llvm::isa<clang::OverrideAttr, clang::FinalAttr>(attr)) {
                continue;
            }
            auto offset = offset_of(attr->getLocation());
            if(!offset) {
                return false;
            }
            patches.push_back(
                {before_spaces(*offset), *offset + unit.token_length(attr->getLocation()), ""});
        }
        return true;
    }

    /// Delete `= expr` for a default argument spanning `range`.
    bool drop_default(clang::SourceRange range) {
        auto begin = offset_of(range.getBegin());
        auto end = offset_of(range.getEnd());
        if(!begin || !end) {
            return false;
        }
        std::optional<std::uint32_t> equal;
        for(const auto& token: tokens) {
            auto offset = token.range.begin;
            if(offset >= *begin) {
                break;
            }
            equal = token.kind == clang::tok::equal ? std::optional(offset) : std::nullopt;
        }
        if(!equal) {
            return false;
        }
        patches.push_back({before_spaces(*equal), *end + unit.token_length(range.getEnd()), ""});
        return true;
    }

    /// Default arguments belong to the declaration alone: the function's
    /// parameters and, for a function template, its own template
    /// parameters. An inherited default is spelled by an earlier
    /// declaration, not this one.
    bool drop_default_arguments() {
        for(const auto* param: decl->parameters()) {
            if(param->hasInheritedDefaultArg()) {
                continue;
            }
            if(auto range = param->getDefaultArgRange(); range.isValid() && !drop_default(range)) {
                return false;
            }
        }
        if(auto* described = decl->getDescribedFunctionTemplate()) {
            for(const auto* param: *described->getTemplateParameters()) {
                if(auto range = default_argument_range(param);
                   range.isValid() && !drop_default(range)) {
                    return false;
                }
            }
        }
        return true;
    }

    /// Prefix the name with the qualifier `from` needs, replacing one the
    /// declaration already spells. A destructor's name begins at its `~`.
    bool qualify_name(std::uint32_t name) {
        auto qualifier = qualifier_at(decl->getDeclContext(), from);
        if(auto written = decl->getQualifierLoc()) {
            auto begin = offset_of(written.getBeginLoc());
            if(!begin) {
                return false;
            }
            patches.push_back({*begin, name, qualifier});
        } else if(!qualifier.empty()) {
            patches.push_back({name, name, qualifier});
        }
        return true;
    }

    /// The spelling at `from` of the type the decl-specifiers name, written
    /// at `loc`, deduced from nothing; nullopt for a decltype or a dependent
    /// type, which stays as written. A class template enclosing the function, or a type or
    /// template one declares, is named through the template's parameters
    /// (`typename S<T>::size_type`, `typename S<T>::template A<T>`).
    std::optional<std::string> specifier_spelling(clang::TypeLoc loc) {
        auto type = loc.getType();
        if(llvm::isa<clang::DecltypeType>(type)) {
            return std::nullopt;
        }
        auto encloses = [&](const clang::DeclContext* context) {
            auto* record = llvm::dyn_cast_if_present<clang::CXXRecordDecl>(context);
            return record && record->isDependentContext() &&
                   record->Encloses(decl->getDeclContext());
        };
        const clang::TypeDecl* named = nullptr;
        if(auto* alias = llvm::dyn_cast<clang::TypedefType>(type.getTypePtr())) {
            named = alias->getDecl();
        } else if(auto* tag = llvm::dyn_cast<clang::TagType>(type.getTypePtr())) {
            named = tag->getDecl();
        }
        // The context the spelled name is a member of.
        const clang::DeclContext* scope = nullptr;
        std::string spelled;
        if(auto* record = llvm::dyn_cast_if_present<clang::CXXRecordDecl>(named);
           encloses(record)) {
            scope = record->getDeclContext();
            spelled = qualifier_at(record, from);
            spelled.resize(spelled.size() - 2);
        } else if(named && encloses(named->getDeclContext())) {
            scope = named->getDeclContext();
            spelled = qualifier_at(scope, from) + named->getName().str();
        } else if(auto specialization =
                      loc.getUnqualifiedLoc().getAs<clang::TemplateSpecializationTypeLoc>()) {
            auto* tmpl = specialization.getTypePtr()->getTemplateName().getAsTemplateDecl();
            auto arguments =
                spelled_text(unit, {specialization.getLAngleLoc(), specialization.getRAngleLoc()});
            if(tmpl && arguments && encloses(tmpl->getDeclContext())) {
                scope = tmpl->getDeclContext();
                spelled = qualifier_at(scope, from) + "template " + tmpl->getName().str() +
                          arguments->str();
            }
        }
        if(!scope) {
            if(type->isDependentType()) {
                return std::nullopt;
            }
            return spelling_under_heads(type);
        }
        if(llvm::isa<clang::CXXRecordDecl>(scope)) {
            spelled = "typename " + spelled;
        }
        auto qualifiers = type.getLocalQualifiers();
        return qualifiers.empty() ? spelled : qualifiers.getAsString() + " " + spelled;
    }

    /// The spelling at `from` of a non-dependent type written before the
    /// name, beneath the definition's template heads.
    std::optional<std::string> spelling_under_heads(clang::QualType type) {
        auto spelled =
            type_name(unit.context(), type, from, decl->getBeginLoc(), {}, decl->getDeclContext());
        if(!spelled || parameter_names(*spelled).empty()) {
            return spelled;
        }
        // Spelled from the global scope, every name a parameter would
        // capture is a global one, anchored there.
        spelled = type_name(unit.context(),
                            type,
                            unit.tu(),
                            decl->getBeginLoc(),
                            {},
                            decl->getDeclContext());
        if(spelled) {
            for(auto offset: views::reverse(parameter_names(*spelled))) {
                spelled->insert(offset, "::");
            }
        }
        return spelled;
    }

    /// Where `spelling` leaves a template parameter's name unqualified, of
    /// the function or a class around it: the definition's template heads
    /// declare those again in front of `from`, where type_name looked the
    /// names up.
    llvm::SmallVector<std::size_t> parameter_names(llvm::StringRef spelling) {
        llvm::StringSet<> parameters;
        for(const clang::DeclContext* context = decl;
            llvm::isa<clang::FunctionDecl, clang::CXXRecordDecl>(context);
            context = context->getParent()) {
            if(auto* params = llvm::cast<clang::Decl>(context)->getDescribedTemplateParams()) {
                for(const auto* param: *params) {
                    parameters.insert(param->getName());
                }
            }
        }
        llvm::SmallVector<std::size_t> offsets;
        for(const auto& name: printed_names(spelling, unit.lang_options())) {
            if(!name.continues && parameters.contains(name.components.front())) {
                offsets.push_back(name.range.begin);
            }
        }
        return offsets;
    }

    /// Where the type the decl-specifiers spell is written beneath a
    /// return type's declarator (`const R` of `const R* (*f())(int)`). A
    /// member pointer is part of that declarator only when it wraps the
    /// name (`R (C::*f())()`); its class, written before the name too, is
    /// then respelled for `from` on the way. One before the name is the
    /// type spelled (`int C::* f()`).
    clang::TypeLoc specifier_loc(clang::TypeLoc loc, std::uint32_t name) {
        while(true) {
            auto unqualified = loc.getUnqualifiedLoc();
            if(auto pointer = unqualified.getAs<clang::PointerTypeLoc>()) {
                loc = pointer.getPointeeLoc();
            } else if(auto reference = unqualified.getAs<clang::ReferenceTypeLoc>()) {
                loc = reference.getPointeeLoc();
            } else if(auto paren = unqualified.getAs<clang::ParenTypeLoc>()) {
                loc = paren.getInnerLoc();
            } else if(auto function = unqualified.getAs<clang::FunctionTypeLoc>()) {
                loc = function.getReturnLoc();
            } else if(auto array = unqualified.getAs<clang::ArrayTypeLoc>()) {
                loc = array.getElementLoc();
            } else if(auto member = unqualified.getAs<clang::MemberPointerTypeLoc>()) {
                auto end = offset_of(member.getEndLoc());
                if(!end || *end <= name) {
                    return loc;
                }
                qualify_member_class(member);
                loc = member.getPointeeLoc();
            } else {
                return loc;
            }
        }
    }

    void qualify_member_class(clang::MemberPointerTypeLoc member) {
        auto begin = offset_of(member.getQualifierLoc().getBeginLoc());
        auto star = offset_of(member.getStarLoc());
        if(!begin || !star) {
            return;
        }
        clang::QualType type(member.getTypePtr()->getQualifier().getAsType(), 0);
        if(type->isDependentType()) {
            return;
        }
        if(auto spelled = spelling_under_heads(type)) {
            patches.push_back({*begin, *star, *spelled + "::"});
        }
    }

    /// The deduced type `type` stands for, spelled at `from` before a
    /// declarator; nullopt for one deduced from nothing, or one only a
    /// declarator around the name spells (`int (*f())(int)`).
    std::optional<std::string> deduced_spelling(clang::QualType type) {
        if(type->isUndeducedType()) {
            return std::nullopt;
        }
        auto declaration =
            type_name(unit.context(), type, from, decl->getBeginLoc(), "x", decl->getDeclContext());
        if(!declaration || !llvm::StringRef(*declaration).ends_with(" x")) {
            return std::nullopt;
        }
        declaration->resize(declaration->size() - 2);
        return declaration;
    }

    /// The decl-specifiers are looked up at the definition's scope, unlike
    /// the parameters and the rest of the declarator, which follow the
    /// qualified name into the class's scope: spell the type they name for
    /// `from`. The keywords written among its tokens (`unsigned static
    /// long`) fold into the replaced span, the declaration-only ones
    /// dropped. A text staying `in_place` keeps them, and any type but a
    /// deduced one. A deduced type stays as written, unless spell_deduced
    /// asks for the type deduced: false when that has no spelling.
    bool qualify_return_type(std::uint32_t name, bool in_place) {
        // A deduced type is the whole return type's: `const auto&` deduces
        // `const int&`.
        bool deduced = decl->getDeclaredReturnType()->getContainedAutoType();
        if((deduced && !options.spell_deduced) || (!deduced && in_place)) {
            return true;
        }
        auto loc = decl->getFunctionTypeLoc().getReturnLoc();
        if(!deduced) {
            loc = specifier_loc(loc, name);
        }
        auto begin = offset_of(loc.getBeginLoc());
        auto end = offset_of(loc.getEndLoc());
        // A constructor's return type has no location; a conversion
        // function spells its type inside its name, a trailing return type
        // comes after it.
        if(!begin || !end || *end >= name) {
            return !deduced;
        }
        auto spelling = deduced ? deduced_spelling(decl->getReturnType()) : specifier_spelling(loc);
        if(!spelling) {
            return !deduced;
        }
        auto first = ranges::find_if(tokens, [&](const Token& token) {
            return token.range.begin >= *begin;
        });
        // The end may fall inside a token: the `>` of `A<B<int>>` is half
        // of a `>>`.
        auto last = std::prev(
            ranges::find_if(tokens, [&](const Token& token) { return token.range.begin > *end; }));
        auto absorbed = [](const Token& token) {
            return is_cv(token.kind) || is_specifier(token.kind);
        };
        while(first != tokens.begin() && absorbed(*std::prev(first))) {
            --first;
        }
        while(std::next(last) != tokens.end() && absorbed(*std::next(last))) {
            ++last;
        }
        std::string text;
        for(const auto& token: ranges::subrange(first, std::next(last))) {
            if(is_specifier(token.kind) && (in_place || !declaration_only(token.kind))) {
                text += token.text(source);
                text += ' ';
            }
        }
        text += *spelling;
        return_type = {first->range.begin, last->range.end};
        patches.push_back({return_type->first, return_type->second, std::move(text)});
        return true;
    }

    CompilationUnit& unit;
    const clang::FunctionDecl* decl;
    const clang::DeclContext* from;
    Options options;

    clang::FileID fid;
    std::uint32_t base = 0;
    llvm::StringRef source;
    /// The declaration's tokens, comments and directive ends left out, at
    /// offsets in `source`; a keyword is its own kind.
    std::vector<Token> tokens;
    std::vector<Patch> patches;
    /// The span the respelled return type replaces.
    std::optional<std::pair<std::uint32_t, std::uint32_t>> return_type;
};

std::optional<std::string> definition_text(CompilationUnit& unit,
                                           const clang::FunctionDecl* decl,
                                           const clang::DeclContext* from,
                                           Options options = {}) {
    return Transform(unit, decl, from, options).run();
}

/// Where a same-file definition goes and the scope it is spelled for.
struct Placement {
    std::uint32_t offset;
    const clang::DeclContext* from;
    /// The end of the declaration the definition follows.
    clang::SourceLocation after;
    /// Code follows on the line the definition starts: it wants a blank
    /// line after it too.
    bool code_follows;
};

/// The declaration at file scope a definition of `decl` can follow: the
/// declaration itself, or the outermost one lexically enclosing it, a
/// class or the function a block-scope declaration is in.
const clang::Decl* file_scope_anchor(const clang::Decl* decl) {
    while(!at_file_scope(decl->getLexicalDeclContext())) {
        decl = clang::Decl::castFromDeclContext(decl->getLexicalDeclContext());
    }
    return decl;
}

/// The outermost class lexically enclosing `record`, the one whose end
/// completes the members' bodies written inline.
const clang::CXXRecordDecl* outermost_record(const clang::CXXRecordDecl* record) {
    while(auto* parent = llvm::dyn_cast<clang::CXXRecordDecl>(record->getLexicalDeclContext())) {
        record = parent;
    }
    return record;
}

/// The offset of the `;` ending a declaration whose last token is at
/// `end`, past the GNU attributes a class's closing brace may carry, a
/// macro's expansion included (`} __attribute__((packed));`); nullopt when
/// something else follows.
std::optional<std::uint32_t> semicolon_after(CompilationUnit& unit, clang::SourceLocation end) {
    auto tokens = unit.focus_file().tokens().expanded();
    auto token = ranges::partition_point(tokens, [&](const clang::syntax::Token& token) {
        return !unit.before(end, token.location());
    });
    while(token != tokens.end() && token->kind() == clang::tok::kw___attribute) {
        std::uint32_t depth = 0;
        do {
            ++token;
            if(token == tokens.end()) {
                return std::nullopt;
            }
            if(token->kind() == clang::tok::l_paren) {
                depth += 1;
            } else if(token->kind() == clang::tok::r_paren) {
                depth -= 1;
            }
        } while(depth > 0);
        ++token;
    }
    if(token == tokens.end() || token->kind() != clang::tok::semi) {
        return std::nullopt;
    }
    auto range = editable_range(unit, token->location());
    if(!range) {
        return std::nullopt;
    }
    return range->begin;
}

/// After the declaration statement `anchor` is part of (`struct S {...}
/// s;` and `typedef struct S {...} T;` end past the name): past its `;`,
/// and past the rest of that line when only blanks or a comment remain
/// there; right after it otherwise, inside whatever encloses it on that
/// line (`namespace ns { void f(); }`).
std::optional<Placement> placement_after(CompilationUnit& unit, const clang::Decl* anchor) {
    // A class still being typed has no closing brace, nor has the class of
    // a lambda, which at file scope sits in a variable's initializer.
    if(auto* tag = llvm::dyn_cast<clang::TagDecl>(anchor);
       tag && tag->getBraceRange().getEnd().isInvalid()) {
        return std::nullopt;
    }
    auto end = anchor->getEndLoc();
    for(auto* next = anchor->getNextDeclInContext(); next; next = next->getNextDeclInContext()) {
        // The global `operator new` and kin are declared on first use, in
        // the middle of the context's declarations.
        if(next->isImplicit()) {
            continue;
        }
        if(unit.before(anchor->getBeginLoc(), next->getBeginLoc())) {
            break;
        }
        end = next->getEndLoc();
    }
    auto range = editable_range(unit, end);
    if(!range) {
        return std::nullopt;
    }
    auto content = unit.focus_file().content();
    auto offset = range->end;
    if(auto semicolon = semicolon_after(unit, end)) {
        offset = *semicolon + 1;
    }
    auto line = line_end(content, offset);
    auto rest = content.slice(offset, line).trim();
    if(rest.empty() || rest.starts_with("//")) {
        offset = line;
    }
    return Placement{
        .offset = offset,
        .from = anchor->getLexicalDeclContext(),
        .after = end,
        .code_follows = offset < content.size() && content[offset] != '\n' &&
                        offset == line_begin(content, offset),
    };
}

/// After the last out-of-line definition of the class's members in the
/// focus file, else after the class.
std::optional<Placement> member_placement(CompilationUnit& unit,
                                          const clang::CXXRecordDecl* record) {
    auto definitions = out_of_line_definitions(unit, record);
    if(!definitions.empty()) {
        return placement_after(unit, written_declaration(definitions.back()));
    }
    return placement_after(unit, file_scope_anchor(record));
}

std::optional<Placement> placement_of(CompilationUnit& unit, const clang::FunctionDecl* decl) {
    if(auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(decl)) {
        return member_placement(unit, method->getParent());
    }
    return placement_after(unit, file_scope_anchor(written_declaration(decl)));
}

/// The definition an implicit specialization instantiates: its pattern's,
/// once instantiated; before that, the last of the definitions of the
/// primary template and its partial specializations, any of which the
/// first use may choose (`std::function` defines only a partial one).
const clang::TagDecl*
    pattern_definition(CompilationUnit& unit,
                       const clang::ClassTemplateSpecializationDecl* specialization) {
    auto pattern = specialization->getSpecializedTemplateOrPartial();
    if(auto* partial = llvm::dyn_cast<clang::ClassTemplatePartialSpecializationDecl*>(pattern)) {
        return partial->getDefinition();
    }
    auto* primary = llvm::cast<clang::ClassTemplateDecl*>(pattern);
    const clang::TagDecl* last = primary->getTemplatedDecl()->getDefinition();
    if(specialization->hasDefinition()) {
        return last;
    }
    llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl*> partials;
    primary->getPartialSpecializations(partials);
    for(const auto* partial: partials) {
        const auto* defined = partial->getDefinition();
        if(defined && (!last || unit.before(last->getEndLoc(), defined->getEndLoc()))) {
            last = defined;
        }
    }
    return last;
}

/// Whether a definition spelled at `from` defines `decl`. `from` must
/// enclose it, past namespaces its qualifier names: one the qualifier
/// skips, unnamed or inline, would leave the definition declaring a new
/// entity, or naming the class of a member ambiguously beside a class of
/// that name outside it. Inside `extern "C"`, the definition would
/// give a C++ function C linkage.
bool defines_from(const clang::NamedDecl* decl, const clang::DeclContext* from) {
    auto* scope = from->getRedeclContext();
    if(!scope->Encloses(decl->getDeclContext())) {
        return false;
    }
    if(auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl);
       function && !llvm::isa<clang::CXXMethodDecl>(function) && from->isExternCContext() &&
       !function->isExternC()) {
        return false;
    }
    for(auto* context = decl->getDeclContext()->getRedeclContext(); !context->Equals(scope);
        context = context->getParent()->getRedeclContext()) {
        auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(context);
        if(ns && (ns->isAnonymousNamespace() || ns->isInline())) {
            return false;
        }
    }
    return true;
}

/// The placement moved past `definition` when it lies further on in the
/// focus file; nullopt when the definition comes later elsewhere, or a
/// definition of the function past it could not name the function.
std::optional<Placement> placement_past(CompilationUnit& unit,
                                        Placement placement,
                                        const clang::TagDecl* definition,
                                        const clang::FunctionDecl* decl) {
    if(!unit.before(placement.after, definition->getEndLoc())) {
        return placement;
    }
    auto moved = placement_after(unit, file_scope_anchor(definition));
    if(!moved || !defines_from(decl, moved->from)) {
        return std::nullopt;
    }
    return moved;
}

std::uint64_t container_entity(CompilationUnit& unit, const clang::FunctionDecl* decl) {
    if(auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(decl)) {
        return unit.get<EntityTable>().entity(outermost_record(method->getParent()));
    }
    return 0;
}

DefineRequest at_placement(const Placement& placement, std::vector<DefinitionPiece> pieces) {
    return DefineRequest{
        .range = {placement.offset, placement.offset},
        .before = "\n",
        .after = placement.code_follows ? "\n" : "",
        .pieces = std::move(pieces),
    };
}

/// The part of a module a declaration is written in.
enum class ModulePart : std::uint8_t {
    /// None: a header's, a global module fragment's, a file's of no module.
    None,
    /// The purview of an interface unit, a partition's included.
    Interface,
    /// The private module fragment of a primary interface unit.
    Private,
    /// An implementation unit, `module M;`.
    Implementation,
};

ModulePart module_part(const clang::Decl* decl) {
    const auto* module = decl->getOwningModule();
    if(!module) {
        return ModulePart::None;
    }
    switch(module->Kind) {
        case clang::Module::ModuleInterfaceUnit:
        case clang::Module::ModulePartitionInterface: return ModulePart::Interface;
        case clang::Module::PrivateModuleFragment: return ModulePart::Private;
        case clang::Module::ModuleImplementationUnit: return ModulePart::Implementation;
        default: return ModulePart::None;
    }
}

/// Whether `decl` is in the purview of its module's primary interface,
/// the only unit a private module fragment may be in.
bool in_primary_interface(const clang::Decl* decl) {
    const auto* module = decl->getOwningModule();
    return module && module->Kind == clang::Module::ModuleInterfaceUnit;
}

/// The module the focus file is a unit of, `M` of `M:part`.
std::string primary_module(CompilationUnit& unit) {
    return unit.module_name().split(':').first.str();
}

/// The innermost namespace enclosing `context`, null in the global one.
const clang::NamespaceDecl* enclosing_namespace(const clang::DeclContext* context) {
    for(; context; context = context->getParent()) {
        if(auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(context)) {
            return ns;
        }
    }
    return nullptr;
}

/// The names of the namespaces enclosing `context`, outermost first; empty
/// in the global namespace, or when an inline or unnamed one is among
/// them: no block written for the names alone is that namespace.
std::vector<std::string> namespace_scope(const clang::DeclContext* context) {
    std::vector<std::string> names;
    for(auto* ns = enclosing_namespace(context); ns; ns = enclosing_namespace(ns->getParent())) {
        if(ns->isAnonymousNamespace() || ns->isInline()) {
            return {};
        }
        names.push_back(ns->getNameAsString());
    }
    ranges::reverse(names);
    return names;
}

/// What the focus file's text in `span` names that it does not declare
/// within `own`: the declarations its names find, and the macros it
/// expands, each with its name.
struct Uses {
    llvm::SmallVector<const clang::NamedDecl*, 8> decls;
    llvm::SmallVector<std::pair<std::string, const clang::MacroInfo*>, 2> macros;
};

Uses uses_in(CompilationUnit& unit, LocalSourceRange span, LocalSourceRange own) {
    Uses uses;
    auto focus = unit.focus_file();
    auto in = [&](clang::SourceLocation location, LocalSourceRange range) {
        if(location.isInvalid()) {
            return false;
        }
        auto [file, offset] = unit.produced_at(location);
        return focus.contains(file) && range.contains(offset);
    };
    const auto& semantics = unit.get<Semantics>();
    auto entries = semantics.node_entries();
    for(std::uint32_t i = 0; i < entries.size() && entries[i].node.is_ast();) {
        if(const auto* decl = entries[i].node.get<clang::Decl>()) {
            auto range = editable_range(unit, decl->getSourceRange());
            if(range && (range->end <= span.begin || range->begin >= span.end)) {
                i = entries[i].subtree_end;
                continue;
            }
        }
        for(const auto& occurrence: resolve_occurrences(semantics, i)) {
            if(!occurrence.kind.declares() && in(occurrence.location, span) &&
               !in(occurrence.decl->getLocation(), own)) {
                uses.decls.push_back(occurrence.decl);
            }
        }
        i += 1;
    }
    if(auto it = unit.directives().find(focus.file()); it != unit.directives().end()) {
        for(const auto& macro: it->second.macros) {
            if(macro.kind == MacroRef::Ref && in(macro.loc, span)) {
                uses.macros.emplace_back(unit.token_spelling(macro.loc), macro.macro);
            }
        }
    }
    return uses;
}

/// Whether each identifier the focus file's text in `span` spells, and
/// each one the macros it expands spell, names at `point` the macro it
/// names where the text is written, or none as there: text moved there
/// expands the same. At the end of the compile for no point,
/// what text moved past everything, or into a file reading the focus file,
/// meets.
bool expands_alike(CompilationUnit& unit, LocalSourceRange span, clang::SourceLocation point) {
    auto focus = unit.focus_file();
    auto& preprocessor = unit.sema().getPreprocessor();
    llvm::SmallPtrSet<const clang::IdentifierInfo*, 8> checked;
    // A macro the text expands where it is expands the identifiers its
    // replacement spells there too.
    auto alike = [&](this auto& self,
                     const clang::IdentifierInfo* identifier,
                     clang::SourceLocation written) -> bool {
        if(!identifier->hadMacroDefinition() || !checked.insert(identifier).second) {
            return true;
        }
        const auto* here = preprocessor.getMacroDefinitionAtLoc(identifier, written).getMacroInfo();
        auto* there = point.isValid()
                          ? preprocessor.getMacroDefinitionAtLoc(identifier, point).getMacroInfo()
                          : preprocessor.getMacroInfo(identifier);
        if(here != there) {
            return false;
        }
        return !here || ranges::all_of(here->tokens(), [&](const clang::Token& token) {
            const auto* spelled = token.getIdentifierInfo();
            return !spelled || self(spelled, written);
        });
    };
    for(const auto& token: focus.lexical().code_from(span.begin)) {
        if(token.range.begin >= span.end) {
            break;
        }
        if(token.is_identifier() &&
           !alike(preprocessor.getIdentifierInfo(token.text(focus.content())),
                  focus.location(token.range.begin))) {
            return false;
        }
    }
    return true;
}

/// Whether the file the compile read at `location`, a macro's invocation
/// for what it produces, is `file` or one it includes, directly or not.
bool reaches(CompilationUnit& unit, clang::FileID file, clang::SourceLocation location) {
    for(auto at = unit.produced_at(location).file; at.isValid();) {
        if(at == file) {
            return true;
        }
        auto include = unit.include_location(at);
        if(include.isInvalid()) {
            return false;
        }
        at = unit.written_at(include).file;
    }
    return false;
}

/// Whether what `location` declares is seen at `point` from wherever the
/// file holding the point is read: declared before it, in that file or in
/// one it includes. The compiler declares its own names everywhere.
bool seen_from(CompilationUnit& unit, clang::SourceLocation location, clang::SourceLocation point) {
    if(location.isInvalid() || unit.is_builtin_file(unit.produced_at(location).file)) {
        return true;
    }
    return unit.before(location, point) && reaches(unit, unit.produced_at(point).file, location);
}

/// Whether every name and macro `uses` holds is seen at `point`
/// (seen_from), with the definitions its uses need: a text moved there
/// finds what it found where it was. In the body of a member of `record`,
/// compiled at the end of the outermost class, so are the members of the
/// class and of its enclosing classes, wherever they are declared, and the
/// classes completed by then.
bool seen_at(CompilationUnit& unit,
             const Uses& uses,
             clang::SourceLocation point,
             const clang::CXXRecordDecl* record = nullptr) {
    auto member = [&](const clang::NamedDecl* decl) {
        for(const clang::DeclContext* context = record;
            context && llvm::isa<clang::CXXRecordDecl>(context);
            context = context->getParent()) {
            if(decl->getDeclContext()->Equals(context)) {
                return true;
            }
        }
        return false;
    };
    auto end = record ? outermost_record(record)->getBraceRange().getEnd() : point;
    // A name is seen through any of its declarations; what a use needs
    // only a definition gives (requirements) through that one.
    for(const auto* decl: uses.decls) {
        auto needed = requirements(unit.context(), decl);
        if((!member(decl) &&
            ranges::none_of(needed.front()->redecls(),
                            [&](const clang::Decl* redecl) {
                                return seen_from(unit, redecl->getLocation(), point);
                            })) ||
           !ranges::all_of(views::drop(needed, 1), [&](const clang::Decl* required) {
               return seen_from(unit,
                                required->getLocation(),
                                llvm::isa<clang::TagDecl>(required) ? end : point);
           })) {
            return false;
        }
    }
    return ranges::all_of(uses.macros, [&](const auto& macro) {
        return seen_from(unit, macro.second->getDefinitionLoc(), point);
    });
}

/// Add what lookup in the text of `decl`, which `uses` holds the names of,
/// may find through them, written before it: the using-directives and the
/// using-declarations of those names the focus file writes at file scope,
/// and in the namespaces enclosing `decl` the using-directives and the
/// using-declarations of those names, wherever written.
void add_usings(CompilationUnit& unit, Uses& uses, const clang::FunctionDecl* decl) {
    auto location = decl->getBeginLoc();
    auto before = [&](const clang::Decl* each) {
        return unit.before(each->getLocation(), location);
    };
    auto names = uses.decls.size();
    // A using-declaration matters for a name the text uses, an alias only
    // where the text names it, which its names hold already.
    auto named = [&](const clang::NamedDecl* each) {
        return ranges::any_of(views::take(uses.decls, names), [&](const clang::NamedDecl* used) {
            return used->getDeclName() == each->getDeclName();
        });
    };
    for_each_file_scope_decl(unit, [&](const clang::Decl* each) {
        const auto* using_decl = llvm::dyn_cast<clang::UsingDecl>(each);
        if((llvm::isa<clang::UsingDirectiveDecl, clang::UsingEnumDecl>(each) ||
            (using_decl && named(using_decl))) &&
           before(each)) {
            uses.decls.push_back(llvm::cast<clang::NamedDecl>(each));
        }
    });
    for(const auto* context = decl->getDeclContext()->getEnclosingNamespaceContext();;
        context = context->getParent()->getEnclosingNamespaceContext()) {
        // An unnamed namespace's own directive, which the compiler writes,
        // has no location but its brace.
        for(const auto* directive: context->using_directives()) {
            if(unit.before(directive->getBeginLoc(), location)) {
                uses.decls.push_back(directive);
            }
        }
        for(std::size_t index = 0; index < names; index += 1) {
            for(const auto* found: context->lookup(uses.decls[index]->getDeclName())) {
                if(llvm::isa<clang::UsingShadowDecl>(found) && before(found)) {
                    uses.decls.push_back(found);
                }
            }
        }
        if(context->isTranslationUnit()) {
            break;
        }
    }
}

/// The declarations the type a deduced return type of `decl` deduces
/// names, which a text spelling that type names too.
Uses deduced_names(const clang::FunctionDecl* decl) {
    struct Finder : clang::RecursiveASTVisitor<Finder> {
        bool VisitTagType(clang::TagType* type) {
            const clang::NamedDecl* named = type->getDecl();
            if(auto* specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(named);
               specialization && !specialization->isExplicitSpecialization()) {
                named = specialization->getSpecializedTemplate();
            }
            uses.decls.push_back(named);
            // Its spelling names the arguments of the specializations it is
            // or is a member of, which a type deduced without sugar leaves
            // to the declarations.
            for(const clang::DeclContext* context = type->getDecl(); context;
                context = context->getParent()) {
                if(auto* specialization =
                       llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(context)) {
                    for(const auto& argument: specialization->getTemplateArgs().asArray()) {
                        TraverseTemplateArgument(argument);
                    }
                }
            }
            return true;
        }

        bool VisitTypedefType(clang::TypedefType* type) {
            uses.decls.push_back(type->getDecl());
            return true;
        }

        /// A value or a template an argument names is spelled by its name,
        /// an enumerator by its type's.
        bool TraverseTemplateArgument(const clang::TemplateArgument& argument) {
            if(argument.getKind() == clang::TemplateArgument::Declaration) {
                uses.decls.push_back(argument.getAsDecl());
            } else if(argument.getKind() == clang::TemplateArgument::Integral) {
                TraverseType(argument.getIntegralType());
            } else if(argument.getKind() == clang::TemplateArgument::Template) {
                if(auto* named = argument.getAsTemplate().getAsTemplateDecl()) {
                    uses.decls.push_back(named);
                }
            }
            return RecursiveASTVisitor::TraverseTemplateArgument(argument);
        }

        bool VisitTemplateSpecializationType(clang::TemplateSpecializationType* type) {
            if(auto* named = type->getTemplateName().getAsTemplateDecl()) {
                uses.decls.push_back(named);
            }
            return true;
        }

        /// `size_t`, `ptrdiff_t` and `nullptr_t`, which the compiler names
        /// itself, are spelled by the standard names declaring them
        /// (standard_spellings): `std`'s, else the global namespace's.
        void add_standard(llvm::StringRef name) {
            auto* translation_unit = context->getTranslationUnitDecl();
            auto* member = &context->Idents.get(name);
            for(const auto* found: translation_unit->lookup(&context->Idents.get("std"))) {
                if(const auto* standard = llvm::dyn_cast<clang::NamespaceDecl>(found)) {
                    if(auto declared = standard->lookup(member); !declared.empty()) {
                        uses.decls.append(declared.begin(), declared.end());
                        return;
                    }
                }
            }
            auto declared = translation_unit->lookup(member);
            uses.decls.append(declared.begin(), declared.end());
        }

        bool VisitPredefinedSugarType(clang::PredefinedSugarType* type) {
            switch(type->getKind()) {
                case clang::PredefinedSugarType::Kind::SizeT: add_standard("size_t"); break;
                case clang::PredefinedSugarType::Kind::PtrdiffT: add_standard("ptrdiff_t"); break;
                case clang::PredefinedSugarType::Kind::SignedSizeT: break;
            }
            return true;
        }

        bool VisitBuiltinType(clang::BuiltinType* type) {
            if(type->getKind() == clang::BuiltinType::NullPtr) {
                add_standard("nullptr_t");
            }
            return true;
        }

        clang::ASTContext* context = nullptr;

        Uses uses;
    };

    Finder finder;
    finder.context = &decl->getASTContext();
    if(decl->getDeclaredReturnType()->getContainedAutoType()) {
        finder.TraverseType(decl->getReturnType());
    }
    return std::move(finder.uses);
}

/// The classes and enumerations what it visits needs complete beyond what
/// its names need (requirements): the variables it declares held by value,
/// in arrays too, what it computes, measures, deletes, throws, casts
/// dynamically or between a class and its base, steps a pointer over,
/// names in `typeid` or catches; with the types a specialization among
/// them takes, which a member of it instantiated there may need complete.
struct CompletedTypeFinder : clang::RecursiveASTVisitor<CompletedTypeFinder> {
    void add(clang::QualType type) {
        if(type.isNull() || type->isDependentType()) {
            return;
        }
        const auto* tag = type->getBaseElementTypeUnsafe()->getAsTagDecl();
        if(!tag || tag->getParentFunctionOrMethod() || ranges::contains(uses.decls, tag)) {
            return;
        }
        uses.decls.push_back(tag);
        if(auto* specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(tag)) {
            add_types(specialization->getTemplateArgs().asArray());
        }
    }

    void add_types(llvm::ArrayRef<clang::TemplateArgument> arguments) {
        for(const auto& argument: arguments) {
            if(argument.getKind() == clang::TemplateArgument::Type) {
                add(argument.getAsType());
            } else if(argument.getKind() == clang::TemplateArgument::Pack) {
                add_types(argument.getPackAsArray());
            }
        }
    }

    void add_pointee(const clang::Expr* expr) {
        if(auto pointee = expr->getType()->getPointeeType(); !pointee.isNull()) {
            add(pointee);
        }
    }

    bool VisitExpr(clang::Expr* expr) {
        add(expr->getType());
        return true;
    }

    bool VisitBinaryOperator(clang::BinaryOperator* op) {
        if(op->isAdditiveOp() || op->getOpcode() == clang::BO_AddAssign ||
           op->getOpcode() == clang::BO_SubAssign) {
            add_pointee(op->getLHS());
            add_pointee(op->getRHS());
        }
        return true;
    }

    bool VisitUnaryOperator(clang::UnaryOperator* op) {
        if(op->isIncrementDecrementOp()) {
            add_pointee(op->getSubExpr());
        }
        return true;
    }

    bool VisitCXXThrowExpr(clang::CXXThrowExpr* expr) {
        if(const auto* thrown = expr->getSubExpr()) {
            add_pointee(thrown);
        }
        return true;
    }

    bool VisitCastExpr(clang::CastExpr* cast) {
        auto kind = cast->getCastKind();
        if(kind == clang::CK_DerivedToBase || kind == clang::CK_UncheckedDerivedToBase ||
           kind == clang::CK_BaseToDerived || kind == clang::CK_Dynamic) {
            add_pointee(cast->getSubExpr());
            add_pointee(cast);
        }
        return true;
    }

    bool VisitUnaryExprOrTypeTraitExpr(clang::UnaryExprOrTypeTraitExpr* expr) {
        add(expr->getTypeOfArgument().getNonReferenceType());
        return true;
    }

    bool VisitCXXDeleteExpr(clang::CXXDeleteExpr* expr) {
        add(expr->getDestroyedType());
        return true;
    }

    bool VisitCXXTypeidExpr(clang::CXXTypeidExpr* expr) {
        if(expr->isTypeOperand()) {
            add(expr->getTypeOperandSourceInfo()->getType().getNonReferenceType());
        }
        return true;
    }

    bool VisitCXXCatchStmt(clang::CXXCatchStmt* handler) {
        if(auto* caught = handler->getExceptionDecl()) {
            auto type = caught->getType().getNonReferenceType();
            add(type);
            if(auto pointee = type->getPointeeType(); !pointee.isNull()) {
                add(pointee);
            }
        }
        return true;
    }

    bool VisitVarDecl(clang::VarDecl* variable) {
        add(variable->getType());
        return true;
    }

    Uses uses;
};

/// The classes and enumerations a definition of `decl` needs complete
/// (CompletedTypeFinder): its return type held by value, what its
/// parameters and body need, and for a constructor or a destructor the
/// bases and members it initializes and destroys.
Uses completed_types(const clang::FunctionDecl* decl) {
    CompletedTypeFinder finder;
    finder.add(decl->getReturnType());
    if(llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(decl)) {
        const auto* record = llvm::cast<clang::CXXMethodDecl>(decl)->getParent();
        for(const auto& base: record->bases()) {
            finder.add(base.getType());
        }
        for(const auto* field: record->fields()) {
            finder.add(field->getType());
        }
    }
    finder.TraverseDecl(const_cast<clang::FunctionDecl*>(decl));
    return std::move(finder.uses);
}

/// The entities of the classes a definition of `decl` needs complete
/// (completed_types), as the index records their definitions: a
/// specialization's by its template.
std::vector<std::uint64_t> completed_entities(CompilationUnit& unit,
                                              const clang::FunctionDecl* decl) {
    std::vector<std::uint64_t> entities;
    for(const auto* named: completed_types(decl).decls) {
        if(llvm::isa<clang::CXXRecordDecl>(named)) {
            entities.push_back(unit.get<EntityTable>().entity(decls::normalize(named)));
        }
    }
    return entities;
}

/// The classes and enumerations the default arguments of `decl` need
/// complete where it is declared (CompletedTypeFinder).
Uses default_argument_types(const clang::FunctionDecl* decl) {
    CompletedTypeFinder finder;
    for(const auto* param: decl->parameters()) {
        if(param->hasDefaultArg() && !param->hasUnparsedDefaultArg() &&
           !param->hasUninstantiatedDefaultArg()) {
            finder.TraverseStmt(const_cast<clang::Expr*>(param->getDefaultArg()));
        }
    }
    return std::move(finder.uses);
}

/// The parameters whose default arguments the calls of the body of `decl`
/// take, each in the declaration that gives it: text moved where that
/// declaration is not seen would call with too few arguments.
Uses default_arguments(const clang::FunctionDecl* decl) {
    struct Finder : clang::RecursiveASTVisitor<Finder> {
        bool VisitCXXDefaultArgExpr(clang::CXXDefaultArgExpr* expr) {
            const auto* param = expr->getParam();
            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(param->getDeclContext());
            if(!function) {
                return true;
            }
            auto index = param->getFunctionScopeIndex();
            for(const auto* redecl: function->redecls()) {
                if(index < redecl->getNumParams()) {
                    const auto* each = redecl->getParamDecl(index);
                    if(each->hasDefaultArg() && !each->hasInheritedDefaultArg()) {
                        uses.decls.push_back(each);
                    }
                }
            }
            return true;
        }

        Uses uses;
    };

    Finder finder;
    finder.TraverseDecl(const_cast<clang::FunctionDecl*>(decl));
    return std::move(finder.uses);
}

/// The definition completing `record` in this TU: a class template's
/// implicit specialization completes with its pattern's definition,
/// instantiated yet or not.
const clang::TagDecl* completing_definition(CompilationUnit& unit,
                                            const clang::CXXRecordDecl* record) {
    if(auto* specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
       specialization && !specialization->isExplicitSpecialization()) {
        return pattern_definition(unit, specialization);
    }
    return record->getDefinition();
}

/// The last definition of the classes a definition of the function needs
/// complete (completed_types, completing_definition); null when it needs
/// none, nullopt when one has no definition in this TU. A class the
/// compiler defines itself, such as AArch64's `va_list`, is complete
/// everywhere.
std::optional<const clang::TagDecl*> last_needed_definition(CompilationUnit& unit,
                                                            const clang::FunctionDecl* decl) {
    const clang::TagDecl* last = nullptr;
    for(const auto* named: completed_types(decl).decls) {
        const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(named);
        if(!record) {
            continue;
        }
        const auto* definition = completing_definition(unit, record);
        if(!definition) {
            return std::nullopt;
        }
        if(definition->getEndLoc().isValid() &&
           (!last || unit.before(last->getEndLoc(), definition->getEndLoc()))) {
            last = definition;
        }
    }
    return last;
}

/// The names `uses` finds at namespace scope, each with every entity of
/// that name the namespaces it is found in declare in the compile: a file
/// declaring another one may make lookup there find it.
std::vector<UsedName> used_names(CompilationUnit& unit, const Uses& uses) {
    std::vector<UsedName> names;
    for(const auto* decl: uses.decls) {
        const auto* scope = decl->getDeclContext()->getRedeclContext();
        if(!scope->isFileContext() || llvm::isa<clang::UsingDirectiveDecl>(decl)) {
            continue;
        }
        auto spelled = decl->getDeclName().getAsString();
        auto used = ranges::find(names, spelled, &UsedName::name);
        if(used == names.end()) {
            used = names.insert(names.end(), UsedName{.name = std::move(spelled)});
        }
        for(const auto* found: scope->lookup(decl->getDeclName())) {
            auto entity = unit.get<EntityTable>().entity(found);
            if(!ranges::contains(used->entities, entity)) {
                used->entities.push_back(entity);
            }
        }
    }
    return names;
}

/// Whether the compile declares, after `location`, an entity of a name
/// `uses` finds at namespace scope that lookup from `context` would find
/// too: another overload in the namespace the name is found in, or a
/// declaration hiding it in one searched before, written there or brought
/// by a using-directive. Text moved past that declaration may find it.
bool declared_later(CompilationUnit& unit,
                    const Uses& uses,
                    const clang::DeclContext* context,
                    clang::SourceLocation location) {
    auto later = [&](const clang::NamedDecl* found) {
        return ranges::none_of(found->redecls(), [&](const clang::Decl* redecl) {
            return redecl->getLocation().isInvalid() ||
                   unit.before(redecl->getLocation(), location);
        });
    };
    return ranges::any_of(uses.decls, [&](const clang::NamedDecl* decl) {
        const auto* scope = decl->getDeclContext()->getRedeclContext();
        if(!scope->isFileContext() || llvm::isa<clang::UsingDirectiveDecl>(decl)) {
            return false;
        }
        // Lookup finds what an inline namespace declares in the namespace
        // enclosing it.
        const auto* found_in = scope;
        while(auto* inline_namespace = llvm::dyn_cast<clang::NamespaceDecl>(found_in)) {
            if(!inline_namespace->isInline()) {
                break;
            }
            found_in = inline_namespace->getParent()->getRedeclContext();
        }
        // The namespaces from `context` out to the one the name is found
        // in, all of them for one found elsewhere, through a qualifier or
        // a using-directive, then that one, and the one declaring it.
        llvm::SmallVector<const clang::DeclContext*, 4> searched;
        for(const auto* each = context->getEnclosingNamespaceContext();;
            each = each->getParent()->getEnclosingNamespaceContext()) {
            searched.push_back(each);
            if(each->Equals(found_in) || each->isTranslationUnit()) {
                break;
            }
        }
        if(!searched.back()->Equals(found_in)) {
            searched.push_back(found_in);
        }
        if(!found_in->Equals(scope)) {
            searched.push_back(scope);
        }
        auto name = decl->getDeclName();
        const auto* entity = decl->getUnderlyingDecl()->getCanonicalDecl();
        auto other = [&](const clang::NamedDecl* found) {
            return found->getUnderlyingDecl()->getCanonicalDecl() != entity;
        };
        return ranges::any_of(searched, [&](const clang::DeclContext* each) {
            return ranges::any_of(each->lookup(name),
                                  [&](const clang::NamedDecl* found) {
                                      return later(found) && other(found);
                                  }) ||
                   llvm::any_of(
                       each->using_directives(),
                       [&](const clang::UsingDirectiveDecl* directive) {
                           auto found = directive->getNominatedNamespace()->lookup(name);
                           return ranges::any_of(found, [&](const clang::NamedDecl* brought) {
                               return other(brought) &&
                                      (later(brought) ||
                                       unit.before(location, directive->getBeginLoc()));
                           });
                       });
        });
    });
}

/// The files a text with `uses`, copied from the focus file into another
/// unit of its module, needs that unit to read: the headers declaring the
/// names and defining the macros, and with `modules` the module units
/// declaring the names, which an implementation unit sees through its
/// interface's purview anyway. Nullopt when no other unit sees one of
/// them: what the focus file itself declares outside the module's
/// interface purview.
std::optional<std::vector<std::string>> reads_of(CompilationUnit& unit,
                                                 const Uses& uses,
                                                 bool modules) {
    auto focus = unit.focus_file();
    llvm::SetVector<llvm::StringRef> reads;
    // Where a name or a macro is declared: a file the unit must read, or
    // one it reads already.
    auto read = [&](clang::SourceLocation location, bool in_module) {
        if(location.isInvalid()) {
            return true;
        }
        auto file = unit.produced_at(location).file;
        if(unit.is_builtin_file(file)) {
            return true;
        }
        if(focus.contains(file)) {
            return in_module;
        }
        if(!in_module || modules) {
            reads.insert(unit.file_path(file));
        }
        return true;
    };
    // What a use needs, its first declaration and the definitions it
    // needs (requirements). A name the focus file gives internal linkage,
    // or declares in an unnamed namespace, stays in it: another unit's
    // lookup does not find it.
    for(const auto* decl: uses.decls) {
        for(const auto* required: requirements(unit.context(), decl)) {
            auto part = module_part(required);
            const auto* named = llvm::dyn_cast<clang::NamedDecl>(required);
            bool in_module = part == ModulePart::Interface ||
                             (required->isInNamedModule() && !required->isInCurrentModuleUnit());
            if(part == ModulePart::Private || part == ModulePart::Implementation ||
               (((named && named->getFormalLinkage() == clang::Linkage::Internal) ||
                 required->isInAnonymousNamespace()) &&
                focus.contains(unit.produced_at(required->getLocation()).file)) ||
               !read(required->getLocation(), in_module)) {
                return std::nullopt;
            }
        }
    }
    for(const auto& macro: uses.macros) {
        if(!read(macro.second->getDefinitionLoc(), false)) {
            return std::nullopt;
        }
    }
    return ranges::to<std::vector<std::string>>(reads | views::transform(&llvm::StringRef::str));
}

/// The lines `range` spans when nothing else is written on them, else the
/// range itself: a declaration removed takes its lines along.
LocalSourceRange whole_lines(llvm::StringRef content, LocalSourceRange range) {
    auto end = line_end(content, range.end);
    if(!begins_line(content, range.begin) || !content.slice(range.end, end).trim().empty()) {
        return range;
    }
    auto begin = line_begin(content, range.begin);
    // A blank line on both sides keeps one.
    if(begin > 0 && end < content.size() && begins_line(content, begin - 1) &&
       content.slice(line_begin(content, begin - 1), begin).trim().empty() &&
       content.slice(end, line_end(content, end)).trim().empty()) {
        end = line_end(content, end);
    }
    return {begin, end};
}

/// Whether the definition gives the function what its other declarations
/// lack: default arguments, its template's included, or attributes none of
/// them writes alike.
bool adds_to_declarations(const clang::FunctionDecl* decl) {
    const auto& policy = decl->getASTContext().getPrintingPolicy();
    auto printed = [&](const clang::Attr* attr) {
        std::string text;
        llvm::raw_string_ostream out(text);
        attr->printPretty(out, policy);
        return text;
    };
    // The same attribute, its arguments included.
    auto written = [&](const clang::FunctionDecl* each, const clang::Attr* wanted) {
        return ranges::any_of(each->attrs(), [&](const clang::Attr* attr) {
            return !attr->isInherited() && !attr->isImplicit() &&
                   attr->getKind() == wanted->getKind() && printed(attr) == printed(wanted);
        });
    };
    auto own_default = [](const clang::NamedDecl* param) {
        if(auto* type = llvm::dyn_cast<clang::TemplateTypeParmDecl>(param)) {
            return type->hasDefaultArgument() && !type->defaultArgumentWasInherited();
        }
        if(auto* value = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(param)) {
            return value->hasDefaultArgument() && !value->defaultArgumentWasInherited();
        }
        auto* nested = llvm::cast<clang::TemplateTemplateParmDecl>(param);
        return nested->hasDefaultArgument() && !nested->defaultArgumentWasInherited();
    };
    const auto* described = decl->getDescribedFunctionTemplate();
    return ranges::any_of(decl->parameters(),
                          [](const clang::ParmVarDecl* param) {
                              return param->hasDefaultArg() && !param->hasInheritedDefaultArg();
                          }) ||
           (described && ranges::any_of(*described->getTemplateParameters(), own_default)) ||
           ranges::any_of(decl->attrs(), [&](const clang::Attr* attr) {
               return !attr->isInherited() && !attr->isImplicit() &&
                      ranges::none_of(decl->redecls(), [&](const clang::FunctionDecl* other) {
                          return other != decl && written(other, attr);
                      });
           });
}

/// The text a definition takes up in the focus file: its own template
/// head and its classes', its leading attributes, and the `export` or
/// `extern "C"` written for it alone; nullopt when a macro spells an end,
/// when a conditional is open across one or across the start of the body,
/// whose other branches the text would leave behind or take along, or
/// around the definition, which other configurations compile otherwise,
/// when the text defines or undefines a macro, or holds a literal spanning
/// lines.
std::optional<LocalSourceRange> definition_range(CompilationUnit& unit,
                                                 const clang::FunctionDecl* decl) {
    auto range = decls::written_range(decl);
    for(const auto* parent = llvm::cast<clang::Decl>(written_declaration(decl));;) {
        parent = llvm::cast<clang::Decl>(parent->getLexicalDeclContext());
        auto* exported = llvm::dyn_cast<clang::ExportDecl>(parent);
        auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(parent);
        if((exported && exported->hasBraces()) || (linkage && linkage->hasBraces()) ||
           (!exported && !linkage)) {
            break;
        }
        range = parent->getSourceRange();
    }
    auto focus = unit.focus_file();
    const auto& lexical = focus.lexical();
    auto balanced = [&](LocalSourceRange span) {
        std::uint32_t depth = 0;
        for(const auto& directive: lexical.directives) {
            if(!span.contains(directive.range.begin)) {
                continue;
            }
            using enum LexicalInfo::Directive::Kind;
            if(directive.kind == If) {
                depth += 1;
            } else if(directive.kind == Else && depth == 0) {
                return false;
            } else if(directive.kind == EndIf) {
                if(depth == 0) {
                    return false;
                }
                depth -= 1;
            } else if(directive.kind == Define ||
                      (directive.kind == Other && !lexical.words(directive).empty() &&
                       lexical.words(directive).front().text(focus.content()) == "undef")) {
                // What it defines or undefines past the text would change.
                return false;
            }
        }
        return depth == 0;
    };
    auto written = editable_range(unit, range);
    if(!written || !balanced(*written) || in_conditional(lexical, written->begin)) {
        return std::nullopt;
    }
    // A literal spanning lines would take the indentation the text takes.
    for(const auto& token: lexical.code_from(written->begin)) {
        if(token.range.begin >= written->end) {
            break;
        }
        if(clang::tok::isStringLiteral(token.kind) && token.text(focus.content()).contains('\n')) {
            return std::nullopt;
        }
    }
    if(decl->doesThisDeclarationHaveABody()) {
        auto body = editable_range(unit, {body_begin(unit, decl), decl->getEndLoc()});
        if(!body || !balanced(*body)) {
            return std::nullopt;
        }
    }
    return written;
}

/// Whether the selection lies in the function's body: an action on the
/// function as a whole stays off what is written inside it.
bool in_body(const Context& ctx, const clang::FunctionDecl* decl) {
    for(const auto* node = &ctx.innermost; node != &ctx.node; node = node->parent) {
        if(node->get<clang::Stmt>() == decl->getBody() || node->get<clang::CXXCtorInitializer>()) {
            return true;
        }
    }
    return false;
}

/// Whether a body can move away from the definition: one the user wrote,
/// of a function a definition elsewhere can name.
bool movable(const clang::FunctionDecl* decl) {
    return decl->doesThisDeclarationHaveABody() && !decl->isLateTemplateParsed() &&
           !decl->isImplicit() && !decl->isInvalidDecl() && !decl->isDefaulted() &&
           decl->getFriendObjectKind() == clang::Decl::FOK_None &&
           decl->getTemplateSpecializationKind() != clang::TSK_ExplicitSpecialization &&
           !llvm::isa<clang::CXXDeductionGuideDecl>(decl) && decl->getFunctionTypeLoc() &&
           !shares_declaration(decl) && qualifiable(decl);
}

/// Whether an earlier declaration of the function is one ordinary lookup
/// finds: a friend declaration or one at block scope is none.
bool redeclares(const clang::FunctionDecl* decl) {
    for(const auto* previous = decl->getPreviousDecl(); previous;
        previous = previous->getPreviousDecl()) {
        if(previous->getFriendObjectKind() == clang::Decl::FOK_None &&
           !previous->getLexicalDeclContext()->isFunctionOrMethod()) {
            return true;
        }
    }
    return false;
}

/// The edits leaving the definition a declaration where it is written: its
/// body replaced by `;`, a deduced return type spelled as the type deduced,
/// which its uses can no longer see. A definition redeclaring the function
/// goes whole, unless it gives default arguments or deduces its return
/// type, which the other declarations lack. Nullopt where neither can be.
std::optional<std::vector<TextReplacement>> body_removal(CompilationUnit& unit,
                                                         const clang::FunctionDecl* decl) {
    auto content = unit.focus_file().content();
    auto written = definition_range(unit, decl);
    auto body = editable_range(unit, {body_begin(unit, decl), decl->getEndLoc()});
    if(!written || !body) {
        return std::nullopt;
    }
    bool deduced = decl->getDeclaredReturnType()->getContainedDeducedType();
    if(redeclares(decl)) {
        if(deduced || adds_to_declarations(decl)) {
            return std::nullopt;
        }
        return std::vector<TextReplacement>{
            {whole_lines(content, *written), ""}
        };
    }
    std::vector<TextReplacement> edits;
    if(deduced) {
        // Another declaration, a later one or a friend, keeps the type
        // undeduced, which conflicts with one spelling it.
        if(!llvm::hasSingleElement(decl->redecls()) ||
           !seen_at(unit, deduced_names(decl), decl->getBeginLoc())) {
            return std::nullopt;
        }
        auto spelled = Transform(unit,
                                 decl,
                                 decl->getLexicalDeclContext(),
                                 {.spell_deduced = true, .keep_defaults = true})
                           .edits_in_place();
        if(!spelled) {
            return std::nullopt;
        }
        edits = std::move(spelled->second);
    }
    // The `;` follows the head's last token; comments after it stay.
    const auto& tokens = unit.focus_file().lexical().tokens;
    auto last = code_before(tokens, unit.focus_file().lexical().token_at(body->begin));
    if(!last) {
        return std::nullopt;
    }
    auto head_end = tokens[*last].range.end;
    auto removed = head_end;
    for(auto index = *last + 1; index < tokens.size() && tokens[index].range.end <= body->begin;
        index += 1) {
        removed = tokens[index].range.end;
    }
    if(removed == head_end) {
        edits.push_back({
            {head_end, body->end},
            ";"
        });
    } else {
        edits.push_back({
            {head_end, head_end},
            ";"
        });
        edits.push_back({
            {removed, body->end},
            ""
        });
    }
    return edits;
}

/// The body a definition's text moves along: from body_begin to its end.
std::optional<llvm::StringRef> body_text(CompilationUnit& unit, const clang::FunctionDecl* decl) {
    return spelled_text(unit, {body_begin(unit, decl), decl->getEndLoc()});
}

/// The text of `decl` for other files, spelled for the global scope and,
/// with `scope`, for the namespace enclosing it; nullopt where it would not
/// define the function (defines_from).
std::optional<DefinitionPiece> piece_of(CompilationUnit& unit,
                                        const clang::FunctionDecl* decl,
                                        std::uint64_t entity,
                                        bool scoped,
                                        Options options) {
    if(!defines_from(decl, unit.tu())) {
        return std::nullopt;
    }
    auto text = definition_text(unit, decl, unit.tu(), options);
    if(!text) {
        return std::nullopt;
    }
    DefinitionPiece piece{.entity = entity, .text = std::move(*text)};
    if(scoped) {
        auto in_scope =
            definition_text(unit, decl, enclosing_namespace(decl->getDeclContext()), options);
        if(!in_scope) {
            return std::nullopt;
        }
        piece.scoped = std::move(*in_scope);
    }
    return piece;
}

/// Where text placed in the focus file's private module fragment goes: at
/// the end of the last block of `scope` there past `after`, as the pieces'
/// scoped text, else at the end of the file, which opens the fragment when
/// it has none.
DefineRequest in_private_fragment(CompilationUnit& unit,
                                  llvm::ArrayRef<std::string> scope,
                                  std::vector<DefinitionPiece> pieces,
                                  std::uint32_t after = 0) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    const auto& lexical = focus.lexical();
    auto fragment = ranges::find_if(lexical.modules, [](const auto& module) {
        return module.kind == LexicalInfo::ModuleDeclaration::Kind::PrivateFragment;
    });
    std::optional<NamespaceBlock> block;
    if(auto blocks = fragment != lexical.modules.end() && !scope.empty()
                         ? namespace_blocks(content, lexical)
                         : std::nullopt) {
        for(auto& each: *blocks) {
            if(each.begin > std::max(fragment->keyword.begin, after) &&
               ranges::equal(each.names, scope)) {
                block = std::move(each);
            }
        }
    }
    for(auto& piece: pieces) {
        if(block) {
            piece.text = std::move(piece.scoped);
        }
        piece.scoped.clear();
    }
    if(block) {
        auto at = before_brace(content, block->close, "\n");
        return {.range = at.range, .before = std::move(at.text), .pieces = std::move(pieces)};
    }
    auto end = static_cast<std::uint32_t>(content.size());
    std::string before = content.empty() || content.ends_with('\n') ? "\n" : "\n\n";
    bool opens = fragment == lexical.modules.end();
    if(opens) {
        before += "module :private;\n\n";
    }
    return {
        .range = {end, end},
        .before = std::move(before),
        .pieces = std::move(pieces),
        .opens_fragment_of = opens ? primary_module(unit) : std::string(),
    };
}

/// The definition of `decl` offered where its module puts what it defines
/// once: the implementation units of a module interface and the private
/// module fragment of a primary one. `moved` is the body taken along and
/// `removal` the focus file's edits taking it away; none for a definition
/// of a declaration.
void define_in_module(CompilationUnit& unit,
                      const clang::FunctionDecl* decl,
                      std::optional<llvm::StringRef> moved,
                      const std::vector<TextReplacement>& removal,
                      std::vector<CodeAction>& out) {
    auto written = definition_range(unit, decl);
    if(!written) {
        return;
    }
    // A definition of a declaration needs complete the classes it takes or
    // holds by value, which the definition its body moves from had: in the
    // private module fragment, past their definitions; in an
    // implementation unit, defined there when this compile has none.
    auto needed =
        moved ? std::optional<const clang::TagDecl*>(nullptr) : last_needed_definition(unit, decl);
    std::vector<std::uint64_t> defines;
    if(!needed) {
        for(const auto* named: completed_types(decl).decls) {
            const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(named);
            if(record && !completing_definition(unit, record)) {
                defines.push_back(unit.get<EntityTable>().entity(decls::normalize(record)));
            }
        }
    }
    std::uint32_t after = 0;
    if(needed && *needed) {
        auto [file, offset] = unit.produced_at((*needed)->getEndLoc());
        if(unit.focus_file().contains(file)) {
            after = offset;
        }
    }
    auto part = module_part(decl);
    auto name = qualifier_at(decl->getDeclContext(), unit.tu()) + function_name(decl);
    auto entity = moved ? 0 : unit.get<EntityTable>().entity(decl);
    auto scope = namespace_scope(decl->getDeclContext());
    std::string tail = moved ? " " + moved->str() : std::string(" {\n}");
    Options options{.spell_deduced = moved.has_value(), .tail = tail};
    auto uses = uses_in(unit, *written, *written);
    add_usings(unit, uses, decl);
    if(moved) {
        auto deduced = deduced_names(decl);
        uses.decls.append(deduced.decls.begin(), deduced.decls.end());
    }
    // Both destinations see what the focus file declares further on.
    if(declared_later(unit, uses, decl->getDeclContext(), decl->getEndLoc())) {
        return;
    }

    // A definition in the private module fragment moves out of it when the
    // purview declares the function.
    const auto* previous = decl->getPreviousDecl();
    bool from_fragment = moved && part == ModulePart::Private && previous &&
                         module_part(previous) == ModulePart::Interface;
    if(part == ModulePart::Interface || from_fragment) {
        auto reads = reads_of(unit, uses, false);
        auto piece = reads ? piece_of(unit, decl, entity, !scope.empty(), options) : std::nullopt;
        if(piece) {
            out.push_back(CodeAction{
                .title = moved ? std::format("Move the body of '{}'", name)
                               : std::format("Define '{}'", name),
                .kind = action_kind::define_out_of_line,
                .edits = removal,
                .index = InsertionRequest{.destination = Destination::ImplementationUnits,
                                          .moves = moved.has_value(),
                                          .module = primary_module(unit),
                                          .container = container_entity(unit, decl),
                                          .scope = scope,
                                          .pieces = {std::move(*piece)},
                                          .reads = std::move(*reads),
                                          .names = used_names(unit, uses),
                                          .complete = moved ? std::vector<std::uint64_t>()
                                                            : completed_entities(unit, decl),
                                          .defines = std::move(defines)},
            });
        }
    }
    // An inline function is defined where it is declared, and a private
    // module fragment is another definition domain ([basic.def.odr]).
    if(in_primary_interface(decl) && needed && expands_alike(unit, *written, {})) {
        if(auto piece = piece_of(unit, decl, entity, !scope.empty(), options)) {
            out.push_back(CodeAction{
                .title = moved ? std::format("Move the body of '{}' to the private module fragment",
                                             name)
                               : std::format("Define '{}' in the private module fragment", name),
                .kind = action_kind::define_out_of_line,
                .edits = removal,
                .index = in_private_fragment(unit, scope, {std::move(*piece)}, after),
            });
        }
    }
}

/// Edits of `file`, a file the compile read other than the focus file,
/// formatted as its style says.
FileEdits edits_of(CompilationUnit& unit, clang::FileID file, std::vector<TextReplacement> edits) {
    auto path = unit.file_path(file);
    return {
        .path = path.str(),
        .hash = unit.file_text(file).hash(),
        .edits = format_edits(path, unit.file_content(file), std::move(edits)),
    };
}

/// The edits moving the body of `decl`, a definition, into the
/// declaration `target` is: the body in place of its `;`, its parameters
/// named as the body names them, `inline` added in a header for a function
/// defined there once; and the definition gone. Nullopt where that cannot
/// be written, or where the body would find other names there or none: it
/// must see each name it uses, from every file reading the declaration's.
std::optional<std::pair<std::vector<TextReplacement>, std::optional<FileEdits>>>
    into_declaration(CompilationUnit& unit,
                     const clang::FunctionDecl* decl,
                     const clang::FunctionDecl* target) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    auto written = definition_range(unit, decl);
    auto body = body_text(unit, decl);
    auto body_start = editable_range(unit, body_begin(unit, decl));
    if(!written || !body || !body_start || adds_to_declarations(decl)) {
        return std::nullopt;
    }
    // The `;` ending the declaration, past its virt-specifiers.
    auto end = target->getSourceRange().getEnd();
    if(end.isMacroID()) {
        return std::nullopt;
    }
    std::optional<clang::Token> semicolon;
    for(auto token = unit.next_token(end); token; token = unit.next_token(token->getLocation())) {
        if(token->is(clang::tok::semi)) {
            semicolon = token;
            break;
        }
        auto spelled = unit.token_spelling(token->getLocation());
        if(!token->is(clang::tok::raw_identifier) ||
           (spelled != "override" && spelled != "final")) {
            break;
        }
    }
    if(!semicolon || semicolon->getLocation().isMacroID()) {
        return std::nullopt;
    }
    auto point = semicolon->getLocation();
    auto [file, at] = unit.written_at(point);
    if(unit.in_library(point) || unit.imported(file) || unit.from_context(file) ||
       in_conditional(unit.lexical(file), at)) {
        return std::nullopt;
    }

    // The body uses the names the definition gives the parameters, its own
    // and its templates'.
    std::vector<Patch> renamed;
    llvm::SmallVector<llvm::StringRef> replaced;
    llvm::SmallVector<llvm::StringRef> introduced;
    llvm::SmallVector<llvm::StringRef> kept;
    auto rename = [&](const clang::NamedDecl* declared, const clang::NamedDecl* defined) {
        auto name = defined->getName();
        if(name.empty() && !declared->getName().empty()) {
            kept.push_back(declared->getName());
        }
        if(name.empty() || declared->getName() == name) {
            return true;
        }
        introduced.push_back(name);
        if(declared->getName().empty()) {
            // An unnamed parameter takes the name after its type, unless a
            // declarator around the name would hold it (`int (*)(int)`).
            const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(declared);
            auto* info = parameter ? parameter->getTypeSourceInfo() : nullptr;
            if(!info) {
                return false;
            }
            for(auto loc = info->getTypeLoc(); loc; loc = loc.getNextTypeLoc()) {
                if(loc.getAs<clang::ParenTypeLoc>() || loc.getAs<clang::FunctionTypeLoc>() ||
                   loc.getAs<clang::ArrayTypeLoc>() || loc.getAs<clang::MemberPointerTypeLoc>()) {
                    return false;
                }
            }
            auto type_end = info->getTypeLoc().getEndLoc();
            auto next = type_end.isFileID() ? unit.next_token(type_end) : std::nullopt;
            if(!next || !next->isOneOf(clang::tok::comma, clang::tok::r_paren, clang::tok::equal) ||
               unit.written_at(type_end).file != file) {
                return false;
            }
            auto offset = unit.written_at(type_end).offset + unit.token_length(type_end);
            renamed.push_back({offset, offset, " " + name.str()});
            return true;
        }
        auto location = declared->getLocation();
        if(!location.isFileID()) {
            return false;
        }
        auto spelled = unit.written_at(location);
        if(spelled.file != file) {
            return false;
        }
        renamed.push_back(
            {spelled.offset, spelled.offset + unit.token_length(location), name.str()});
        replaced.push_back(declared->getName());
        return true;
    };
    auto same_parameters = [](const clang::TemplateParameterList* declared,
                              const clang::TemplateParameterList* defined) {
        return declared && defined && declared->size() == defined->size() &&
               ranges::equal(*declared,
                             *defined,
                             {},
                             &clang::NamedDecl::getName,
                             &clang::NamedDecl::getName);
    };
    if(target->getNumParams() != decl->getNumParams()) {
        return std::nullopt;
    }
    // A parameter the definition declares `const` where the declaration does
    // not, or the other way round, is another object for the body.
    for(auto [declared, defined]: views::zip(target->parameters(), decl->parameters())) {
        if(!unit.context().hasSameType(declared->getType(), defined->getType()) ||
           !rename(declared, defined)) {
            return std::nullopt;
        }
    }
    // A name the declaration uses elsewhere, `decltype(x)` in a trailing
    // return type or a later parameter's type, would lose what it names,
    // and one it uses already, in a default argument, would name the
    // parameter instead.
    if(!introduced.empty()) {
        auto begin = unit.produced_at(written_declaration(target)->getBeginLoc());
        if(begin.file != file) {
            return std::nullopt;
        }
        // The names it spells, and those the macros it expands spell.
        auto target_content = unit.file_content(file);
        auto& preprocessor = unit.sema().getPreprocessor();
        llvm::StringMap<std::uint32_t> spelled;
        llvm::SmallPtrSet<const clang::MacroInfo*, 4> followed;
        auto spell = [&](this auto& self,
                         const clang::IdentifierInfo* identifier,
                         clang::SourceLocation where) -> void {
            spelled[identifier->getName()] += 1;
            const auto* macro =
                identifier->hadMacroDefinition()
                    ? preprocessor.getMacroDefinitionAtLoc(identifier, where).getMacroInfo()
                    : nullptr;
            if(!macro || !followed.insert(macro).second) {
                return;
            }
            for(const auto& token: macro->tokens()) {
                if(const auto* inner = token.getIdentifierInfo()) {
                    self(inner, where);
                }
            }
        };
        for(const auto& token: unit.lexical(file).code_from(begin.offset)) {
            if(token.range.begin >= at) {
                break;
            }
            if(token.is_identifier()) {
                spell(preprocessor.getIdentifierInfo(token.text(target_content)),
                      unit.create_location(file, token.range.begin));
            }
        }
        if(ranges::any_of(replaced,
                          [&](llvm::StringRef name) { return spelled.lookup(name) > 1; }) ||
           ranges::any_of(introduced,
                          [&](llvm::StringRef name) { return spelled.contains(name); })) {
            return std::nullopt;
        }
    }
    llvm::SmallVector<const clang::TemplateParameterList*> classes;
    for(const auto* context = target->getDeclContext(); context; context = context->getParent()) {
        if(auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(context)) {
            if(auto* params = record->getDescribedTemplateParams()) {
                classes.insert(classes.begin(), params);
            }
        }
    }
    if(classes.size() != decl->getTemplateParameterLists().size()) {
        return std::nullopt;
    }
    for(auto [index, params]: views::enumerate(classes)) {
        if(!same_parameters(params,
                            decl->getTemplateParameterLists()[static_cast<std::size_t>(index)])) {
            return std::nullopt;
        }
    }
    auto* declared_template = target->getDescribedFunctionTemplate();
    auto* defined_template = decl->getDescribedFunctionTemplate();
    if((declared_template || defined_template) &&
       !same_parameters(declared_template ? declared_template->getTemplateParameters() : nullptr,
                        defined_template ? defined_template->getTemplateParameters() : nullptr)) {
        return std::nullopt;
    }

    // The names the body uses, and what lookup there may find through the
    // using-declarations written before it.
    LocalSourceRange moved_range{body_start->begin, written->end};
    auto uses = uses_in(unit, moved_range, *written);

    // A name the declaration keeps for a parameter the definition leaves
    // unnamed would be what the body finds by it, spelled there or by a
    // macro it expands, or would be declared again there.
    for(const auto& token: focus.lexical().code_from(moved_range.begin)) {
        if(token.range.begin >= moved_range.end) {
            break;
        }
        if(token.is_identifier() && ranges::contains(kept, token.text(content))) {
            return std::nullopt;
        }
    }
    struct Finder : clang::RecursiveASTVisitor<Finder> {
        bool VisitNamedDecl(clang::NamedDecl* declared) {
            names.push_back(declared);
            return true;
        }

        llvm::SmallVector<const clang::NamedDecl*, 4> names;
    };

    Finder locals;
    locals.TraverseStmt(decl->getBody());
    auto kept_name = [&](const clang::NamedDecl* named) {
        return named->getDeclName().isIdentifier() && ranges::contains(kept, named->getName());
    };
    if(ranges::any_of(uses.decls, kept_name) || ranges::any_of(locals.names, kept_name)) {
        return std::nullopt;
    }

    add_usings(unit, uses, decl);
    auto completed = completed_types(decl);
    uses.decls.append(completed.decls.begin(), completed.decls.end());
    auto defaults = default_arguments(decl);
    uses.decls.append(defaults.decls.begin(), defaults.decls.end());
    if(!seen_at(unit,
                uses,
                point,
                llvm::dyn_cast<clang::CXXRecordDecl>(target->getDeclContext())) ||
       !expands_alike(unit, moved_range, point)) {
        return std::nullopt;
    }
    // Every file including a header has its own copy of what has internal
    // linkage there: a body moved there odr-using one, as a call, a write
    // or an address does but reading a constant's value does not, would
    // use another copy in each file.
    auto path = unit.file_path(file);
    if(is_header_path(path)) {
        struct Finder : clang::RecursiveASTVisitor<Finder> {
            bool VisitDeclRefExpr(clang::DeclRefExpr* ref) {
                copied |= ref->getDecl()->getFormalLinkage() == clang::Linkage::Internal &&
                          ref->isNonOdrUse() == clang::NOUR_None;
                return true;
            }

            bool copied = false;
        };

        Finder finder;
        finder.TraverseDecl(const_cast<clang::FunctionDecl*>(decl));
        if(finder.copied) {
            return std::nullopt;
        }
    }
    std::vector<TextReplacement> edits;
    for(auto& patch: renamed) {
        edits.push_back({
            {patch.begin, patch.end},
            std::move(patch.text)
        });
    }
    // A function a header defines out of its class is inline. Its
    // declaration says so, as the definition goes, unless every TU defines
    // the function anyway.
    if(is_header_path(path) && !llvm::isa<clang::CXXMethodDecl>(target) &&
       !target->isInlineSpecified() && !target->isTemplated() && !target->isConstexpr() &&
       target->isExternallyVisible()) {
        auto inlined = Transform(unit,
                                 target,
                                 target->getLexicalDeclContext(),
                                 {.mark_inline = true, .keep_defaults = true})
                           .edits_in_place();
        if(!inlined) {
            return std::nullopt;
        }
        edits.append_range(std::move(inlined->second));
    }
    auto target_indent = line_indent(unit.file_content(file), at);
    std::string moved = " ";
    bool first = true;
    for(llvm::StringRef line: llvm::split(*body, '\n')) {
        if(!first) {
            moved += '\n';
            line.consume_front(line_indent(content, written->begin));
            if(!line.empty()) {
                moved += target_indent;
            }
        }
        first = false;
        moved += line;
    }
    edits.push_back({
        {at, at + 1},
        std::move(moved)
    });
    std::vector<TextReplacement> removal{
        {whole_lines(content, *written), ""}
    };
    if(focus.contains(file)) {
        removal.append_range(std::move(edits));
        return std::pair(std::move(removal), std::nullopt);
    }
    return std::pair(std::move(removal), edits_of(unit, file, std::move(edits)));
}

/// The definition of a class a class declares without defining it: the
/// one every file needs complete, out of line in this file, in its host
/// source or where its module defines what it declares.
void define_class(const Context& ctx,
                  const clang::CXXRecordDecl* record,
                  std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    const auto* outer = llvm::dyn_cast<clang::CXXRecordDecl>(record->getDeclContext());
    if(!outer || record->getDefinition() || record->isTemplated() || record->isImplicit() ||
       record->isInvalidDecl() || record->getName().empty() ||
       record->getFriendObjectKind() != clang::Decl::FOK_None ||
       !editable_range(unit, record->getSourceRange())) {
        return;
    }
    for(const auto* context = record->getDeclContext(); !at_file_scope(context);
        context = context->getParent()) {
        auto* enclosing = llvm::dyn_cast<clang::CXXRecordDecl>(context);
        if(!enclosing || enclosing->isLocalClass() || enclosing->getName().empty()) {
            return;
        }
    }
    auto entity = unit.get<EntityTable>().entity(record);
    auto container = unit.get<EntityTable>().entity(outermost_record(outer));
    auto scope = namespace_scope(record->getDeclContext());
    auto text = [&](const clang::DeclContext* from) {
        return std::format("{} {}{} {{\n}};\n",
                           record->getKindName(),
                           qualifier_at(record->getDeclContext(), from),
                           record->getName());
    };
    DefinitionPiece piece{.entity = entity, .text = text(unit.tu())};
    if(!scope.empty()) {
        piece.scoped = text(enclosing_namespace(record->getDeclContext()));
    }
    auto name = qualifier_at(record->getDeclContext(), unit.tu()) + record->getName().str();

    if(auto placement = placement_after(unit, file_scope_anchor(outer));
       placement && placement->from->getRedeclContext()->Encloses(record->getDeclContext())) {
        out.push_back(CodeAction{
            .title = std::format("Define '{}' out of line",
                                 qualifier_at(record->getDeclContext(), placement->from) +
                                     record->getName().str()),
            .kind = action_kind::define_out_of_line,
            .index = at_placement(*placement, {{entity, text(placement->from)}}
               ),
        });
    }
    auto part = module_part(record);
    // Another file names a class only with linkage beyond this one, and
    // from file scope.
    bool shared = record->isExternallyVisible() && defines_from(record, unit.tu());
    if(ctx.focus_is_header && part == ModulePart::None && shared) {
        out.push_back(CodeAction{
            .title = std::format("Define '{}'", name),
            .kind = action_kind::define_out_of_line,
            .index = InsertionRequest{.destination = Destination::Host,
                                      .container = container,
                                      .scope = scope,
                                      .pieces = {piece}},
        });
    }
    if(part == ModulePart::Interface && shared) {
        out.push_back(CodeAction{
            .title = std::format("Define '{}'", name),
            .kind = action_kind::define_out_of_line,
            .index = InsertionRequest{.destination = Destination::ImplementationUnits,
                                      .module = primary_module(unit),
                                      .container = container,
                                      .scope = scope,
                                      .pieces = {piece}},
        });
    }
    if(in_primary_interface(record) && defines_from(record, unit.tu())) {
        out.push_back(CodeAction{
            .title = std::format("Define '{}' in the private module fragment", name),
            .kind = action_kind::define_out_of_line,
            .index = in_private_fragment(unit, scope, {piece}),
        });
    }
}

/// The definition a declaration lacks: in the class, out of line in this
/// file, in its host source, where its module defines what it declares.
void define_declared(const Context& ctx,
                     const clang::FunctionDecl* decl,
                     std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto entity = unit.get<EntityTable>().entity(decl);
    auto name = function_name(decl);
    auto qualified = [&](const clang::DeclContext* from) {
        return qualifier_at(decl->getDeclContext(), from) + name;
    };
    auto needed = last_needed_definition(unit, decl);
    bool header_once = ctx.focus_is_header && defined_once(decl);

    // A body written in the class is compiled at the end of the outermost
    // class, where the types it needs must be complete.
    auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(decl);
    if(method && needed &&
       (!*needed ||
        !unit.before(outermost_record(method->getParent())->getEndLoc(), (*needed)->getEndLoc()))) {
        auto written = written_declaration(decl)->getSourceRange();
        if(auto semicolon = editable_range(unit, written) ? semicolon_after(unit, written.getEnd())
                                                          : std::nullopt) {
            out.push_back(CodeAction{
                .title = std::format("Define '{}' inline", name),
                .kind = action_kind::define_inline,
                .index = DefineRequest{.range = {*semicolon, *semicolon + 1},
                                       .before = " ",
                                       .pieces = {{entity, "{}"}}},
            });
        }
    }

    if(!qualifiable(decl)) {
        return;
    }
    auto placement = needed ? placement_of(unit, decl) : std::nullopt;
    if(placement && *needed) {
        placement = placement_past(unit, *placement, *needed, decl);
    }
    if(placement) {
        if(auto text = definition_text(unit, decl, placement->from, {.mark_inline = header_once})) {
            out.push_back(CodeAction{
                .title = std::format("Define '{}' out of line", qualified(placement->from)),
                .kind = action_kind::define_out_of_line,
                .index = at_placement(*placement, {{entity, std::move(*text)}}
                   ),
            });
        }
    }
    auto scope = namespace_scope(decl->getDeclContext());
    if(header_once && module_part(decl) == ModulePart::None) {
        if(auto piece = piece_of(unit, decl, entity, !scope.empty(), {})) {
            out.push_back(CodeAction{
                .title = std::format("Define '{}'", qualified(unit.tu())),
                .kind = action_kind::define_out_of_line,
                .index = InsertionRequest{.destination = Destination::Host,
                                          .container = container_entity(unit, decl),
                                          .scope = scope,
                                          .pieces = {std::move(*piece)},
                                          .complete = completed_entities(unit, decl)},
            });
        }
    }
    if(defined_once(decl)) {
        define_in_module(unit, decl, std::nullopt, {}, out);
    }
}

/// The body of a definition moved: into the declaration it defines, or out
/// to where the function is defined once — its host source, its module's
/// implementation units or private module fragment — the declaration
/// staying.
void move_body(const Context& ctx, const clang::FunctionDecl* decl, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto name = qualifier_at(decl->getDeclContext(), unit.tu()) + function_name(decl);
    const auto* target = decl->getCanonicalDecl();
    // The body joins a declaration ordinary lookup finds, which declares
    // the function in its class or namespace.
    if(target != decl && !target->isPureVirtual() && !shares_declaration(target) &&
       target->getFriendObjectKind() == clang::Decl::FOK_None &&
       !target->getLexicalDeclContext()->isFunctionOrMethod()) {
        if(auto moved = into_declaration(unit, decl, target)) {
            CodeAction action{
                .title = std::format("Move the body of '{}' to its declaration", name),
                .kind = action_kind::define_inline,
                .edits = std::move(moved->first),
            };
            if(moved->second) {
                action.elsewhere.push_back(std::move(*moved->second));
            }
            out.push_back(std::move(action));
        }
    }

    if(!defined_once(decl)) {
        return;
    }
    auto written = definition_range(unit, decl);
    auto removal = written ? body_removal(unit, decl) : std::nullopt;
    auto body = removal ? body_text(unit, decl) : std::nullopt;
    if(!body) {
        return;
    }
    if(ctx.focus_is_header && module_part(decl) == ModulePart::None) {
        auto scope = namespace_scope(decl->getDeclContext());
        std::string tail = " " + body->str();
        auto uses = uses_in(unit, *written, *written);
        auto deduced = deduced_names(decl);
        uses.decls.append(deduced.decls.begin(), deduced.decls.end());
        auto piece =
            expands_alike(unit, *written, {}) &&
                    !declared_later(unit, uses, decl->getDeclContext(), decl->getEndLoc())
                ? piece_of(unit, decl, 0, !scope.empty(), {.spell_deduced = true, .tail = tail})
                : std::nullopt;
        if(piece) {
            out.push_back(CodeAction{
                .title = std::format("Move the body of '{}'", name),
                .kind = action_kind::define_out_of_line,
                .edits = *removal,
                .index = InsertionRequest{.destination = Destination::Host,
                                          .moves = true,
                                          .container = container_entity(unit, decl),
                                          .scope = scope,
                                          .pieces = {std::move(*piece)},
                                          .names = used_names(unit, uses)},
            });
        }
    }
    define_in_module(unit, decl, body, *removal, out);
}

/// The text declaring the function `decl` defines, spelled for `from`:
/// its head with its default arguments, a deduced return type spelled as
/// the type deduced, ended by `;`; and the edits of the definition taking
/// those arguments away and spelling the type as the declaration does.
std::optional<std::pair<std::string, std::vector<TextReplacement>>>
    declaration_of(CompilationUnit& unit,
                   const clang::FunctionDecl* decl,
                   const clang::DeclContext* from) {
    auto text = definition_text(unit,
                                decl,
                                from,
                                {.spell_deduced = true, .keep_defaults = true, .tail = ";"});
    auto edits = Transform(unit, decl, decl->getLexicalDeclContext(), {.spell_deduced = true})
                     .edits_in_place();
    auto written = definition_range(unit, decl);
    auto head = editable_range(unit, written_declaration(decl)->getBeginLoc());
    if(!text || !edits || !written || !head) {
        return std::nullopt;
    }
    // The attributes leading the definition lead the declaration too, which
    // is the first: `[[noreturn]]` must be there. A comment after them stays
    // with the definition.
    const auto& lexical = unit.focus_file().lexical();
    if(auto last = code_before(lexical.tokens, lexical.token_at(head->begin));
       last && lexical.tokens[*last].range.end > written->begin) {
        auto attributes =
            unit.focus_file().content().slice(written->begin, lexical.tokens[*last].range.end);
        *text = attributes.str() + " " + *text;
    }
    return std::pair(std::move(*text), std::move(edits->second));
}

/// Whether the compiler reports `decl`, an out-of-line member definition,
/// as declared nowhere in its class.
bool undeclared_member(CompilationUnit& unit, const clang::FunctionDecl* decl) {
    auto name = editable_range(unit, decl->getLocation());
    auto focus = unit.focus_file();
    return name && ranges::any_of(unit.diagnostics(), [&](const Diagnostic& diagnostic) {
               return focus.contains(diagnostic.fid) && diagnostic.range.valid() &&
                      diagnostic.id.value == clang::diag::err_member_decl_does_not_match &&
                      diagnostic.range.intersects(*name);
           });
}

/// A member a definition defines, declared in its class, public or private.
void declare_member(const Context& ctx,
                    const clang::FunctionDecl* decl,
                    std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(decl->getDeclContext());
    record = record ? record->getDefinition() : nullptr;
    if(!record || !decl->getTemplateParameterLists().empty() || decl->isTemplated() ||
       decl->getFriendObjectKind() != clang::Decl::FOK_None || !decl->getFunctionTypeLoc()) {
        return;
    }
    auto declared = declaration_of(unit, decl, record);
    auto written = definition_range(unit, decl);
    auto brace = record->getBraceRange().getEnd();
    if(!declared || !written || brace.isInvalid() || brace.isMacroID() || unit.in_library(brace) ||
       unit.imported(unit.written_at(brace).file)) {
        return;
    }
    auto head_end = editable_range(unit, body_begin(unit, decl));
    if(!head_end) {
        return;
    }
    LocalSourceRange head{written->begin, head_end->begin};
    auto uses = uses_in(unit, head, *written);
    add_usings(unit, uses, decl);
    auto completed = default_argument_types(decl);
    uses.decls.append(completed.decls.begin(), completed.decls.end());
    if(!seen_at(unit, uses, brace) || !expands_alike(unit, head, brace)) {
        return;
    }
    auto line = llvm::StringRef(declared->first).rtrim('\n').str();
    for(auto access: {clang::AS_public, clang::AS_private}) {
        auto insertion = insert_members(unit,
                                        record,
                                        {
                                            {access, line}
        });
        if(!insertion) {
            return;
        }
        CodeAction action{
            .title = std::format("Declare {} '{}' in '{}'",
                                 clang::getAccessSpelling(access),
                                 function_name(decl),
                                 record->getName()),
            .kind = protocol::CodeActionKind::QuickFix,
            .edits = declared->second,
        };
        if(insertion->first == unit.focus_file().file()) {
            action.edits.push_back(std::move(insertion->second));
        } else {
            action.elsewhere.push_back(
                edits_of(unit, insertion->first, {std::move(insertion->second)}));
        }
        out.push_back(std::move(action));
    }
}

/// A function an implementation unit defines, declared in an interface of
/// its module, exported: what its other units and its importers call.
void declare_in_interface(const Context& ctx,
                          const clang::FunctionDecl* decl,
                          std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    if(module_part(decl) != ModulePart::Implementation ||
       !llvm::hasSingleElement(decl->redecls()) || !defined_once(decl) || decl->isMain() ||
       decl->isExternC() || llvm::isa<clang::CXXMethodDecl>(decl) || decl->getQualifierLoc() ||
       !at_file_scope(decl->getLexicalDeclContext()) || !movable(decl)) {
        return;
    }
    auto scope = namespace_scope(decl->getDeclContext());
    if(scope.empty() && enclosing_namespace(decl->getDeclContext())) {
        return;
    }
    auto declared = declaration_of(unit, decl, decl->getDeclContext());
    auto written = definition_range(unit, decl);
    auto head_end = editable_range(unit, body_begin(unit, decl));
    if(!declared || !written || !head_end) {
        return;
    }
    auto uses = uses_in(unit, {written->begin, head_end->begin}, *written);
    add_usings(unit, uses, decl);
    auto deduced = deduced_names(decl);
    uses.decls.append(deduced.decls.begin(), deduced.decls.end());
    auto completed = default_argument_types(decl);
    uses.decls.append(completed.decls.begin(), completed.decls.end());
    auto reads = reads_of(unit, uses, true);
    if(!reads) {
        return;
    }
    // The declaration goes past what each name it uses needs in the file
    // it goes to: one of its declarations, and the definitions a use needs
    // (requirements), where the user sees them.
    llvm::StringMap<std::uint32_t> past;
    auto elsewhere = [&](const clang::Decl* each) -> std::optional<FileOffset> {
        if(each->getEndLoc().isInvalid()) {
            return std::nullopt;
        }
        auto at = unit.produced_at(each->getEndLoc());
        if(unit.is_builtin_file(at.file) || unit.focus_file().contains(at.file)) {
            return std::nullopt;
        }
        return at;
    };
    auto pass = [&](FileOffset at) {
        auto& offset = past[unit.file_path(at.file)];
        offset = std::max(offset, at.offset);
    };
    for(const auto* used: uses.decls) {
        auto needed = requirements(unit.context(), used);
        llvm::DenseMap<clang::FileID, std::uint32_t> first;
        for(const auto* redecl: needed.front()->redecls()) {
            if(auto at = elsewhere(redecl)) {
                auto it = first.try_emplace(at->file, at->offset).first;
                it->second = std::min(it->second, at->offset);
            }
        }
        for(const auto& [file, offset]: first) {
            pass({file, offset});
        }
        for(const auto* required: views::drop(needed, 1)) {
            if(auto at = elsewhere(required)) {
                pass(*at);
            }
        }
    }
    std::vector<PathOffset> after;
    for(const auto& entry: past) {
        after.push_back({.path = entry.getKey().str(), .offset = entry.getValue()});
    }
    auto text = scope.empty() ? "export " + declared->first
                              : std::format("namespace {} {{\nexport {}}}\n",
                                            llvm::join(scope, "::"),
                                            declared->first);
    out.push_back(CodeAction{
        .title = std::format("Declare '{}'",
                             qualifier_at(decl->getDeclContext(), unit.tu()) + function_name(decl)),
        .kind = action_kind::declare,
        .edits = std::move(declared->second),
        .index = InsertionRequest{.destination = Destination::InterfaceUnits,
                                  .module = primary_module(unit),
                                  .scope = scope,
                                  .pieces = {{.text = std::move(text),
                                              .scoped = std::move(declared->first)}},
                                  .reads = std::move(*reads),
                                  .names = used_names(unit, uses),
                                  .after = std::move(after)},
    });
}

}  // namespace

void define(const Context& ctx, std::vector<CodeAction>& out) {
    if(const auto* record = ctx.node.get<clang::CXXRecordDecl>()) {
        define_class(ctx, record, out);
        return;
    }
    const auto* decl = ctx.node.get<clang::FunctionDecl>();
    if(!decl) {
        return;
    }
    if(definable(decl)) {
        define_declared(ctx, decl, out);
    } else if(movable(decl) && !in_body(ctx, decl)) {
        move_body(ctx, decl, out);
    }
}

void declare(const Context& ctx, std::vector<CodeAction>& out) {
    const auto* decl = ctx.node.get<clang::FunctionDecl>();
    if(!decl || !decl->doesThisDeclarationHaveABody() || decl->isLateTemplateParsed() ||
       in_body(ctx, decl)) {
        return;
    }
    if(decl->isInvalidDecl()) {
        if(decl->isOutOfLine() && undeclared_member(ctx.unit, decl)) {
            declare_member(ctx, decl, out);
        }
        return;
    }
    declare_in_interface(ctx, decl, out);
}

void define_missing(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    const auto* record = ctx.node.get<clang::CXXRecordDecl>();
    if(!record) {
        const auto* method = ctx.node.get<clang::CXXMethodDecl>();
        if(!method || !method->isThisDeclarationADefinition() || !method->isOutOfLine() ||
           !at_file_scope(method->getLexicalDeclContext())) {
            return;
        }
        record = method->getParent();
    }
    record = record->getDefinition();
    if(!record || record->isLocalClass() || record->getName().empty()) {
        return;
    }

    // The host source takes the missing members defined once; this file
    // those whose types are complete somewhere in it, all past the last of
    // those types.
    std::vector<const clang::FunctionDecl*> missing;
    std::vector<const clang::FunctionDecl*> placed;
    auto placement = member_placement(unit, record);
    for(const auto* member: record->decls()) {
        const auto* function = member->getAsFunction();
        if(!function || !definable(function) || !qualifiable(function)) {
            continue;
        }
        missing.push_back(function);
        auto needed = last_needed_definition(unit, function);
        if(!placement || !needed) {
            continue;
        }
        if(*needed) {
            auto moved = placement_past(unit, *placement, *needed, function);
            if(!moved) {
                continue;
            }
            placement = moved;
        }
        placed.push_back(function);
    }

    auto title = std::format("Define missing members of '{}'", record->getName());
    if(placement) {
        std::vector<DefinitionPiece> same_file;
        for(const auto* function: placed) {
            bool header_once = ctx.focus_is_header && defined_once(function);
            if(auto text =
                   definition_text(unit, function, placement->from, {.mark_inline = header_once})) {
                same_file.push_back({unit.get<EntityTable>().entity(function), std::move(*text)});
            }
        }
        if(!same_file.empty()) {
            out.push_back(CodeAction{
                .title = title,
                .kind = action_kind::define_missing,
                .index = at_placement(*placement, std::move(same_file)),
            });
        }
    }
    if(ctx.focus_is_header) {
        auto scope = namespace_scope(record->getDeclContext());
        std::vector<DefinitionPiece> host;
        std::vector<std::uint64_t> complete;
        for(const auto* function: missing) {
            if(!defined_once(function)) {
                continue;
            }
            if(auto piece = piece_of(unit,
                                     function,
                                     unit.get<EntityTable>().entity(function),
                                     !scope.empty(),
                                     {})) {
                host.push_back(std::move(*piece));
                complete.append_range(completed_entities(unit, function));
            }
        }
        if(!host.empty()) {
            out.push_back(CodeAction{
                .title = title,
                .kind = action_kind::define_missing,
                .index = InsertionRequest{.destination = Destination::Host,
                                          .container = unit.get<EntityTable>().entity(
                                              outermost_record(record)),
                                          .scope = std::move(scope),
                                          .pieces = std::move(host),
                                          .complete = std::move(complete)},
            });
        }
    }
}

}  // namespace clice::feature::action
