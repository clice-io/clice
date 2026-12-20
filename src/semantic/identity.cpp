module clice;

import :command.file_kind;
import :semantic.decls;
import :semantic.expr_hash;
import :semantic.hasher;
import :semantic.identity;
import :vfs.path;

namespace clice {

namespace {

/// Seeds every hash; bump it whenever a rule below changes so old hashes
/// can never collide with new ones by accident.
constexpr std::uint8_t identity_scheme = 3;

/// Segment markers. Their numeric values are part of the hash, so append
/// only.
enum class Tag : std::uint8_t {
    Null,
    Cycle,
    Module,
    Context,
    ContextKind,
    Location,
    Path,
    Local,
    TemplateParameter,
    Namespace,
    AnonymousNamespace,
    Record,
    Union,
    Enum,
    Lambda,
    TypedefName,
    Typedef,
    Enumerator,
    Field,
    IndirectField,
    Variable,
    Function,
    FunctionSpecialization,
    Constructor,
    Destructor,
    Conversion,
    Operator,
    Literal,
    DeductionGuide,
    Identifier,
    Concept,
    BuiltinTemplate,
    Using,
    UnresolvedUsing,
    UsingEnum,
    UsingDirective,
    NamespaceAlias,
    Guid,
    TemplateParamObject,
    UnnamedGlobalConstant,
    Other,
    Macro,
    Type,
    Expr,
    NestedNameSpecifier,
    TemplateName,
    TemplateArgument,
    TemplateHead,
    Name,
    Value,
    UnresolvedMacro,
    CommandLine,
    MacroDefinition,
};

bool is_non_ascii_literal(clang::tok::TokenKind kind, llvm::StringRef spelling) {
    bool text_literal = clang::tok::isStringLiteral(kind) ||
                        ranges::contains(std::array{clang::tok::char_constant,
                                                    clang::tok::wide_char_constant,
                                                    clang::tok::utf8_char_constant,
                                                    clang::tok::utf16_char_constant,
                                                    clang::tok::utf32_char_constant},
                                         kind);
    return text_literal && ranges::any_of(spelling, [](unsigned char c) { return c >= 0x80; });
}

bool has_c_linkage(const clang::Decl* decl) {
    if(auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
        return function->getLanguageLinkage() == clang::CLanguageLinkage;
    }
    if(auto* variable = llvm::dyn_cast<clang::VarDecl>(decl)) {
        return variable->getLanguageLinkage() == clang::CLanguageLinkage;
    }
    return false;
}

/// Whether the location lies in a source file rather than a header, told
/// by the file's name: the same in every compile reading the file.
bool in_source_file(clang::SourceLocation location, CompilationUnit& unit) {
    auto file = unit.produced_at(location).file;
    return file.isValid() && !unit.is_builtin_file(file) && !is_header_path(unit.file_path(file));
}

/// Internal and unique-external linkage are per translation unit by the
/// language; so is everything an anonymous namespace encloses, and an
/// unnamed type is defined once. A declaration of no linkage — a typedef
/// name, which has none of its own, or a C tag, though clang reports one —
/// carries its file only in a source file: two source files may each
/// declare a private `State`, while a header's is one entity in every unit
/// including it, whichever header declares it first and whether a unit
/// reaches the header as a system one or not. A namespace alias only
/// renames a namespace and stays shared.
///
/// Every compile reading a declaration must reach the same answer, or its
/// uses in one file miss its definition in another: what decides is the
/// file the declaration lies in, never the compile's focus file.
bool needs_path(const clang::NamedDecl* decl, CompilationUnit& unit) {
    if(!decl->getDeclContext()->getRedeclContext()->isFileContext()) {
        return false;
    }
    auto linkage = decl->getLinkageInternal();
    if(linkage == clang::Linkage::Internal || linkage == clang::Linkage::UniqueExternal) {
        return true;
    }
    for(auto* context = decl->getDeclContext(); context; context = context->getParent()) {
        if(auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(context);
           ns && ns->isAnonymousNamespace()) {
            return true;
        }
    }
    if(auto* tag = llvm::dyn_cast<clang::TagDecl>(decl); tag && tag->getDeclName().isEmpty()) {
        return true;
    }
    if(llvm::isa<clang::NamespaceAliasDecl>(decl)) {
        return false;
    }
    bool no_linkage = linkage == clang::Linkage::None || llvm::isa<clang::TypedefNameDecl>(decl) ||
                      (llvm::isa<clang::TagDecl>(decl) && !unit.context().getLangOpts().CPlusPlus);
    return no_linkage && in_source_file(decl->getLocation(), unit);
}

bool is_template_parameter(const clang::Decl* decl) {
    return llvm::isa<clang::TemplateTypeParmDecl,
                     clang::NonTypeTemplateParmDecl,
                     clang::TemplateTemplateParmDecl>(decl);
}

/// The declaration context an entity is named in.
/// clang bug: a template parameter of a class template may report an
/// implicit deduction guide: clang builds the copy deduction candidate on
/// the parameter list of whichever redeclaration it looked up, and adopting
/// that list re-parents its parameters into the guide the first time the
/// unit uses CTAD.
const clang::DeclContext* context_of(const clang::Decl* decl) {
    const clang::DeclContext* context = decl->getDeclContext();
    /// An Objective-C class's members are named in the class wherever they
    /// are written: its @implementation, its extensions and its categories.
    if(const auto* objc_class = decls::objc_class(context)) {
        return objc_class;
    }
    auto* guide = llvm::dyn_cast<clang::CXXDeductionGuideDecl>(context);
    if(!guide || !guide->isImplicit() || !is_template_parameter(decl)) {
        return context;
    }
    auto* deduced =
        llvm::dyn_cast_if_present<clang::RedeclarableTemplateDecl>(guide->getDeducedTemplate());
    if(!deduced) {
        return context;
    }
    for(auto* redecl: deduced->redecls()) {
        if(!ranges::contains(redecl->getTemplateParameters()->asArray(), decl)) {
            continue;
        }
        if(auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(redecl->getTemplatedDecl())) {
            return record;
        }
        return redecl->getDeclContext();
    }
    return context;
}

}  // namespace

/// A byte stream with a fixed layout: every integer is eight little-endian
/// bytes, every string is its length followed by its bytes, so equal
/// sequences of additions produce equal hashes on every platform.
class EntityTable::Hasher : public ByteHasher {
public:
    Hasher() {
        add_byte(identity_scheme);
    }

    using ByteHasher::add;

    void add(Tag tag) {
        add_byte(static_cast<std::uint8_t>(tag));
    }

    void add(const llvm::APInt& value) {
        add(static_cast<std::uint64_t>(value.getBitWidth()));
        for(unsigned i = 0; i < value.getNumWords(); i += 1) {
            add(value.getRawData()[i]);
        }
    }

    void add(const llvm::APFloat& value) {
        add(static_cast<std::uint64_t>(llvm::APFloatBase::SemanticsToEnum(value.getSemantics())));
        add(value.bitcastToAPInt());
    }

    std::uint64_t finish() const {
        return llvm::xxh3_64bits(bytes());
    }
};

/// The stable leaves of an expression profile: what ExprHasher hands out
/// as pointers upstream becomes an entity, a type hash or a string here.
class EntityTable::Leaves : public ExprHashLeaves {
public:
    Leaves(EntityTable& table, llvm::FoldingSetNodeID& id) : table(table), id(id) {}

    void add_decl(const clang::Decl* decl) override {
        /// A declaration statement inside a statement expression can hold
        /// unnamed declarations (static_assert, empty declarations); their
        /// kind is all they have.
        if(auto* named = llvm::dyn_cast_if_present<clang::NamedDecl>(decl)) {
            id.AddInteger(table.entity(named));
        }
    }

