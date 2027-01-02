module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :feature.code_completion.cursor;
import :feature.code_completion.macro_body;
import :feature.code_completion.reply;
import :feature.code_completion.typed_names;
import :feature.code_completion.whole_buffer;
import :feature.code_completion;
import :feature.documentation;
import :semantic.decls;
import :semantic.identity;
import :semantic.template_resolver;
import :support.json;
import :support.logging;
import :syntax.lexer;
import :syntax.lexical_scan;
import :syntax.source_text;
import :vfs.file_system;

namespace clice::feature {

namespace {

/// Make `entry`, one overload of a name, stand for all `count` of them: a
/// call it inserts takes its parentheses, with the cursor between them for a
/// client taking snippets, in place of its own arguments.
void bundle(Item& entry, std::size_t count, bool snippets) {
    auto& item = entry.item;
    item.label_details = bundle_details(count);
    if(!snippets) {
        return;
    }
    llvm::StringRef prefix = entry.dot_to_arrow && !item.additional_text_edits ? "->" : "";
    auto& new_text = edit_text(*item.text_edit);
    llvm::StringRef text = new_text;
    if(text.consume_front(prefix) && text.starts_with(item.label + "(")) {
        new_text = prefix.str() + escape_snippet(item.label) + "($0)";
        item.insert_text_format = protocol::InsertTextFormat::Snippet;
    }
}

/// Merge `from` into `into`, one overload or instantiation of the same name:
/// the result stays deprecated only when every merged item is, and the higher
/// ranked one (non-deprecated on a tie) supplies its rank and documentation.
void merge_item(Item& into, Item& from) {
    if(!from.item.tags) {
        into.item.tags.reset();
    }
    if(*from.item.sort_text < *into.item.sort_text ||
       (*from.item.sort_text == *into.item.sort_text && into.best_deprecated &&
        !from.best_deprecated)) {
        into.item.sort_text = std::move(from.item.sort_text);
        into.documented = from.documented;
        into.best_deprecated = from.best_deprecated;
    }
}

/// The function template `context` is in, through the lambdas and local
/// classes inside it.
const clang::FunctionDecl* enclosing_template(const clang::DeclContext* context) {
    for(; context; context = context->getParent()) {
        if(auto* function = llvm::dyn_cast<clang::FunctionDecl>(context);
           function && function->getDescribedFunctionTemplate()) {
            return function;
        }
    }
    return nullptr;
}

/// What `->` reaches on the object after a `.` (Builder::complete_members).
struct Arrow {
    clang::CXXRecordDecl* record = nullptr;

    clang::QualType object;

    /// The access operator written: the `.` the fix writes `->` over.
    clang::SourceLocation op;
};

/// The class Sema's own heuristics list the members of after `base`, as its
/// CodeCompleteMemberReferenceExpr approximates the type of a dependent one.
const clang::TagDecl* heuristic_class(clang::ASTContext& ast,
                                      const clang::Expr* base,
                                      bool is_arrow) {
    clang::HeuristicResolver heuristics(ast);
    auto type = heuristics.resolveExprToType(base);
    if(!type.isNull()) {
        type = heuristics.simplifyType(type.getNonReferenceType(), base, false);
    }
    if(type.isNull()) {
        return nullptr;
    }
    type = type.getNonReferenceType();
    if(is_arrow) {
        if(auto pointee = heuristics.getPointeeType(type); !pointee.isNull()) {
            type = pointee;
        }
    }
    return heuristics.resolveTypeToTagDecl(type);
}

/// The array field of an aggregate with no bases and a single array field
/// (such as `std::array`), whose braces a braced initializer may elide.
const clang::ArrayType* single_array_field(clang::Sema& sema,
                                           clang::SourceLocation loc,
                                           clang::QualType type) {
    if(type->isDependentType()) {
        return nullptr;
    }
    auto* record = type->getAsRecordDecl();
    if(!record || record->isUnion() || !sema.isCompleteType(loc, type)) {
        return nullptr;
    }
    record = record->getDefinition();
    if(!record || record->isInvalidDecl()) {
        return nullptr;
    }
    if(auto* cxx = llvm::dyn_cast<clang::CXXRecordDecl>(record);
       cxx && (!cxx->isAggregate() || cxx->getNumBases() != 0)) {
        return nullptr;
    }
    auto fields = record->fields();
    auto it = fields.begin();
    if(it == fields.end() || std::next(it) != fields.end()) {
        return nullptr;
    }
    return sema.getASTContext().getAsArrayType(it->getType());
}

bool has_field(const clang::RecordDecl& record, const clang::IdentifierInfo* name) {
    for(const auto* member: record.lookup(name)) {
        if(llvm::isa<clang::FieldDecl, clang::IndirectFieldDecl>(member)) {
            return true;
        }
    }
    return false;
}

/// The element type of a class's unambiguous public `std::initializer_list`
/// constructor when every element written so far converts to it.
clang::QualType initializer_list_element(clang::Sema& sema,
                                         clang::SourceLocation loc,
                                         clang::QualType type,
                                         llvm::ArrayRef<clang::Expr*> written) {
    if(type->isDependentType()) {
        return {};
    }
    auto* record = type->getAsCXXRecordDecl();
    if(!record || !sema.isCompleteType(loc, type)) {
        return {};
    }
    record = record->getDefinition();
    if(!record || record->isInvalidDecl() || record->isAggregate()) {
        return {};
    }
    clang::QualType found;
    auto& ast = sema.getASTContext();
    for(auto* decl: sema.LookupConstructors(record)) {
        auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(decl->getUnderlyingDecl());
        if(!ctor || ctor->isDeleted() || decl->getAccess() != clang::AS_public ||
           !sema.isInitListConstructor(ctor)) {
            continue;
        }
        if(ctor->getTrailingRequiresClause()) {
            clang::Sema::SFINAETrap trap(sema, /*AccessCheckingSFINAE=*/true);
            clang::ConstraintSatisfaction satisfaction;
            if(sema.CheckFunctionConstraints(ctor,
                                             satisfaction,
                                             loc,
                                             /*ForOverloadResolution=*/true) ||
               trap.hasErrorOccurred() || !satisfaction.IsSatisfied) {
                continue;
            }
        }
        clang::QualType element;
        [[maybe_unused]] bool matched =
            sema.isStdInitializerList(ctor->getParamDecl(0)->getType().getNonReferenceType(),
                                      &element);
        assert(matched);
        if(found.isNull()) {
            found = element;
        } else if(!ast.hasSameUnqualifiedType(found, element)) {
            return {};
        }
    }
    if(found.isNull()) {
        return {};
    }
    for(const clang::Expr* arg: written) {
        if(arg->isTypeDependent() || arg->containsErrors() || arg->hasPlaceholderType()) {
            continue;
        }
        if(const auto* init = llvm::dyn_cast<clang::InitListExpr>(arg)) {
            if(init->getNumInits() == 0) {
                continue;
            }
            if(auto* target = found->getAsRecordDecl()) {
                if(sema.isCompleteType(loc, found)) {
                    target = target->getDefinition();
                    for(auto* item: init->inits()) {
                        if(auto* desig = llvm::dyn_cast<clang::DesignatedInitExpr>(item);
                           desig && desig->getDesignator(0)->isFieldDesignator() &&
                           !has_field(*target, desig->getDesignator(0)->getFieldName())) {
                            return {};
                        }
                    }
                }
                continue;
            }
            if(found->isArrayType()) {
                continue;
            }
            if(init->getNumInits() > 1 ||
               llvm::isa<clang::DesignatedInitExpr, clang::InitListExpr>(init->getInit(0))) {
                return {};
            }
            arg = init->getInit(0);
            if(arg->isTypeDependent() || arg->containsErrors() || arg->hasPlaceholderType()) {
                continue;
            }
        }
        if(found->isPointerType() &&
           arg->isNullPointerConstant(ast, clang::Expr::NPC_ValueDependentIsNull)) {
            continue;
        }
        clang::Sema::SFINAETrap trap(sema, /*AccessCheckingSFINAE=*/true);
        auto* probe = new (ast) clang::OpaqueValueExpr(loc, arg->getType(), arg->getValueKind());
        auto converted =
            sema.PerformImplicitConversion(probe, found, clang::AssignmentAction::Initializing);
        if(converted.isInvalid() || trap.hasErrorOccurred()) {
            return {};
        }
    }
    return found;
}

/// Each of Sema's completions comes to the hook first (CodeCompletionHook),
/// which resolves what Sema's own heuristics would get wrong and has Sema
/// complete that instead; Sema's replies come to the consumer.
class Builder final : public clang::CodeCompleteConsumer, public clang::CodeCompletionHook {
public:
    /// Sema reports macro candidates and statement keywords only on
    /// request: `if`, `for` and the like exist only as code patterns. The
    /// members the other access operator reaches come as candidates
    /// carrying the fix that writes it.
    static clang::CodeCompleteOptions sema_options(const CodeCompletionOptions& options) {
        clang::CodeCompleteOptions sema;
        sema.IncludeMacros = 1;
        sema.IncludeCodePatterns = 1;
        sema.IncludeFixIts = options.dot_to_arrow;
        return sema;
    }

    Builder(Completing completing,
            std::vector<Item>& output,
            WholeBuffer* whole_buffer,
            bool allow_typed_names,
            bool* completed = nullptr) :
        clang::CodeCompleteConsumer(sema_options(completing.options)),
        completing(std::move(completing)), output(output), whole_buffer(whole_buffer),
        allow_typed_names(allow_typed_names), completed(completed) {}

    clang::CodeCompletionHook* getHook() final {
        return sema_only ? nullptr : this;
    }

    clang::CodeCompletionAllocator& getAllocator() final {
        // Sema asks first thing in a completion, before it reads any name.
        // A nested run completes in the whole buffer's compile, whose files
        // it reads whole.
        if(allow_typed_names && !typed_names_open) {
            typed_names_open = true;
            if(auto typed = Prefix::from(completing.text, completing.offset).spelling;
               !typed.empty()) {
                typed_names = TypedNames::open(completing.unit.sema(), typed);
            }
        }
        return completing.info.getAllocator();
    }

    clang::CodeCompletionTUInfo& getCodeCompletionTUInfo() final {
        return completing.info;
    }

    void ProcessCodeCompleteResults(clang::Sema& sema,
                                    clang::CodeCompletionContext context,
                                    clang::CodeCompletionResult* candidates,
                                    unsigned candidate_count) final {
        // In a conditional block the build turns off, clang lexes raw and
        // offers the names of whatever scope the parser stood in when its
        // lookahead reached the block: the scope a preamble's PCH leaves
        // differs from the one a whole parse does.
        if(auto* lexer = sema.getPreprocessor().getCurrentFileLexer();
           lexer && lexer->isLexingRawMode()) {
            return;
        }
        if(completed) {
            *completed = true;
        }
        if(completing.macro && completing.macro->stringizing) {
            if(auto reply = Reply::open(completing, context)) {
                reply->add_macro_params();
                output = reply->finish();
            }
            return;
        }
        candidates_offered = candidate_count != 0;
        completing.more_names = typed_names && typed_names->more();
        if(candidate_count == 0 && completing.names.candidates.empty() &&
           !(completing.macro && completing.macro->function_like)) {
            return;
        }
        auto reply = Reply::open(completing, context);
        if(!reply) {
            return;
        }
        reply->add_candidates(llvm::MutableArrayRef(candidates, candidate_count));
        reply->add_macro_params();
        reply->add_overrides();
        reply->add_other_namespaces();
        reply->add_import();
        output = reply->finish();
    }

    /// Where the parse of a function body recovers from an error at the
    /// point, as a tentative parse reaching it does, clang lists every name
    /// in scope: clice offers none of them, and Sema reads none. Inside a
    /// synthesized macro body, fragments like `== my_|` or `, my_|` legitimately
    /// recover and still want ordinary-name completion.
    bool CodeCompleteOrdinaryName(clang::Sema&,
                                  clang::Scope*,
                                  ParserCompletionContext context) final {
        return !completing.synthesized &&
               context == clang::SemaCodeCompletion::PCC_RecoveryInFunction;
    }