    void add_type(clang::QualType type) override {
        id.AddInteger(table.type_hash(type));
    }

    void add_name(clang::DeclarationName name, bool treat_as_decl) override {
        id.AddBoolean(treat_as_decl);
        Hasher hasher;
        table.add_declaration_name(hasher, name);
        id.AddInteger(hasher.finish());
    }

    void add_identifier(const clang::IdentifierInfo* identifier) override {
        id.AddBoolean(identifier != nullptr);
        if(identifier) {
            id.AddString(identifier->getName());
        }
    }

    void add_nested_name_specifier(clang::NestedNameSpecifier specifier) override {
        Hasher hasher;
        table.add_nested_name_specifier(hasher, specifier);
        id.AddInteger(hasher.finish());
    }

    void add_template_name(clang::TemplateName name) override {
        Hasher hasher;
        table.add_template_name(hasher, name);
        id.AddInteger(hasher.finish());
    }

    void add_structural_value(clang::QualType type, const clang::APValue& value) override {
        id.AddInteger(table.type_hash(type));
        Hasher hasher;
        table.add_value(hasher, value);
        id.AddInteger(hasher.finish());
    }

private:
    EntityTable& table;
    llvm::FoldingSetNodeID& id;
};

std::uint64_t EntityTable::entity(const clang::NamedDecl* decl) {
    assert(decl);

    /// A template and the declaration it describes are one entity, as are
    /// a using-declaration's shadow and its target.
    if(auto* templated = llvm::dyn_cast<clang::RedeclarableTemplateDecl>(decl)) {
        return entity(templated->getTemplatedDecl());
    }
    if(auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(decl)) {
        return entity(shadow->getTargetDecl());
    }

    /// Only the first declaration's spelling agrees across translation
    /// units: a later one may carry a deduced return type or an inherited
    /// calling convention.
    decl = llvm::cast<clang::NamedDecl>(decl->getCanonicalDecl());

    if(auto it = entities.find(decl); it != entities.end()) {
        return it->second;
    }

    /// Identity only depends on declarations that precede the declaration
    /// in well-formed code, so a cycle can only come from error recovery;
    /// it degrades to the kind and name rather than recursing forever.
    if(!in_progress.insert(decl).second) {
        Hasher hasher;
        hasher.add(Tag::Cycle);
        hasher.add(static_cast<std::uint64_t>(decl->getKind()));
        add_declaration_name(hasher, decl->getDeclName());
        return hasher.finish();
    }

    std::uint64_t result = 0;
    const auto* method = llvm::dyn_cast<clang::ObjCMethodDecl>(decl);
    if(const auto* objc_class = method ? decls::objc_class(method->getDeclContext()) : nullptr) {
        result = objc_method(*objc_class, method->getSelector(), method->isInstanceMethod());
    } else {
        Hasher hasher;
        add_context(hasher, decl);
        add_self(hasher, decl);
        result = hasher.finish();
    }

    in_progress.erase(decl);
    entities[decl] = result;
    return result;
}

std::uint64_t EntityTable::objc_method(const clang::ObjCInterfaceDecl& objc_class,
                                       clang::Selector selector,
                                       bool instance) {
    Hasher hasher;
    add_module(hasher, &objc_class);
    hasher.add(Tag::Context);
    hasher.add(entity(&objc_class));
    add_objc_method(hasher, selector, instance);
    return hasher.finish();
}

std::uint64_t EntityTable::entity(const clang::MacroInfo* macro) {
    if(auto it = macros.find(macro); it != macros.end()) {
        return it->second;
    }
    auto definition = macro->getDefinitionLoc();
    Hasher hasher;
    hasher.add(Tag::Macro);
    hasher.add(unit.token_spelling(definition));
    if(definition.isValid()) {
        auto position = unit.written_at(definition);
        if(!unit.is_builtin_file(position.file)) {
            hasher.add(Tag::MacroDefinition);
            hasher.add(static_cast<std::uint64_t>(macro->isFunctionLike()));
            hasher.add(static_cast<std::uint64_t>(macro->isVariadic()));
            hasher.add(static_cast<std::uint64_t>(macro->getNumParams()));
            for(auto* parameter: macro->params()) {
                hasher.add(parameter->getName());
            }
            auto token_count = static_cast<std::uint64_t>(
                ranges::count_if(macro->tokens(), [](const clang::Token& token) {
                    return !token.is(clang::tok::comment);
                }));
            hasher.add(token_count);
            for(auto& token: macro->tokens()) {
                if(token.is(clang::tok::comment)) {
                    continue;
                }
                auto spelling = unit.token_spelling(token.getLocation());
                // LIMITATION: raw bytes of a non-ASCII literal differ between a
                // non-UTF-8 disk file and the editor's UTF-8 buffer, so both
                // views hash its token kind alone (prefixed by an empty string,
                // which no real token spells). Two conditional definitions of
                // the same macro that differ only in their non-ASCII literal
                // text therefore share one entity.
                if(is_non_ascii_literal(token.getKind(), spelling)) {
                    hasher.add(llvm::StringRef());
                    hasher.add(static_cast<std::uint64_t>(token.getKind()));
                } else {
                    hasher.add(spelling);
                }
            }
        } else if(unit.context().getSourceManager().isWrittenInCommandLineFile(definition)) {
            hasher.add(Tag::CommandLine);
        }
    }
    auto result = hasher.finish();
    macros.try_emplace(macro, result);
    return result;
}

std::uint64_t EntityTable::predefined_macro(llvm::StringRef name, bool command_line) {
    Hasher hasher;
    hasher.add(Tag::Macro);
    hasher.add(name);
    if(command_line) {
        hasher.add(Tag::CommandLine);
    }
    return hasher.finish();
}

std::uint64_t EntityTable::unresolved_macro(llvm::StringRef name) {
    Hasher hasher;
    hasher.add(Tag::UnresolvedMacro);
    hasher.add(name);
    return hasher.finish();
}

std::uint64_t EntityTable::module_entity(llvm::StringRef name) {
    Hasher hasher;
    hasher.add(Tag::Module);
    hasher.add(name);
    return hasher.finish();
}

std::uint64_t EntityTable::parent(const clang::NamedDecl* decl) {
    if(auto* templated = llvm::dyn_cast<clang::RedeclarableTemplateDecl>(decl)) {
        decl = templated->getTemplatedDecl();
    }
    if(auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(decl)) {
        decl = shadow->getTargetDecl();
    }

    /// C linkage names one entity whichever namespaces declare it, so the
    /// parent of any one declaration would vary with the unit that
    /// reported it first.
    if(has_c_linkage(decl)) {
        return 0;
    }

    /// Linkage specifications, export blocks, anonymous namespaces and the
    /// nameless contexts (requires-expression bodies, blocks) are
    /// transparent to a qualified name.
    for(const clang::DeclContext* context = context_of(decl);
        context && !context->isTranslationUnit();
        context = context->getParent()) {
        if(auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(context);
           ns && ns->isAnonymousNamespace()) {
            continue;
        }
        if(auto* named = llvm::dyn_cast<clang::NamedDecl>(context)) {
            return entity(decls::normalize(named));
        }
    }
    return 0;
}

std::uint64_t EntityTable::type_hash(clang::QualType type) {
    if(type.isNull()) {
        return 0;
    }

    auto canonical = unit.context().getCanonicalType(type);
    auto key = canonical.getAsOpaquePtr();
    if(auto it = types.find(key); it != types.end()) {
        return it->second;
    }

    Hasher hasher;
    hasher.add(Tag::Type);
    auto split = canonical.split();
    hasher.add(static_cast<std::uint64_t>(split.Quals.getAsOpaqueValue()));
    hasher.add(static_cast<std::uint64_t>(split.Ty->getTypeClass()));

    using namespace clang;
    const Type* T = split.Ty;
    switch(T->getTypeClass()) {
        case Type::Builtin: {
            hasher.add(static_cast<std::uint64_t>(cast<BuiltinType>(T)->getKind()));
            break;
        }

        case Type::Complex: {
            add_type(hasher, cast<ComplexType>(T)->getElementType());
            break;
        }

        case Type::Pointer: {
            add_type(hasher, cast<PointerType>(T)->getPointeeType());
            break;
        }

        case Type::BlockPointer: {
            add_type(hasher, cast<BlockPointerType>(T)->getPointeeType());
            break;
        }

        case Type::LValueReference:
        case Type::RValueReference: {
            add_type(hasher, cast<ReferenceType>(T)->getPointeeType());
            break;
        }

        case Type::MemberPointer: {
            auto* member = cast<MemberPointerType>(T);
            add_type(hasher, member->getPointeeType());
            add_nested_name_specifier(hasher, member->getQualifier());
            break;
        }

        case Type::ConstantArray:
        case Type::ArrayParameter: {
            auto* array = cast<ConstantArrayType>(T);
            add_type(hasher, array->getElementType());
            hasher.add(array->getSize());
            hasher.add(static_cast<std::uint64_t>(array->getSizeModifier()));
            hasher.add(static_cast<std::uint64_t>(array->getIndexTypeCVRQualifiers()));
            break;
        }

        case Type::IncompleteArray: {
            auto* array = cast<IncompleteArrayType>(T);
            add_type(hasher, array->getElementType());
            hasher.add(static_cast<std::uint64_t>(array->getSizeModifier()));
            hasher.add(static_cast<std::uint64_t>(array->getIndexTypeCVRQualifiers()));
            break;
        }

        case Type::VariableArray: {
            auto* array = cast<VariableArrayType>(T);
            add_type(hasher, array->getElementType());
            add_expr(hasher, array->getSizeExpr());
            hasher.add(static_cast<std::uint64_t>(array->getSizeModifier()));
            break;
        }

        case Type::DependentSizedArray: {
            auto* array = cast<DependentSizedArrayType>(T);
            add_type(hasher, array->getElementType());
            add_expr(hasher, array->getSizeExpr());
            hasher.add(static_cast<std::uint64_t>(array->getSizeModifier()));
            break;
        }

        case Type::DependentSizedExtVector: {
            auto* vector = cast<DependentSizedExtVectorType>(T);
            add_type(hasher, vector->getElementType());
            add_expr(hasher, vector->getSizeExpr());
            break;
        }

        case Type::DependentVector: {
            auto* vector = cast<DependentVectorType>(T);
            add_type(hasher, vector->getElementType());
            add_expr(hasher, vector->getSizeExpr());
            hasher.add(static_cast<std::uint64_t>(vector->getVectorKind()));
            break;
        }

        case Type::Vector:
        case Type::ExtVector: {
            auto* vector = cast<VectorType>(T);
            add_type(hasher, vector->getElementType());
            hasher.add(static_cast<std::uint64_t>(vector->getNumElements()));
            hasher.add(static_cast<std::uint64_t>(vector->getVectorKind()));
            break;
        }

        case Type::ConstantMatrix: {
            auto* matrix = cast<ConstantMatrixType>(T);
            add_type(hasher, matrix->getElementType());
            hasher.add(static_cast<std::uint64_t>(matrix->getNumRows()));
            hasher.add(static_cast<std::uint64_t>(matrix->getNumColumns()));
            break;
        }

        case Type::DependentSizedMatrix: {
            auto* matrix = cast<DependentSizedMatrixType>(T);
            add_type(hasher, matrix->getElementType());
            add_expr(hasher, matrix->getRowExpr());
            add_expr(hasher, matrix->getColumnExpr());
            break;
        }

        case Type::FunctionNoProto:
        case Type::FunctionProto: {
            auto* function = cast<FunctionType>(T);
            add_type(hasher, function->getReturnType());
            auto info = function->getExtInfo();
            hasher.add(static_cast<std::uint64_t>(info.getCC()));
            hasher.add(static_cast<std::uint64_t>(info.getNoReturn()));
            hasher.add(static_cast<std::uint64_t>(info.getProducesResult()));
            hasher.add(static_cast<std::uint64_t>(info.getRegParm()));
            hasher.add(static_cast<std::uint64_t>(info.getNoCallerSavedRegs()));
            hasher.add(static_cast<std::uint64_t>(info.getNoCfCheck()));
            hasher.add(static_cast<std::uint64_t>(info.getCmseNSCall()));

            auto* proto = dyn_cast<FunctionProtoType>(T);
            if(!proto) {
                break;
            }
            hasher.add(static_cast<std::uint64_t>(proto->getNumParams()));
            for(auto parameter: proto->getParamTypes()) {
                add_type(hasher, parameter);
            }
            hasher.add(static_cast<std::uint64_t>(proto->isVariadic()));
            hasher.add(static_cast<std::uint64_t>(proto->getMethodQuals().getAsOpaqueValue()));
            hasher.add(static_cast<std::uint64_t>(proto->getRefQualifier()));
            hasher.add(static_cast<std::uint64_t>(proto->getExceptionSpecType()));
            for(auto exception: proto->exceptions()) {
                add_type(hasher, exception);
            }
            if(proto->getExceptionSpecType() == EST_DependentNoexcept) {
                add_expr(hasher, proto->getNoexceptExpr());
            }
            if(proto->hasExtParameterInfos()) {
                for(auto extra: proto->getExtParameterInfos()) {
                    hasher.add(static_cast<std::uint64_t>(extra.getOpaqueValue()));
                }
            }
            auto effects = proto->getFunctionEffects();
            for(auto effect: effects.effects()) {
                hasher.add(static_cast<std::uint64_t>(effect.kind()));
            }
            for(auto condition: effects.conditions()) {
                add_expr(hasher, condition.getCondition());
            }
            break;
        }

        case Type::UnresolvedUsing: {
            hasher.add(entity(cast<UnresolvedUsingType>(T)->getDecl()));
            break;
        }

        case Type::TypeOfExpr: {
            auto* type_of = cast<TypeOfExprType>(T);
            add_expr(hasher, type_of->getUnderlyingExpr());
            hasher.add(static_cast<std::uint64_t>(type_of->getKind()));
            break;
        }

        case Type::TypeOf: {
            auto* type_of = cast<TypeOfType>(T);
            add_type(hasher, type_of->getUnmodifiedType());
            hasher.add(static_cast<std::uint64_t>(type_of->getKind()));
            break;
        }

        case Type::Decltype: {
            add_expr(hasher, cast<DecltypeType>(T)->getUnderlyingExpr());
            break;
        }

        case Type::UnaryTransform: {
            auto* transform = cast<UnaryTransformType>(T);
            add_type(hasher, transform->getBaseType());
            hasher.add(static_cast<std::uint64_t>(transform->getUTTKind()));
            break;
        }

        case Type::PackIndexing: {
            auto* indexing = cast<PackIndexingType>(T);
            add_type(hasher, indexing->getPattern());
            add_expr(hasher, indexing->getIndexExpr());
            hasher.add(static_cast<std::uint64_t>(indexing->isFullySubstituted()));
            break;
        }

        case Type::Record:
        case Type::Enum:
        case Type::InjectedClassName: {
            hasher.add(entity(cast<TagType>(T)->getDecl()));
            break;
        }

        case Type::TemplateTypeParm: {
            auto* parameter = cast<TemplateTypeParmType>(T);
            hasher.add(static_cast<std::uint64_t>(parameter->getDepth()));
            hasher.add(static_cast<std::uint64_t>(parameter->getIndex()));
            hasher.add(static_cast<std::uint64_t>(parameter->isParameterPack()));
            break;
        }

        case Type::SubstTemplateTypeParmPack:
        case Type::SubstBuiltinTemplatePack: {
            add_template_argument(hasher, cast<SubstPackType>(T)->getArgumentPack());
            break;
        }

        case Type::TemplateSpecialization: {
            auto* specialization = cast<TemplateSpecializationType>(T);
            add_template_name(hasher, specialization->getTemplateName());
            add_template_arguments(hasher, specialization->template_arguments());
            break;
        }

        case Type::DependentName: {
            auto* dependent = cast<DependentNameType>(T);
            add_nested_name_specifier(hasher, dependent->getQualifier());
            hasher.add(dependent->getIdentifier()->getName());
            break;
        }

        case Type::PackExpansion: {
            auto* expansion = cast<PackExpansionType>(T);
            add_type(hasher, expansion->getPattern());
            hasher.add(static_cast<std::uint64_t>(
                expansion->getNumExpansions().toInternalRepresentation()));
            break;
        }

        case Type::Auto: {
            auto* deduced = cast<AutoType>(T);
            hasher.add(static_cast<std::uint64_t>(deduced->getKeyword()));
            hasher.add(static_cast<std::uint64_t>(deduced->isConstrained()));
            if(deduced->isConstrained()) {
                hasher.add(entity(deduced->getTypeConstraintConcept()));
                add_template_arguments(hasher, deduced->getTypeConstraintArguments());
            }
            add_type(hasher, deduced->getDeducedType());
            break;
        }

        case Type::DeducedTemplateSpecialization: {
            auto* deduced = cast<DeducedTemplateSpecializationType>(T);
            add_template_name(hasher, deduced->getTemplateName());
            add_type(hasher, deduced->getDeducedType());
            break;
        }

        case Type::Atomic: {
            add_type(hasher, cast<AtomicType>(T)->getValueType());
            break;
        }

        case Type::Pipe: {
            auto* pipe = cast<PipeType>(T);
            add_type(hasher, pipe->getElementType());
            hasher.add(static_cast<std::uint64_t>(pipe->isReadOnly()));
            break;
        }

        case Type::BitInt: {
            auto* bits = cast<BitIntType>(T);
            hasher.add(static_cast<std::uint64_t>(bits->isUnsigned()));
            hasher.add(static_cast<std::uint64_t>(bits->getNumBits()));
            break;
        }

        case Type::DependentBitInt: {
            auto* bits = cast<DependentBitIntType>(T);
            hasher.add(static_cast<std::uint64_t>(bits->isUnsigned()));
            add_expr(hasher, bits->getNumBitsExpr());
            break;
        }

        case Type::DependentAddressSpace: {
            auto* space = cast<DependentAddressSpaceType>(T);
            add_type(hasher, space->getPointeeType());
            add_expr(hasher, space->getAddrSpaceExpr());
            break;
        }

        /// Objective-C and HLSL types never carry an anonymous entity, so
        /// their printed form is stable enough.
        case Type::ObjCObject:
        case Type::ObjCInterface:
        case Type::ObjCObjectPointer:
        case Type::HLSLAttributedResource:
        case Type::HLSLInlineSpirv: {
            hasher.add(clang::QualType(canonical).getAsString());
            break;
        }

        /// Never canonical.
        case Type::Adjusted:
        case Type::Decayed:
        case Type::Attributed:
        case Type::BTFTagAttributed:
        case Type::CountAttributed:
        case Type::MacroQualified:
        case Type::ObjCTypeParam:
        case Type::Paren:
        case Type::PredefinedSugar:
        case Type::SubstTemplateTypeParm:
        case Type::Typedef:
        case Type::Using: {
            std::unreachable();
        }
    }

    auto result = hasher.finish();
    types[key] = result;
    return result;
}

std::uint64_t EntityTable::expr_hash(const clang::Expr* expr) {
    assert(expr);

    if(auto it = exprs.find(expr); it != exprs.end()) {
        return it->second;
    }

    llvm::FoldingSetNodeID id;
    Leaves leaves(*this, id);
    ExprHasher(id, leaves).Visit(expr);

    llvm::BumpPtrAllocator scratch;
    auto data = id.Intern(scratch);
    auto result = llvm::xxh3_64bits(llvm::StringRef(reinterpret_cast<const char*>(data.getData()),
                                                    data.getSize() * sizeof(unsigned)));
    exprs[expr] = result;
    return result;
}

void EntityTable::add_module(Hasher& hasher, const clang::Decl* decl) {
    /// Partitions attach to their module: a class one partition
    /// forward-declares and another defines is one entity, whichever
    /// declaration a unit reads first.
    if(auto* module = decl->getOwningModuleForLinkage()) {
        hasher.add(Tag::Module);
        hasher.add(module->getPrimaryModuleInterfaceName());
    }
}

void EntityTable::add_context(Hasher& hasher, const clang::Decl* decl) {
    add_module(hasher, decl);

    /// C linkage names one entity across every namespace.
    if(has_c_linkage(decl)) {
        return;
    }

    const clang::DeclContext* context = context_of(decl);
    while(context && !context->isTranslationUnit()) {
        if(llvm::isa<clang::LinkageSpecDecl, clang::ExportDecl>(context)) {
            context = context->getParent();
            continue;
        }
        if(auto* named = llvm::dyn_cast<clang::NamedDecl>(context)) {
            hasher.add(Tag::Context);
            hasher.add(entity(named));
            return;
        }
        /// Requires-expression bodies, blocks and captured statements have
        /// no name; their kind keeps the chain distinct.
        hasher.add(Tag::ContextKind);
        hasher.add(static_cast<std::uint64_t>(llvm::cast<clang::Decl>(context)->getKind()));
        context = context->getParent();
    }
}

void EntityTable::add_self(Hasher& hasher, const clang::NamedDecl* decl) {
    using namespace clang;

    if(is_template_parameter(decl)) {
        hasher.add(Tag::TemplateParameter);
        hasher.add(static_cast<std::uint64_t>(decl->getKind()));
        add_location(hasher, decl->getLocation());
        return;
    }

    /// Block scope: shadowing makes the name insufficient, and two
    /// included files can put the same offset in the same function. A
    /// local class's implicit members all sit at the class's location,
    /// so a function keeps its signature.
    if(decl->getParentFunctionOrMethod() || isa<ParmVarDecl>(decl)) {
        hasher.add(Tag::Local);
        hasher.add(static_cast<std::uint64_t>(decl->getKind()));
        add_declaration_name(hasher, decl->getDeclName());
        add_location(hasher, decl->getLocation());
        if(auto* function = dyn_cast<FunctionDecl>(decl)) {
            add_function(hasher, function);
        }
        return;
    }

    if(auto* ns = dyn_cast<NamespaceDecl>(decl)) {
        if(ns->isAnonymousNamespace()) {
            hasher.add(Tag::AnonymousNamespace);
        } else {
            hasher.add(Tag::Namespace);
            hasher.add(ns->getName());
            hasher.add(static_cast<std::uint64_t>(ns->isInline()));
            /// One an anonymous namespace encloses is its unit's own, like
            /// the names in it: two units' namespaces of one name are two.
            if(needs_path(ns, unit)) {
                add_path(hasher, ns->getLocation());
            }
        }
        return;
    }

    if(auto* tag = dyn_cast<TagDecl>(decl)) {
        hasher.add(tag->isUnion() ? Tag::Union : tag->isEnum() ? Tag::Enum : Tag::Record);
        auto* record = dyn_cast<CXXRecordDecl>(tag);
        if(record && record->isLambda()) {
            hasher.add(Tag::Lambda);
            add_location(hasher, tag->getLocation());
            /// A lambda in an initializer or default argument is copied
            /// into every instantiation of its variable template or
            /// template; the declaration it belongs to tells them apart.
            /// FIXME: a lambda in a template's default argument (`template <class U =
            /// decltype([] {})>`) has no context declaration: the closures each `S<>`
            /// makes hash alike, so `f(S<>)` declared twice is one symbol. Only the
            /// mangling number tells them apart, and it is not stable across units.
            if(auto* owner = dyn_cast_if_present<NamedDecl>(record->getLambdaContextDecl())) {
                hasher.add(entity(owner));
            }
        } else if(tag->getDeclName().isEmpty()) {
            if(auto* typedef_name = tag->getTypedefNameForAnonDecl()) {
                hasher.add(Tag::TypedefName);
                hasher.add(typedef_name->getName());
            } else {
                add_location(hasher, tag->getLocation());
            }
        } else {
            hasher.add(tag->getName());
        }

        if(auto* partial = dyn_cast<ClassTemplatePartialSpecializationDecl>(tag)) {
            add_template_arguments(hasher, partial->getTemplateArgs().asArray());
            add_template_head(hasher, partial->getTemplateParameters());
        } else if(auto* specialization = dyn_cast<ClassTemplateSpecializationDecl>(tag)) {
            add_template_arguments(hasher, specialization->getTemplateArgs().asArray());
        } else if(record) {
            if(auto* described = record->getDescribedClassTemplate()) {
                add_template_head(hasher, described->getTemplateParameters());
            }
        }
    } else if(auto* alias = dyn_cast<TypedefNameDecl>(decl)) {
        hasher.add(Tag::Typedef);
        hasher.add(alias->getName());
        if(auto* type_alias = dyn_cast<TypeAliasDecl>(alias)) {
            if(auto* described = type_alias->getDescribedAliasTemplate()) {
                add_template_head(hasher, described->getTemplateParameters());
            }
        }
        // A header's typedef carries no file (needs_path): two unrelated
        // headers declaring one name in one namespace differ by the type.
        // LIMITATION: so does one typedef whose type a macro picks (`real`
        // a double under one unit's -D, a float under another's): references
        // and renames from one configuration miss the other's uses, as for
        // a function whose signature a macro picks.
        if(alias->getDeclContext()->getRedeclContext()->isFileContext()) {
            add_type(hasher, alias->getUnderlyingType());
        }
    } else if(isa<EnumConstantDecl>(decl)) {
        hasher.add(Tag::Enumerator);
        hasher.add(decl->getName());
    } else if(isa<FieldDecl, MSPropertyDecl>(decl)) {
        hasher.add(Tag::Field);
        if(decl->getDeclName().isEmpty()) {
            add_location(hasher, decl->getLocation());
        } else {
            hasher.add(decl->getName());
        }
    } else if(isa<IndirectFieldDecl>(decl)) {
        hasher.add(Tag::IndirectField);
        hasher.add(decl->getName());
    } else if(auto* variable = dyn_cast<VarDecl>(decl)) {
        hasher.add(Tag::Variable);
        if(variable->getDeclName().isEmpty()) {
            add_location(hasher, variable->getLocation());
        } else {
            hasher.add(variable->getName());
        }
        if(auto* partial = dyn_cast<VarTemplatePartialSpecializationDecl>(variable)) {
            add_template_arguments(hasher, partial->getTemplateArgs().asArray());
            add_template_head(hasher, partial->getTemplateParameters());
        } else if(auto* specialization = dyn_cast<VarTemplateSpecializationDecl>(variable)) {
            add_template_arguments(hasher, specialization->getTemplateArgs().asArray());
        } else if(auto* described = variable->getDescribedVarTemplate()) {
            add_template_head(hasher, described->getTemplateParameters());
        }
    } else if(isa<BindingDecl>(decl)) {
        hasher.add(Tag::Variable);
        hasher.add(decl->getName());
    } else if(auto* function = dyn_cast<FunctionDecl>(decl)) {
        add_function(hasher, function);
    } else if(auto* method = dyn_cast<ObjCMethodDecl>(decl)) {
        add_objc_method(hasher, method->getSelector(), method->isInstanceMethod());
    } else if(auto* property = dyn_cast<ObjCPropertyDecl>(decl)) {
        hasher.add(Tag::Other);
        hasher.add(static_cast<std::uint64_t>(decl->getKind()));
        hasher.add(decl->getName());
        hasher.add(static_cast<std::uint64_t>(property->isClassProperty()));
    } else if(auto* category = dyn_cast<ObjCCategoryDecl>(decl)) {
        /// Two classes' categories may share a name: `NSWindow (SDL)`,
        /// `NSScreen (SDL)`.
        hasher.add(Tag::Other);
        hasher.add(static_cast<std::uint64_t>(decl->getKind()));
        hasher.add(decl->getName());
        if(auto* objc_class = category->getClassInterface()) {
            hasher.add(entity(objc_class));
        }
    } else if(isa<ConceptDecl>(decl)) {
        hasher.add(Tag::Concept);
        hasher.add(decl->getName());
    } else if(isa<BuiltinTemplateDecl>(decl)) {
        hasher.add(Tag::BuiltinTemplate);
        hasher.add(decl->getName());
    } else if(auto* using_decl = dyn_cast<UsingDecl>(decl)) {
        hasher.add(Tag::Using);
        add_nested_name_specifier(hasher, using_decl->getQualifier());
        add_declaration_name(hasher, using_decl->getDeclName());
    } else if(auto* unresolved = dyn_cast<UnresolvedUsingValueDecl>(decl)) {
        hasher.add(Tag::UnresolvedUsing);
        add_nested_name_specifier(hasher, unresolved->getQualifier());
        add_declaration_name(hasher, unresolved->getDeclName());
    } else if(auto* unresolved = dyn_cast<UnresolvedUsingTypenameDecl>(decl)) {
        hasher.add(Tag::UnresolvedUsing);
        add_nested_name_specifier(hasher, unresolved->getQualifier());
        add_declaration_name(hasher, unresolved->getDeclName());
    } else if(auto* using_enum = dyn_cast<UsingEnumDecl>(decl)) {
        hasher.add(Tag::UsingEnum);
        hasher.add(entity(using_enum->getEnumDecl()));
    } else if(auto* directive = dyn_cast<UsingDirectiveDecl>(decl)) {
        hasher.add(Tag::UsingDirective);
        hasher.add(entity(directive->getNominatedNamespace()));
    } else if(isa<NamespaceAliasDecl>(decl)) {
        hasher.add(Tag::NamespaceAlias);
        hasher.add(decl->getName());
    } else if(auto* guid = dyn_cast<MSGuidDecl>(decl)) {
        hasher.add(Tag::Guid);
        auto parts = guid->getParts();
        hasher.add(static_cast<std::uint64_t>(parts.Part1));
        hasher.add(static_cast<std::uint64_t>(parts.Part2));
        hasher.add(static_cast<std::uint64_t>(parts.Part3));
        for(auto byte: parts.Part4And5) {
            hasher.add(static_cast<std::uint64_t>(byte));
        }
    } else if(auto* object = dyn_cast<TemplateParamObjectDecl>(decl)) {
        hasher.add(Tag::TemplateParamObject);
        add_type(hasher, object->getType());
        add_value(hasher, object->getValue());
    } else if(auto* constant = dyn_cast<UnnamedGlobalConstantDecl>(decl)) {
        hasher.add(Tag::UnnamedGlobalConstant);
        add_type(hasher, constant->getType());
        add_value(hasher, constant->getValue());
    } else {
        hasher.add(Tag::Other);
        hasher.add(static_cast<std::uint64_t>(decl->getKind()));
        add_declaration_name(hasher, decl->getDeclName());
    }

    /// A namespace-scope declaration nothing outside the translation unit
    /// can see is one entity per header, not per translation unit: its
    /// first declaration's file tells the copies apart. Judged by linkage,
    /// not visibility: a typedef or namespace alias has no linkage yet is
    /// shared by every unit that includes its header.
    if(needs_path(decl, unit)) {
        add_path(hasher, decl->getLocation());
    }
}

void EntityTable::add_objc_method(Hasher& hasher, clang::Selector selector, bool instance) {
    /// `-count` and `+count` are two methods of one class.
    hasher.add(Tag::Other);
    hasher.add(static_cast<std::uint64_t>(clang::Decl::ObjCMethod));
    add_declaration_name(hasher, clang::DeclarationName(selector));
    hasher.add(static_cast<std::uint64_t>(instance));
}

void EntityTable::add_function(Hasher& hasher, const clang::FunctionDecl* function) {
    using namespace clang;

    if(function->getPrimaryTemplate() && function->getTemplateSpecializationArgs()) {
        hasher.add(Tag::FunctionSpecialization);
        hasher.add(entity(function->getPrimaryTemplate()));
        add_template_arguments(hasher, function->getTemplateSpecializationArgs()->asArray());
        return;
    }

    auto name = function->getDeclName();
    switch(name.getNameKind()) {
        case DeclarationName::CXXConstructorName: {
            hasher.add(Tag::Constructor);
            break;
        }
        case DeclarationName::CXXDestructorName: {
            hasher.add(Tag::Destructor);
            break;
        }
        case DeclarationName::CXXConversionFunctionName: {
            hasher.add(Tag::Conversion);
            add_type(hasher, name.getCXXNameType());
            break;
        }
        case DeclarationName::CXXOperatorName: {
            hasher.add(Tag::Operator);
            hasher.add(static_cast<std::uint64_t>(name.getCXXOverloadedOperator()));
            break;
        }
        case DeclarationName::CXXLiteralOperatorName: {
            hasher.add(Tag::Literal);
            hasher.add(name.getCXXLiteralIdentifier()->getName());
            break;
        }
        case DeclarationName::CXXDeductionGuideName: {
            hasher.add(Tag::DeductionGuide);
            hasher.add(entity(name.getCXXDeductionGuideTemplate()));
            break;
        }
        default: {
            hasher.add(Tag::Function);
            hasher.add(function->getName());
            break;
        }
    }

    /// The type as written: the first declaration's spelling agrees across
    /// translation units, while getType() is rewritten to the deduced
    /// return type in whichever unit defines the function. Neither the
    /// exception specification nor the attributes in ExtInfo (noreturn,
    /// the calling convention) can distinguish two functions of one
    /// name: a redeclaration may add them, and which declaration a unit
    /// sees first depends on its include order. Nor can any type tell
    /// two C-linkage functions of one name apart: `int f();` and
    /// `int f(void);` declare one function, and a C and a C++ unit read
    /// one prototype with different types where C's `wchar_t` is a
    /// typedef.
    if(!has_c_linkage(function) || function->hasAttr<OverloadableAttr>()) {
        auto* written = function->getTypeSourceInfo();
        QualType type = written ? written->getType() : function->getType();
        if(type->getAs<FunctionProtoType>()) {
            type = unit.context().getFunctionTypeWithExceptionSpec(
                type,
                FunctionProtoType::ExceptionSpecInfo());
        }
        if(auto* function_type = type->getAs<FunctionType>()) {
            type =
                QualType(unit.context().adjustFunctionType(function_type, FunctionType::ExtInfo()),
                         0);
        }
        add_type(hasher, type);
    }

    if(auto* method = dyn_cast<CXXMethodDecl>(function)) {
        hasher.add(static_cast<std::uint64_t>(method->isExplicitObjectMemberFunction()));
    }

    add_expr(hasher, function->getTrailingRequiresClause().ConstraintExpr);

    if(function->isMultiVersion()) {
        if(auto* target = function->getAttr<TargetAttr>()) {
            hasher.add(target->getFeaturesStr());
        }
        if(auto* version = function->getAttr<TargetVersionAttr>()) {
            hasher.add(version->getNamesStr());
        }
        if(auto* specific = function->getAttr<CPUSpecificAttr>()) {
            for(auto* cpu: specific->cpus()) {
                hasher.add(cpu->getName());
            }
        }
    }

    if(auto* described = function->getDescribedFunctionTemplate()) {
        add_template_head(hasher, described->getTemplateParameters());
    }

    if(function->isMemberLikeConstrainedFriend()) {
        hasher.add(entity(cast<CXXRecordDecl>(function->getLexicalDeclContext())));
    }
}

void EntityTable::add_location(Hasher& hasher, clang::SourceLocation location) {
    hasher.add(Tag::Location);
    if(location.isInvalid()) {
        return;
    }
    auto position = unit.produced_at(location);
    if(unit.is_builtin_file(position.file)) {
        hasher.add(llvm::StringRef());
        hasher.add(static_cast<std::uint64_t>(position.offset));
    } else {
        add_place(hasher, position);
    }
    if(location.isMacroID()) {
        hasher.add(macro_history(location));
    }
}

/// Under the expansion, each level of macro nesting adds where its token
/// is spelled: one expansion can spell several declarations, a macro
/// invoked twice inside another macro's body spells the same tokens from
/// two places, and so does an argument the body uses twice, which is why
/// the walk follows expansions rather than macro callers. A pre-expanded
/// argument is spelled inside its own expansion, whose history stands for
/// that level. A name pasted with `##` is spelled in the scratch buffer,
/// whose offsets depend on how many pastes the unit did before: that
/// level is left out.
///
/// A level's history is the hash of its spelling and its parent's history,
/// each location hashed once: a macro that rescans its output pass after
/// pass (a `MAP` under an `EVAL`) reaches the same levels along
/// exponentially many paths, and its chains run as deep as its passes.
std::uint64_t EntityTable::macro_history(clang::SourceLocation location) {
    llvm::SmallVector<clang::SourceLocation> pending{location};
    while(!pending.empty()) {
        auto level = pending.back();
        if(histories.contains(level)) {
            pending.pop_back();
            continue;
        }
        auto expansion = unit.expansion_level(level);
        auto spelling = expansion.spelling;
        auto parent = expansion.start;
        auto waiting = pending.size();
        for(auto next: {spelling, parent}) {
            if(next.isMacroID() && !histories.contains(next)) {
                pending.push_back(next);
            }
        }
        if(pending.size() != waiting) {
            continue;
        }

        Hasher hasher;
        if(spelling.isMacroID()) {
            hasher.add(histories.lookup(spelling));
        } else {
            auto position = unit.written_at(spelling);
            hasher.add(static_cast<std::uint64_t>(
                unit.is_builtin_file(position.file) ? 0 : source_of(position).offset));
        }
        if(parent.isMacroID()) {
            hasher.add(histories.lookup(parent));
        }
        histories.try_emplace(level, hasher.finish());
        pending.pop_back();
    }
    return histories.lookup(location);
}

void EntityTable::add_path(Hasher& hasher, clang::SourceLocation location) {
    hasher.add(Tag::Path);
    if(location.isInvalid()) {
        return;
    }
    auto fid = unit.produced_at(location).file;
    if(unit.is_builtin_file(fid)) {
        hasher.add(llvm::StringRef());
        return;
    }
    llvm::SmallString<256> storage;
    hasher.add(path::portable(unit.file_path(fid), unit.project_root(), storage));
}

void EntityTable::add_place(Hasher& hasher, FileOffset position) {
    auto source = source_of(position);
    llvm::SmallString<256> storage;
    hasher.add(path::portable(source.path, unit.project_root(), storage));
    hasher.add(static_cast<std::uint64_t>(source.offset));
}

SourceOffset EntityTable::source_of(FileOffset position) {
    auto source = unit.source_of(position);
    assert(source && "an entity spelled in text a header context added");
    return *source;
}

void EntityTable::add_declaration_name(Hasher& hasher, clang::DeclarationName name) {
    using namespace clang;

    hasher.add(Tag::Name);
    hasher.add(static_cast<std::uint64_t>(name.getNameKind()));
    switch(name.getNameKind()) {
        case DeclarationName::Identifier: {
            if(auto* identifier = name.getAsIdentifierInfo()) {
                hasher.add(identifier->getName());
            }
            break;
        }
        case DeclarationName::ObjCZeroArgSelector:
        case DeclarationName::ObjCOneArgSelector:
        case DeclarationName::ObjCMultiArgSelector: {
            hasher.add(name.getObjCSelector().getAsString());
            break;
        }
        case DeclarationName::CXXConstructorName:
        case DeclarationName::CXXDestructorName:
        case DeclarationName::CXXConversionFunctionName: {
            add_type(hasher, name.getCXXNameType());
            break;
        }
        case DeclarationName::CXXOperatorName: {
            hasher.add(static_cast<std::uint64_t>(name.getCXXOverloadedOperator()));
            break;
        }
        case DeclarationName::CXXLiteralOperatorName: {
            hasher.add(name.getCXXLiteralIdentifier()->getName());
            break;
        }
        case DeclarationName::CXXDeductionGuideName: {
            hasher.add(entity(name.getCXXDeductionGuideTemplate()));
            break;
        }
        case DeclarationName::CXXUsingDirective: {
            break;
        }
    }
}

void EntityTable::add_type(Hasher& hasher, clang::QualType type) {
    hasher.add(Tag::Type);
    hasher.add(type_hash(type));
}

void EntityTable::add_expr(Hasher& hasher, const clang::Expr* expr) {
    hasher.add(Tag::Expr);
    hasher.add(static_cast<std::uint64_t>(expr != nullptr));
    if(expr) {
        hasher.add(expr_hash(expr));
    }
}

void EntityTable::add_nested_name_specifier(Hasher& hasher, clang::NestedNameSpecifier specifier) {
    using namespace clang;

    specifier = specifier.getCanonical();
    hasher.add(Tag::NestedNameSpecifier);
    hasher.add(static_cast<std::uint64_t>(specifier.getKind()));
    switch(specifier.getKind()) {
        case NestedNameSpecifier::Kind::Null:
        case NestedNameSpecifier::Kind::Global: {
            break;
        }
        case NestedNameSpecifier::Kind::Namespace: {
            auto [ns, prefix] = specifier.getAsNamespaceAndPrefix();
            hasher.add(entity(ns));
            add_nested_name_specifier(hasher, prefix);
            break;
        }
        case NestedNameSpecifier::Kind::Type: {
            add_type(hasher, QualType(specifier.getAsType(), 0));
            break;
        }
        case NestedNameSpecifier::Kind::MicrosoftSuper: {
            hasher.add(entity(specifier.getAsMicrosoftSuper()));
            break;
        }
    }
}

void EntityTable::add_template_name(Hasher& hasher, clang::TemplateName name) {
    using namespace clang;

    /// Canonical, as clang profiles it: a qualified or using-introduced
    /// spelling of the same template is the same name. Unresolved sets
    /// have no canonical form.
    if(name.getKind() != TemplateName::OverloadedTemplate &&
       name.getKind() != TemplateName::AssumedTemplate) {
        name = unit.context().getCanonicalTemplateName(name);
    }

    hasher.add(Tag::TemplateName);
    hasher.add(static_cast<std::uint64_t>(name.getKind()));
    switch(name.getKind()) {
        case TemplateName::Template: {
            auto* decl = name.getAsTemplateDecl();
            if(auto* parameter = dyn_cast<TemplateTemplateParmDecl>(decl)) {
                hasher.add(static_cast<std::uint64_t>(parameter->getDepth()));
                hasher.add(static_cast<std::uint64_t>(parameter->getIndex()));
                hasher.add(static_cast<std::uint64_t>(parameter->isParameterPack()));
            } else {
                hasher.add(entity(decl));
            }
            break;
        }
        case TemplateName::QualifiedTemplate: {
            add_template_name(hasher, name.getAsQualifiedTemplateName()->getUnderlyingTemplate());
            break;
        }
        case TemplateName::UsingTemplate: {
            hasher.add(entity(name.getAsUsingShadowDecl()->getTargetDecl()));
            break;
        }
        case TemplateName::SubstTemplateTemplateParm: {
            add_template_name(hasher, name.getAsSubstTemplateTemplateParm()->getReplacement());
            break;
        }
        case TemplateName::SubstTemplateTemplateParmPack: {
            add_template_argument(hasher,
                                  name.getAsSubstTemplateTemplateParmPack()->getArgumentPack());
            break;
        }
        case TemplateName::DependentTemplate: {
            auto* dependent = name.getAsDependentTemplateName();
            add_nested_name_specifier(hasher, dependent->getQualifier());
            auto identifier_or_operator = dependent->getName();
            if(auto* identifier = identifier_or_operator.getIdentifier()) {
                hasher.add(identifier->getName());
            } else {
                hasher.add(static_cast<std::uint64_t>(identifier_or_operator.getOperator()));
            }
            break;
        }
        case TemplateName::OverloadedTemplate: {
            for(auto* decl: *name.getAsOverloadedTemplate()) {
                hasher.add(entity(decl));
            }
            break;
        }
        case TemplateName::AssumedTemplate: {
            add_declaration_name(hasher, name.getAsAssumedTemplateName()->getDeclName());
            break;
        }
        case TemplateName::DeducedTemplate: {
            auto* deduced = name.getAsDeducedTemplateName();
            add_template_name(hasher, deduced->getUnderlying());
            auto defaults = deduced->getDefaultArguments();
            hasher.add(static_cast<std::uint64_t>(defaults.StartPos));
            add_template_arguments(hasher, defaults.Args);
            break;
        }
    }
}

void EntityTable::add_template_argument(Hasher& hasher, const clang::TemplateArgument& argument) {
    using namespace clang;

    hasher.add(Tag::TemplateArgument);
    hasher.add(static_cast<std::uint64_t>(argument.getKind()));
    switch(argument.getKind()) {
        case TemplateArgument::Null: {
            break;
        }
        case TemplateArgument::Type: {
            add_type(hasher, argument.getAsType());
            break;
        }
        case TemplateArgument::Declaration: {
            add_type(hasher, argument.getParamTypeForDecl());
            hasher.add(entity(argument.getAsDecl()));
            break;
        }
        case TemplateArgument::NullPtr: {
            add_type(hasher, argument.getNullPtrType());
            break;
        }
        case TemplateArgument::Integral: {
            add_type(hasher, argument.getIntegralType());
            hasher.add(argument.getAsIntegral());
            break;
        }
        case TemplateArgument::StructuralValue: {
            add_type(hasher, argument.getStructuralValueType());
            add_value(hasher, argument.getAsStructuralValue());
            break;
        }
        case TemplateArgument::Template: {
            add_template_name(hasher, argument.getAsTemplate());
            break;
        }
        case TemplateArgument::TemplateExpansion: {
            add_template_name(hasher, argument.getAsTemplateOrTemplatePattern());
            hasher.add(static_cast<std::uint64_t>(
                argument.getNumTemplateExpansions().toInternalRepresentation()));
            break;
        }
        case TemplateArgument::Expression: {
            add_expr(hasher, argument.getAsExpr());
            break;
        }
        case TemplateArgument::Pack: {
            add_template_arguments(hasher, argument.pack_elements());
            break;
        }
    }
}

void EntityTable::add_template_arguments(Hasher& hasher,
                                         llvm::ArrayRef<clang::TemplateArgument> arguments) {
    hasher.add(static_cast<std::uint64_t>(arguments.size()));
    for(auto& argument: arguments) {
        add_template_argument(hasher, argument);
    }
}

void EntityTable::add_template_head(Hasher& hasher,
                                    const clang::TemplateParameterList* parameters) {
    using namespace clang;

    hasher.add(Tag::TemplateHead);
    hasher.add(static_cast<std::uint64_t>(parameters->size()));
    for(auto* parameter: *parameters) {
        hasher.add(static_cast<std::uint64_t>(parameter->getKind()));
        if(auto* type_parameter = dyn_cast<TemplateTypeParmDecl>(parameter)) {
            hasher.add(static_cast<std::uint64_t>(type_parameter->isParameterPack()));
            auto* constraint = type_parameter->getTypeConstraint();
            add_expr(hasher, constraint ? constraint->getImmediatelyDeclaredConstraint() : nullptr);
        } else if(auto* value_parameter = dyn_cast<NonTypeTemplateParmDecl>(parameter)) {
            hasher.add(static_cast<std::uint64_t>(value_parameter->isParameterPack()));
            add_type(hasher, value_parameter->getType());
            add_expr(hasher, value_parameter->getPlaceholderTypeConstraint());
        } else {
            auto* template_parameter = cast<TemplateTemplateParmDecl>(parameter);
            hasher.add(static_cast<std::uint64_t>(template_parameter->isParameterPack()));
            add_template_head(hasher, template_parameter->getTemplateParameters());
        }
    }
    add_expr(hasher, parameters->getRequiresClause());
}

void EntityTable::add_value(Hasher& hasher, const clang::APValue& value) {
    using namespace clang;

    hasher.add(Tag::Value);
    hasher.add(static_cast<std::uint64_t>(value.getKind()));
    switch(value.getKind()) {
        case APValue::None:
        case APValue::Indeterminate: {
            break;
        }
        case APValue::Int: {
            hasher.add(value.getInt());
            break;
        }
        case APValue::Float: {
            hasher.add(value.getFloat());
            break;
        }
        case APValue::FixedPoint: {
            auto fixed = value.getFixedPoint();
            hasher.add(fixed.getValue());
            hasher.add(static_cast<std::uint64_t>(fixed.getScale()));
            break;
        }
        case APValue::ComplexInt: {
            hasher.add(value.getComplexIntReal());
            hasher.add(value.getComplexIntImag());
            break;
        }
        case APValue::ComplexFloat: {
            hasher.add(value.getComplexFloatReal());
            hasher.add(value.getComplexFloatImag());
            break;
        }
        case APValue::LValue: {
            auto base = value.getLValueBase();
            if(base.isNull()) {
                hasher.add(Tag::Null);
            } else if(auto* decl = base.dyn_cast<const ValueDecl*>()) {
                hasher.add(entity(decl));
            } else if(auto* expr = base.dyn_cast<const Expr*>()) {
                add_expr(hasher, expr);
            } else if(base.is<TypeInfoLValue>()) {
                add_type(hasher, base.getTypeInfoType());
            } else {
                hasher.add(static_cast<std::uint64_t>(base.get<DynamicAllocLValue>().getIndex()));
                add_type(hasher, base.getDynamicAllocType());
            }
            hasher.add(static_cast<std::uint64_t>(value.getLValueOffset().getQuantity()));
            hasher.add(static_cast<std::uint64_t>(value.isNullPointer()));
            hasher.add(static_cast<std::uint64_t>(value.isLValueOnePastTheEnd()));
            hasher.add(static_cast<std::uint64_t>(value.hasLValuePath()));
            if(!value.hasLValuePath()) {
                break;
            }
            /// The path alternates between array indices and subobject
            /// declarations; only the type being walked tells which.
            QualType so_far = base.getType();
            for(auto entry: value.getLValuePath()) {
                if(auto* array = so_far->getAsArrayTypeUnsafe()) {
                    hasher.add(static_cast<std::uint64_t>(entry.getAsArrayIndex()));
                    so_far = array->getElementType();
                    continue;
                }
                if(auto* complex = so_far->getAs<ComplexType>()) {
                    hasher.add(static_cast<std::uint64_t>(entry.getAsArrayIndex()));
                    so_far = complex->getElementType();
                    continue;
                }
                auto member = entry.getAsBaseOrMember();
                auto* named = cast<NamedDecl>(member.getPointer());
                hasher.add(entity(named));
                hasher.add(static_cast<std::uint64_t>(member.getInt()));
                if(auto* field = dyn_cast<FieldDecl>(named)) {
                    so_far = field->getType();
                } else {
                    so_far = unit.context().getCanonicalTagType(cast<CXXRecordDecl>(named));
                }
            }
            break;
        }
        case APValue::Vector: {
            hasher.add(static_cast<std::uint64_t>(value.getVectorLength()));
            for(unsigned i = 0; i < value.getVectorLength(); i += 1) {
                add_value(hasher, value.getVectorElt(i));
            }
            break;
        }
        case APValue::Array: {
            /// Trailing elements equal to the filler count as filler, so the
            /// hash does not depend on whether clang stored the value
            /// expanded; the layout mirrors APValue::Profile.
            unsigned size = value.getArraySize();
            hasher.add(static_cast<std::uint64_t>(size));
            if(size == 0) {
                break;
            }
            auto hash_of = [&](const APValue& element) {
                Hasher sub;
                add_value(sub, element);
                return sub.finish();
            };
            unsigned n = value.getArrayInitializedElts();
            auto filler = hash_of(value.hasArrayFiller() ? value.getArrayFiller()
                                                         : value.getArrayInitializedElt(n - 1));
            hasher.add(filler);
            unsigned fillers = size - n;
            while(true) {
                if(n == 0) {
                    hasher.add(static_cast<std::uint64_t>(fillers));
                    break;
                }
                if(n != size) {
                    auto element = hash_of(value.getArrayInitializedElt(n - 1));
                    if(element != filler) {
                        hasher.add(static_cast<std::uint64_t>(fillers));
                        hasher.add(element);
                        n -= 1;
                        break;
                    }
                }
                fillers += 1;
                n -= 1;
            }
            for(; n != 0; n -= 1) {
                hasher.add(hash_of(value.getArrayInitializedElt(n - 1)));
            }
            break;
        }
        case APValue::Struct: {
            hasher.add(static_cast<std::uint64_t>(value.getStructNumBases()));
            for(unsigned i = 0; i < value.getStructNumBases(); i += 1) {
                add_value(hasher, value.getStructBase(i));
            }
            hasher.add(static_cast<std::uint64_t>(value.getStructNumFields()));
            for(unsigned i = 0; i < value.getStructNumFields(); i += 1) {
                add_value(hasher, value.getStructField(i));
            }
            break;
        }
        case APValue::Union: {
            if(auto* field = value.getUnionField()) {
                hasher.add(entity(field));
                add_value(hasher, value.getUnionValue());
            }
            break;
        }
        case APValue::MemberPointer: {
            if(auto* member = value.getMemberPointerDecl()) {
                hasher.add(entity(member));
            }
            hasher.add(static_cast<std::uint64_t>(value.isMemberPointerToDerivedMember()));
            for(auto* record: value.getMemberPointerPath()) {
                hasher.add(entity(record));
            }
            break;
        }
        case APValue::AddrLabelDiff: {
            add_expr(hasher, value.getAddrLabelDiffLHS());
            add_expr(hasher, value.getAddrLabelDiffRHS());
            break;
        }
    }
}

}  // namespace clice