    /// Sema resolves a dependent object with its own heuristics, which stop
    /// at the primary template and a single typedef: where
    /// pseudo-instantiation reaches another class, Sema lists that one's
    /// members instead, and in a template those of what the code after the
    /// point instantiates it with.
    bool CodeCompleteMemberReferenceExpr(clang::Sema& sema,
                                         clang::Scope* scope,
                                         clang::Expr* base,
                                         clang::Expr* other_base,
                                         clang::SourceLocation op,
                                         bool is_arrow,
                                         bool statement,
                                         clang::QualType preferred) final {
        // A parenthesized list C leaves as it is (`(int)(a, b).`) stands for
        // its last expression, as Sema reads it.
        if(auto* list = llvm::dyn_cast_or_null<clang::ParenListExpr>(base)) {
            base = list->getNumExprs() != 0 ? list->getExpr(list->getNumExprs() - 1) : nullptr;
        }
        if(!base || !base->isTypeDependent()) {
            return false;
        }
        auto& ast = sema.getASTContext();
        auto loc = sema.getPreprocessor().getCodeCompletionLoc();
        types::TemplateResolver resolver(ast);
        auto object = resolver.member_object(base, is_arrow);
        auto* tag = object.isNull() ? nullptr : resolver.resolve_tag(object);
        // LIMITATION: only the specializations declared before the point
        // count: a class that one declared after it may replace lists the
        // primary template's members.
        /// A class another specialization may replace once the template is
        /// instantiated is the instantiation's to tell.
        if(auto* templated = around_template(sema.CurContext);
           templated && (!tag || resolver.specializable(object))) {
            auto* name = llvm::dyn_cast<clang::DeclRefExpr>(base->IgnoreParenImpCasts());
            auto* var = name ? llvm::dyn_cast<clang::VarDecl>(name->getDecl()) : nullptr;
            if(complete_instantiated(templated, var && var->isCXXForRangeDecl(), preferred)) {
                return true;
            }
        }
        if(object.isNull()) {
            return false;
        }
        // Asked before definition() instantiates the class, which would let
        // Sema's heuristics reach it too.
        bool agrees = same(tag, heuristic_class(ast, base, is_arrow));
        auto arrow = is_arrow ? Arrow{.op = op} : arrow_of(sema, resolver, object, loc, op);
        auto* record = agrees ? nullptr : class_of(sema, loc, tag);
        if(!agrees && !record && !arrow.record) {
            return false;
        }
        /// The members of a dependent specialization read its template's
        /// parameters as its arguments.
        // LIMITATION: the members `->` reaches read the object's arguments
        // alone: those of a dependent specialization it points to (`Box<T*>`
        // behind `Handle<T>`'s `operator->`) show the parameters their own
        // template names them with.
        llvm::SaveAndRestore shown(completing.display_options.specialization,
                                   object->getAs<clang::TemplateSpecializationType>());
        if(record || arrow.record) {
            // The object written keeps the value category its members bind
            // to, where Sema's class is the one resolved.
            auto* resolved = record ? stand_in(ast, loc, record, object) : agrees ? base : nullptr;
            complete_members(sema, scope, resolved, preferred, arrow);
        } else {
            through_sema([&] {
                sema.CodeCompletion().CodeCompleteMemberReferenceExpr(scope,
                                                                      base,
                                                                      other_base,
                                                                      op,
                                                                      is_arrow,
                                                                      statement,
                                                                      preferred);
            });
        }
        return true;
    }

    /// A dependent scope as a dependent object (CodeCompleteMemberReferenceExpr).
    bool CodeCompleteQualifiedId(clang::Sema& sema,
                                 clang::Scope* scope,
                                 clang::CXXScopeSpec& spec,
                                 bool entering,
                                 bool using_declaration,
                                 bool address_of,
                                 bool declaration_context,
                                 clang::QualType base_type,
                                 clang::QualType preferred) final {
        auto qualifier = spec.getScopeRep();
        if(qualifier.getKind() != clang::NestedNameSpecifier::Kind::Type ||
           !qualifier.isDependent()) {
            return false;
        }
        auto& ast = sema.getASTContext();
        types::TemplateResolver resolver(ast);
        auto scope_type = clang::QualType(qualifier.getAsType(), 0);
        auto* tag = resolver.resolve_tag(scope_type);
        if(auto* templated = around_template(sema.CurContext);
           templated && (!tag || resolver.specializable(scope_type)) &&
           complete_instantiated(templated, false, preferred)) {
            return true;
        }
        if(!tag) {
            return false;
        }
        /// The members of a dependent specialization read its template's
        /// parameters as its arguments.
        llvm::SaveAndRestore shown(
            completing.display_options.specialization,
            resolver.resolve(scope_type)->getAs<clang::TemplateSpecializationType>());
        auto* entered = llvm::dyn_cast_or_null<clang::TagDecl>(
            sema.computeDeclContext(spec, /*EnteringContext=*/true));
        auto* resolved = same(tag, entered)
                             ? nullptr
                             : definition(sema, sema.getPreprocessor().getCodeCompletionLoc(), tag);
        if(resolved) {
            complete_scope(sema,
                           scope,
                           resolved,
                           spec.getRange(),
                           {
                               .entering = entering,
                               .using_declaration = using_declaration,
                               .address_of = address_of,
                               .declaration_context = declaration_context,
                               .base_type = base_type,
                               .preferred = preferred,
                           });
        } else {
            through_sema([&] {
                sema.CodeCompletion().CodeCompleteQualifiedId(scope,
                                                              spec,
                                                              entering,
                                                              using_declaration,
                                                              address_of,
                                                              declaration_context,
                                                              base_type,
                                                              preferred);
            });
        }
        return true;
    }

    /// Sema finds the overloads of a call before it asks ExpectedArgumentType
    /// about them, here with the arguments written.
    bool ProduceCallSignatureHelp(clang::Sema&,
                                  clang::Expr*,
                                  llvm::ArrayRef<clang::Expr*> written,
                                  clang::SourceLocation open,
                                  clang::QualType&) final {
        calling = Call{.open = open,
                       .before = written.empty() ? clang::SourceRange(open)
                                                 : written.back()->getSourceRange()};
        return false;
    }

    bool ProduceConstructorSignatureHelp(clang::Sema& sema,
                                         clang::QualType type,
                                         clang::SourceLocation loc,
                                         llvm::ArrayRef<clang::Expr*> written,
                                         clang::SourceLocation open,
                                         bool braced,
                                         clang::QualType& expected) final {
        if(braced && !type.isNull() && !in_ctor_help) {
            auto& ast = sema.getASTContext();
            auto inner = type.getNonReferenceType();
            if(const auto* array = ast.getAsArrayType(inner)) {
                expected = array->getElementType();
                return true;
            }
            if(sema.getLangOpts().CPlusPlus && sema.isStdInitializerList(inner, &expected)) {
                return true;
            }
            if(!written.empty() && !llvm::isa<clang::InitListExpr>(written.front())) {
                if(const auto* array = single_array_field(sema, loc, inner)) {
                    const auto* constant = llvm::dyn_cast<clang::ConstantArrayType>(array);
                    if(!constant || constant->getSize().ugt(written.size())) {
                        expected = array->getElementType();
                        return true;
                    }
                }
            }
            if(sema.getLangOpts().CPlusPlus) {
                if(auto element = initializer_list_element(sema, loc, inner, written);
                   !element.isNull()) {
                    auto before_args = arguments.size();
                    clang::QualType sema_expected;
                    {
                        llvm::SaveAndRestore guard(in_ctor_help, true);
                        sema_expected =
                            sema.CodeCompletion().ProduceConstructorSignatureHelp(type,
                                                                                  loc,
                                                                                  written,
                                                                                  open,
                                                                                  braced);
                    }
                    calling.reset();
                    if(arguments.size() > before_args) {
                        auto& types = arguments.back().types;
                        if(has_other_aggregate(sema, loc, types, element)) {
                            if(!element->isRecordType() && !sema_expected.isNull()) {
                                expected = sema_expected;
                                return true;
                            }
                            types.push_back(element);
                            expected = {};
                            return true;
                        }
                    }
                    expected = element;
                    return true;
                }
            }
        }
        calling = Call{.open = open,
                       .before = written.empty() ? clang::SourceRange(open)
                                                 : written.back()->getSourceRange()};
        return false;
    }

    /// Sema asks it where it needs the type an argument takes: at the `{`
    /// opening one, before the point too.
    bool ExpectedArgumentType(
        clang::Sema&,
        unsigned current,
        llvm::ArrayRef<clang::CodeCompleteConsumer::OverloadCandidate> overloads,
        clang::SourceLocation open,
        bool braced,
        clang::QualType& expected) final {
        auto call = std::exchange(calling, std::nullopt);
        if(!call || call->open != open) {
            return false;
        }
        auto& argument = arguments.emplace_back(Argument{.before = call->before, .index = current});
        // An aggregate's braced initializer initializes its members: its
        // copy and move constructors, candidates beside it, take no part.
        using Candidate = clang::CodeCompleteConsumer::OverloadCandidate;
        using enum Candidate::CandidateKind;
        bool aggregate = ranges::contains(overloads, CK_Aggregate, &Candidate::getKind);
        for(const auto& overload: overloads) {
            if(auto type = overload.getParamType(current);
               !type.isNull() && (!aggregate || overload.getKind() == CK_Aggregate)) {
                argument.types.push_back(type);
            }
        }
        if(braced && aggregate && argument.types.size() == 1) {
            expected = argument.types.front();
            return true;
        }
        return false;
    }

    /// Sema expects no type of `{ .` as an argument of a call whose
    /// overloads take different ones there, and resolves a dependent one
    /// with its own heuristics.
    bool CodeCompleteDesignator(clang::Sema& sema,
                                clang::QualType base,
                                llvm::ArrayRef<clang::Expr*> written,
                                const clang::Designation& designation,
                                clang::SourceLocation brace) final {
        llvm::SaveAndRestore designating(completing.designating, true);
        if(base.isNull()) {
            if(designation.getNumDesignators() == 0) {
                complete_overloaded(sema, written, brace);
            }
            return true;
        }
        if(designation.getNumDesignators() == 0 && base->isDependentType()) {
            auto& ast = sema.getASTContext();
            if(auto* record = class_of(sema,
                                       sema.getPreprocessor().getCodeCompletionLoc(),
                                       types::TemplateResolver(ast).resolve_tag(base))) {
                base = ast.getQualifiedType(ast.getCanonicalTagType(record), base.getQualifiers());
            }
        }
        through_sema([&] {
            sema.CodeCompletion().CodeCompleteDesignator(base, written, designation, brace);
        });
        return true;
    }

    /// offsetof's `.` names a field too.
    bool CodeCompleteOffsetOfDesignator(clang::Sema& sema,
                                        clang::QualType base,
                                        const clang::Designation& designation) final {
        llvm::SaveAndRestore designating(completing.designating, true);
        through_sema(
            [&] { sema.CodeCompletion().CodeCompleteOffsetOfDesignator(base, designation); });
        return true;
    }

private:
    static bool same(const clang::Decl* lhs, const clang::Decl* rhs) {
        return lhs && rhs && lhs->getCanonicalDecl() == rhs->getCanonicalDecl();
    }

    /// What a completion may list the members of. A concrete specialization
    /// is instantiated first, as a written `X<int> x; x.` would be; one that
    /// does not instantiate, or a pattern without a definition, has nothing
    /// to list.
    static clang::TagDecl* definition(clang::Sema& sema,
                                      clang::SourceLocation loc,
                                      clang::TagDecl* tag) {
        auto& ast = sema.getASTContext();
        if(!tag->isDependentContext() && !sema.isCompleteType(loc, ast.getCanonicalTagType(tag))) {
            return nullptr;
        }
        return tag->getDefinition();
    }

    static clang::CXXRecordDecl* class_of(clang::Sema& sema,
                                          clang::SourceLocation loc,
                                          clang::TagDecl* tag) {
        return tag ? llvm::dyn_cast_or_null<clang::CXXRecordDecl>(definition(sema, loc, tag))
                   : nullptr;
    }

    static bool has_other_aggregate(clang::Sema& sema,
                                    clang::SourceLocation loc,
                                    llvm::ArrayRef<clang::QualType> types,
                                    clang::QualType element) {
        auto& ast = sema.getASTContext();
        for(clang::QualType candidate: types) {
            if(candidate->isLValueReferenceType() &&
               !candidate.getNonReferenceType().isConstQualified()) {
                continue;
            }
            auto unwrapped = candidate.getNonReferenceType().getUnqualifiedType();
            if(ast.hasSameUnqualifiedType(unwrapped, element)) {
                continue;
            }
            auto* agg = class_of(sema, loc, unwrapped->getAsTagDecl());
            if(agg && agg->isAggregate() && !agg->field_empty()) {
                return true;
            }
        }
        return false;
    }

    /// What `->` reaches after a `.` on `object`, its pointee or through
    /// `operator->`, where Sema offers it (CodeCompletionOptions::dot_to_arrow).
    Arrow arrow_of(clang::Sema& sema,
                   types::TemplateResolver& resolver,
                   clang::QualType object,
                   clang::SourceLocation loc,
                   clang::SourceLocation op) {
        Arrow arrow{.op = op};
        if(includeFixIts()) {
            arrow.object = resolver.arrow_pointee(object);
            if(!arrow.object.isNull()) {
                arrow.record = class_of(sema, loc, resolver.resolve_tag(arrow.object));
            }
        }
        return arrow;
    }

    /// What CodeCompleteQualifiedId takes besides the scope.
    struct ScopeArguments {
        bool entering = false;

        bool using_declaration = false;

        bool address_of = false;

        bool declaration_context = false;

        clang::QualType base_type;

        clang::QualType preferred;
    };

    /// A call Sema finds the overloads of: where its arguments open, at its
    /// `(` or `{`, and what is written before the argument it asks about,
    /// the argument before or the `(` or `{`.
    struct Call {
        clang::SourceLocation open;

        clang::SourceRange before;
    };

    /// The types the overloads of a call take at one of its arguments, as
    /// Sema asks for them (ExpectedArgumentType).
    struct Argument {
        /// What is written before the argument: the argument before it, else
        /// the call's `(` or `{`.
        clang::SourceRange before;

        unsigned index = 0;

        llvm::SmallVector<clang::QualType, 4> types;
    };

    /// Runs `complete`, which calls one of Sema's completions, past the
    /// hook; whether Sema offered candidates.
    bool through_sema(llvm::function_ref<void()> complete) {
        llvm::SaveAndRestore past(sema_only, true);
        candidates_offered = false;
        complete();
        return candidates_offered;
    }

    /// The types the overloads take at the argument the braced initializer
    /// at `brace` is, when it is one.
    const Argument* argument_at(clang::SourceLocation brace) {
        auto focus = completing.unit.focus_file();
        auto at = focus.written_offset(brace);
        if(!at) {
            return nullptr;
        }
        auto focus_text = focus.content();
        for(const auto& argument: views::reverse(arguments)) {
            if(auto before = focus.produced_range(argument.before);
               before && opens_argument(focus_text,
                                        before->end,
                                        *at,
                                        argument.index != 0,
                                        completing.unit.lang_options())) {
                return &argument;
            }
        }
        return nullptr;
    }

    /// The fields after `{ .` as an argument of a call whose overloads take
    /// different classes there: those of each aggregate one takes that has
    /// a field every designator `written` names.
    void complete_overloaded(clang::Sema& sema,
                             llvm::ArrayRef<clang::Expr*> written,
                             clang::SourceLocation brace) {
        auto* argument = argument_at(brace);
        if(!argument) {
            return;
        }
        llvm::SmallVector<const clang::IdentifierInfo*> designated;
        for(auto* expr: written) {
            if(auto* init = llvm::dyn_cast<clang::DesignatedInitExpr>(expr);
               init && init->getDesignator(0)->isFieldDesignator()) {
                designated.push_back(init->getDesignator(0)->getFieldName());
            }
        }
        auto loc = sema.getPreprocessor().getCodeCompletionLoc();
        llvm::SmallPtrSet<const clang::Decl*, 4> seen;
        std::vector<std::pair<clang::QualType, clang::CXXRecordDecl*>> kept;
        for(auto type: argument->types) {
            // A braced initializer is a temporary, which no reference to
            // non-const binds.
            if(type->isLValueReferenceType() && !type.getNonReferenceType().isConstQualified()) {
                continue;
            }
            type = type.getNonReferenceType().getUnqualifiedType();
            auto* record = class_of(sema, loc, type->getAsTagDecl());
            if(record && record->isAggregate() && seen.insert(record->getCanonicalDecl()).second &&
               ranges::all_of(designated, [&](const clang::IdentifierInfo* name) {
                   return has_field(*record, name);
               })) {
                kept.emplace_back(type, record);
            }
        }
        if(kept.empty()) {
            return;
        }
        // In the order the classes are declared: Sema lists the overloads by
        // its own ranking.
        ranges::sort(kept, [&](const auto& lhs, const auto& rhs) {
            return completing.unit.before(lhs.second->getLocation(), rhs.second->getLocation());
        });
        std::vector<clang::QualType> aggregates;
        std::vector<clang::CodeCompletionResult> fields;
        for(auto& [type, record]: kept) {
            aggregates.push_back(type);
            for(auto* decl: record->decls()) {
                /// A field of an anonymous member counts by its own name.
                auto* field = llvm::dyn_cast<clang::FieldDecl>(decl);
                if(auto* indirect = llvm::dyn_cast<clang::IndirectFieldDecl>(decl)) {
                    field = indirect->getAnonField();
                }
                if(field && !field->getName().empty()) {
                    fields.emplace_back(field, clang::CCP_MemberDeclaration);
                }
            }
        }
        llvm::SaveAndRestore several(completing.aggregates, llvm::ArrayRef(aggregates));
        clang::CodeCompletionContext context(clang::CodeCompletionContext::CCC_DotMemberAccess,
                                             aggregates.front());
        ProcessCodeCompleteResults(sema, context, fields.data(), fields.size());
    }

    /// An object of `record` at `loc`, qualified as `object` is, standing in
    /// for what pseudo-instantiation resolved to it.
    static clang::Expr* stand_in(clang::ASTContext& ast,
                                 clang::SourceLocation loc,
                                 clang::CXXRecordDecl* record,
                                 clang::QualType object) {
        auto type = ast.getQualifiedType(ast.getCanonicalTagType(record), object.getQualifiers());
        return new (ast) clang::OpaqueValueExpr(loc, type, clang::VK_LValue);
    }

    /// The members of `base`, none for a pointer, and those of an object of
    /// `arrow.record`, which come as Sema offers what `->` reaches after a
    /// `.`: carrying the fix that writes the `->`. Whether Sema offered
    /// candidates.
    bool complete_members(clang::Sema& sema,
                          clang::Scope* scope,
                          clang::Expr* base,
                          clang::QualType preferred,
                          const Arrow& arrow) {
        auto& ast = sema.getASTContext();
        clang::Expr* pointer = nullptr;
        if(arrow.record) {
            auto* object = stand_in(ast, arrow.op, arrow.record, arrow.object);
            pointer = new (ast) clang::OpaqueValueExpr(arrow.op,
                                                       ast.getPointerType(object->getType()),
                                                       clang::VK_PRValue);
        }
        if(!base) {
            base = pointer;
        }
        return through_sema([&] {
            sema.CodeCompletion().CodeCompleteMemberReferenceExpr(scope,
                                                                  base,
                                                                  pointer,
                                                                  arrow.op,
                                                                  /*IsArrow=*/false,
                                                                  /*IsBaseExprStatement=*/false,
                                                                  preferred);
        });
    }

    /// The names `tag` scopes, as after `tag::` written at `range`. Whether
    /// that offered candidates.
    bool complete_scope(clang::Sema& sema,
                        clang::Scope* scope,
                        clang::TagDecl* tag,
                        clang::SourceRange range,
                        const ScopeArguments& parsed) {
        auto& ast = sema.getASTContext();
        clang::CXXScopeSpec resolved;
        resolved.MakeTrivial(ast,
                             clang::NestedNameSpecifier(ast.getCanonicalTagType(tag).getTypePtr()),
                             range);
        /// Sema computes no declaration context for an enumeration inside a
        /// template; offer its enumerators directly.
        if(auto* enumeration = llvm::dyn_cast<clang::EnumDecl>(tag)) {
            std::vector<clang::CodeCompletionResult> enumerators;
            for(auto* enumerator: enumeration->enumerators()) {
                enumerators.emplace_back(enumerator, clang::CCP_Constant);
            }
            clang::CodeCompletionContext context(clang::CodeCompletionContext::CCC_Symbol,
                                                 parsed.preferred);
            context.setCXXScopeSpecifier(resolved);
            context.setIsUsingDeclaration(parsed.using_declaration);
            ProcessCodeCompleteResults(sema, context, enumerators.data(), enumerators.size());
            return !enumerators.empty();
        }
        return through_sema([&] {
            sema.CodeCompletion().CodeCompleteQualifiedId(scope,
                                                          resolved,
                                                          parsed.entering,
                                                          parsed.using_declaration,
                                                          parsed.address_of,
                                                          parsed.declaration_context,
                                                          parsed.base_type,
                                                          parsed.preferred);
        });
    }

    /// The template around `context` the code after the point may
    /// instantiate: a function template, a generic lambda among them, or a
    /// class template or partial specialization a member function is in.
    const static clang::NamedDecl* around_template(const clang::DeclContext* context) {
        if(const auto* function = enclosing_template(context)) {
            return function;
        }
        for(; context; context = context->getParent()) {
            if(auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(context);
               record && (record->getDescribedClassTemplate() ||
                          llvm::isa<clang::ClassTemplatePartialSpecializationDecl>(record))) {
                return record;
            }
        }
        return nullptr;
    }

    /// Completes against what the code after the point instantiates
    /// `templated` with, as the compile of the whole buffer (WholeBuffer)
    /// sees it: the member access or the scope at the point found there,
    /// resolved through an instantiation of the template, and completed by
    /// its Sema. A function template instantiated more than once lists the
    /// names every instantiation has, of at most
    /// CompilationParams::Instantiating::limit of those that do not discard
    /// the point. Whether that produced the reply. For the variable of a
    /// range-based `for` it is the statement there that tells, which the
    /// completion's own parse leaves unfinished.
    bool complete_instantiated(const clang::NamedDecl* templated,
                               bool loop,
                               clang::QualType preferred) {
        if(!whole_buffer) {
            return false;
        }
        auto found = whole_buffer->instantiated(templated, loop, completing.unit);
        if(!found) {
            return false;
        }
        auto* pattern = enclosing_template(found->context);
        auto calls = pattern ? decls::instantiations(*pattern->getDescribedFunctionTemplate())
                             : llvm::SmallVector<clang::FunctionDecl*, 4>();
        auto& options = completing.options;
        // LIMITATION: a generic lambda inside a function template is never
        // instantiated itself, only the copies in the template's
        // instantiations are: in its body, a name of the template's
        // parameters completes through the template's only instantiation, and
        // to nothing when the template has several.
        if(calls.size() < 2) {
            return complete_through(*found, nullptr, preferred, options, output);
        }
        if(found->constexpr_branch) {
            llvm::erase_if(calls,
                           [&](clang::FunctionDecl* call) { return found->discarded_by(*call); });
        }
        if(calls.empty()) {
            return false;
        }
        calls.truncate(
            std::min<std::size_t>(calls.size(), CompilationParams::Instantiating::limit));
        // Each instantiation lists all its names, each overload apart: the
        // reply's limit cuts the names they share, and one bundle holds the
        // overloads of a name every instantiation declares.
        auto every = options;
        every.limit = NoLimit::Unlimited;
        every.bundle_overloads = false;
        // One instantiation's pointer and another's class share none of their
        // names: distinguish `.` and `->` access on the same name.
        std::vector<Item> items;
        std::map<std::pair<std::string, std::string>, std::size_t> listed;
        llvm::StringMap<std::size_t> having;
        for(auto* call: calls) {
            std::vector<Item> offered;
            if(!complete_through(*found, call, preferred, every, offered)) {
                return false;
            }
            llvm::StringSet<> names;
            for(auto& entry: offered) {
                auto key = item_key(entry.dot_to_arrow, entry.item.label);
                names.insert(key);
                auto& details = entry.item.label_details;
                auto overload = details && details->detail ? *details->detail : std::string();
                if(auto [it, inserted] =
                       listed.try_emplace({std::move(key), std::move(overload)}, items.size());
                   inserted) {
                    items.push_back(std::move(entry));
                } else {
                    merge_item(items[it->second], entry);
                }
            }
            for(auto& name: names) {
                having[name.getKey()] += 1;
            }
        }
        output.clear();
        // The overloads in each bundle, by the item standing for it.
        llvm::StringMap<std::size_t> bundles;
        std::vector<std::size_t> overloads;
        for(auto& entry: items) {
            auto& item = entry.item;
            auto key = item_key(entry.dot_to_arrow, item.label);
            if(having.lookup(key) != calls.size()) {
                continue;
            }
            using enum protocol::CompletionItemKind;
            if(options.bundle_overloads &&
               (item.kind == Function || item.kind == Method || item.kind == Constructor)) {
                auto [it, inserted] = bundles.try_emplace(key, output.size());
                if(!inserted) {
                    overloads[it->second] += 1;
                    merge_item(output[it->second], entry);
                    continue;
                }
            }
            output.push_back(std::move(entry));
            overloads.push_back(1);
        }
        for(auto&& [entry, count]: views::zip(output, overloads)) {
            if(count > 1) {
                bundle(entry, count, completing.client.snippets);
            }
        }
        return true;
    }

    /// One completion of complete_instantiated at `found`, the parameters of
    /// the template around it bound to `instantiation`'s arguments, or to
    /// its only instantiation's without one, into `items`.
    bool complete_through(const AtPoint& found,
                          const clang::FunctionDecl* instantiation,
                          clang::QualType preferred,
                          const CodeCompletionOptions& run_options,
                          std::vector<Item>& items) {
        auto& other = found.unit.sema();
        auto& ast = found.unit.context();

        const static CompileCompletion none;
        bool includes = false;
        bool more = false;
        std::uint64_t expected_type = 0;
        if(!preferred.isNull() && !preferred->isDependentType()) {
            expected_type = completing.unit.get<EntityTable>().type_hash(
                preferred.getNonReferenceType().getUnqualifiedType());
        }
        Builder nested(
            {
                .unit = found.unit,
                .source = completing.source,
                .text = completing.text,
                .offset = completing.offset,
                .encoding = completing.encoding,
                .options = run_options,
                .client = completing.client,
                .names = none,
                .expected_type = expected_type,
                .includes_pending = includes,
                .more_names = more,
            },
            items,
            nullptr,
            /*allow_typed_names=*/false);
        auto& completion = other.CodeCompletion();
        auto* consumer = completion.CodeCompleter;
        completion.CodeCompleter = &nested;
        clang::Sema::ContextRAII entered(other, found.context);
        // Where the parse stood, as far as Sema asks: whether the context is
        // a template.
        clang::Scope scope(nullptr,
                           clang::Scope::FnScope | clang::Scope::DeclScope,
                           other.getDiagnostics());
        scope.setEntity(found.context);
        types::TemplateResolver resolver(ast, {.instantiation = instantiation});
        bool answered = false;
        if(auto* access = found.member) {
            auto loc = access->getMemberLoc();
            auto op = access->getOperatorLoc();
            if(auto object = resolver.member_object(access->getBase(), access->isArrow());
               !object.isNull()) {
                nested.completing.display_options.specialization =
                    object->getAs<clang::TemplateSpecializationType>();
                auto* record = class_of(other, loc, resolver.resolve_tag(object));
                auto arrow = access->isArrow() ? Arrow{.op = op}
                                               : nested.arrow_of(other, resolver, object, loc, op);
                if(record || arrow.record) {
                    answered = nested.complete_members(other,
                                                       &scope,
                                                       record ? stand_in(ast, loc, record, object)
                                                              : nullptr,
                                                       {},
                                                       arrow);
                }
            }
        } else if(auto qualifier = found.qualifier.getNestedNameSpecifier();
                  qualifier.getKind() == clang::NestedNameSpecifier::Kind::Type) {
            auto range = found.qualifier.getSourceRange();
            auto* tag = resolver.resolve_tag(clang::QualType(qualifier.getAsType(), 0));
            tag = tag ? definition(other, range.getEnd(), tag) : nullptr;
            if(tag) {
                answered = nested.complete_scope(other, &scope, tag, range, {});
            }
        }
        completion.CodeCompleter = consumer;
        completing.more_names = completing.more_names || (answered && more);
        return answered;
    }

private:
    Completing completing;

    std::vector<Item>& output;

    /// The compile of the whole buffer, which tells what the code after the
    /// point does; none for a nested run in it or a synthesized macro body.
    WholeBuffer* whole_buffer;

    bool allow_typed_names = false;

    bool* completed = nullptr;

    bool typed_names_open = false;

    llvm::IntrusiveRefCntPtr<TypedNames> typed_names;

    /// While the hook has Sema complete in its place (through_sema), Sema's
    /// completions come to Sema alone.
    bool sema_only = false;

    /// Whether Sema's last reply offered candidates.
    bool candidates_offered = false;

    /// The call Sema finds the overloads of, until it asks
    /// ExpectedArgumentType about them.
    std::optional<Call> calling;

    /// What Sema asked of ExpectedArgumentType, in order.
    std::vector<Argument> arguments;

    /// Prevents re-entering ProduceConstructorSignatureHelp when probing
    /// non-initializer_list constructor candidates through Sema.
    bool in_ctor_help = false;
};

struct Runner {
    std::unique_ptr<CompilationUnit> run(CompilationParams run_params,
                                         const SynthesizedMacro* synth,
                                         bool* completed) {
        items.clear();
        includes = false;
        more_names = false;
        if(!macro) {
            whole_buffer.emplace(run_params);
        } else {
            whole_buffer.reset();
        }
        run_params.completion.consumer = [this, synth, completed](CompilationUnit& compiled) {
            auto& source = orig_source ? *orig_source : compiled.focus_file().text();
            return std::make_unique<Builder>(
                Completing{
                    .unit = compiled,
                    .source = source,
                    .text = source.text(),
                    .offset = offset,
                    .encoding = encoding,
                    .options = options,
                    .client = client,
                    .names = names,
                    .macro = macro,
                    .synthesized = synth,
                    .includes_pending = includes,
                    .more_names = more_names,
                },
                items,
                whole_buffer ? &*whole_buffer : nullptr,
                /*allow_typed_names=*/true,
                completed);
        };
        return compile(std::move(run_params));
    }

    SourceText* orig_source;

    const MacroBody* macro;

    std::uint32_t offset;

    PositionEncoding encoding;

    const CodeCompletionOptions& options;

    const CompletionClient& client;

    const CompileCompletion& names;

    std::optional<WholeBuffer> whole_buffer;

    std::vector<Item> items;

    bool includes = false;

    bool more_names = false;
};

}  // namespace

auto code_complete(CompilationParams params,
                   const CodeCompletionOptions& options,
                   const DocumentationOptions& documentation,
                   const CompletionClient& client,
                   PositionEncoding encoding,
                   const CompileCompletion& names) -> Completion {
    auto offset = params.completion.offset;
    std::optional<SourceText> orig_source;
    std::optional<MacroBody> macro;
    std::optional<SynthesizedMacro> synthesized;

    if(auto it = params.input.buffers.find(params.input.focus); it != params.input.buffers.end()) {
        const auto& dialect =
            names.dialect.valid() ? raw_dialect(names.dialect) : dialect_of(params.input.focus);
        auto raw = llvm::StringRef(it->second);
        auto text = vfs::without_bom(raw);
        auto clamped = std::min(offset, static_cast<std::uint32_t>(text.size()));
        macro = macro_body_at(text, clamped, dialect);
        if(macro) {
            offset = clamped;
            orig_source.emplace(it->second);
            orig_source->set_dialect(dialect);
        }
    }

    Runner runner{
        .orig_source = orig_source ? &*orig_source : nullptr,
        .macro = macro ? &*macro : nullptr,
        .offset = offset,
        .encoding = encoding,
        .options = options,
        .client = client,
        .names = names,
    };
    std::unique_ptr<CompilationUnit> unit;
    Timer compiling;

    if(!macro) {
        unit = runner.run(std::move(params), nullptr, nullptr);
    } else {
        const auto& dialect = orig_source->dialect();
        bool completed = false;
        if(!macro->stringizing &&
           macro_referenced_elsewhere(orig_source->text(), *macro, params.input, dialect)) {
            CompilationParams native_params{
                .kind = params.kind,
                .input = params.input,
                .completion = {.offset = offset},
                .stop = params.stop,
            };
            unit = runner.run(std::move(native_params), nullptr, &completed);
        }
        if(!completed && !params.stop->load(std::memory_order_relaxed)) {
            synthesized =
                synthesize_macro_body(params.input, orig_source->bytes(), offset, *macro, dialect);
            if(synthesized) {
                if(!params.input.pch.first.empty() &&
                   params.input.pch.second > macro->directive_begin) {
                    params.input.pch = {};
                }
                params.input.buffers[params.input.focus] = synthesized->bytes;
                params.input.suffix.clear();
                params.completion.offset = synthesized->offset;
                unit = runner.run(std::move(params), &*synthesized, nullptr);
            } else if(!unit) {
                return {};
            }
        }
    }
    auto compile_ms = compiling.precise_ms();
    auto& whole_buffer = runner.whole_buffer;
    auto& items = runner.items;
    bool includes = runner.includes;
    bool more_names = runner.more_names;

    // An item's documentation costs most: those the list leaves out get
    // none. Where an item waits for its #include, the server cuts the list.
    auto limit = includes ? at_most(NoLimit::Unlimited) : at_most(options.limit);
    bool cut = items.size() > limit;
    if(cut) {
        std::vector<std::size_t> order(items.size());
        std::iota(order.begin(), order.end(), 0);
        auto key = [&](std::size_t index) {
            auto& item = items[index].item;
            return std::tie(static_cast<const std::optional<std::string>&>(item.sort_text),
                            item.label);
        };
        ranges::partial_sort(order, order.begin() + limit, {}, key);
        std::vector<Item> kept;
        for(auto index: views::take(order, limit)) {
            kept.push_back(std::move(items[index]));
        }
        items = std::move(kept);
    }
    Timer documenting;
    // LIMITATION: every listed item's documentation is read on each request,
    // its header lexed again for the comment: in a large file that is some
    // 20 ms of a completion, 40 to 70 with nothing typed, and part of why it
    // trails clangd's. A lazy completionItem/resolve would spare it.
    for(auto& entry: items) {
        if(!entry.documented) {
            continue;
        }
        // A reply of the whole buffer's compile is of its declarations.
        auto* owner = whole_buffer ? whole_buffer->unit() : nullptr;
        if(!owner || &owner->context() != &entry.documented->getASTContext()) {
            owner = unit.get();
        }
        auto doc = feature::documentation(*owner, entry.documented, documentation);
        if(doc.empty()) {
            continue;
        }
        auto shown = present(doc);
        entry.item.documentation = protocol::MarkupContent{
            .kind =
                client.markdown ? protocol::MarkupKind::Markdown : protocol::MarkupKind::PlainText,
            .value = client.markdown ? shown.as_markdown() : shown.as_plain_text(),
        };
    }

    LOG_PERF("completion",
             "items={} compile_ms={:.2f} documentation_ms={:.2f}",
             items.size(),
             compile_ms,
             documenting.precise_ms());

    std::vector<protocol::CompletionItem> listed;
    listed.reserve(items.size());
    for(auto& entry: items) {
        listed.push_back(std::move(entry.item));
    }
    Completion completion{
        .list = {.is_incomplete = cut || more_names, .items = std::move(listed)},
    };
    if(includes) {
        auto insertion =
            orig_source
                ? action::include_insertion(
                      orig_source->text(),
                      orig_source->lexical(),
                      unit->is_named_module() &&
                          ranges::contains(orig_source->lexical().modules,
                                           LexicalInfo::ModuleDeclaration::Kind::Declaration,
                                           &LexicalInfo::ModuleDeclaration::kind))
                : action::include_insertion(*unit);
        if(orig_source && macro && insertion.offset > macro->directive_begin &&
           insertion.offset == orig_source->text().size() && !orig_source->text().ends_with('\n')) {
            insertion.offset = macro->directive_begin;
        }
        auto positions = orig_source ? orig_source->positions() : unit->focus_file().positions();
        if(auto position = positions.position(insertion.offset, encoding)) {
            completion.include = IncludePlace{
                .position = *position,
                .opens_fragment = insertion.opens_fragment,
                .c = !unit->lang_options().CPlusPlus,
            };
        }
    }
    return completion;
}

}  // namespace clice::feature
