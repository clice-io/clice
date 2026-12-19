module clice;

import :semantic.template_resolver;
import :semantic.semantics;
import :unittests.utils.tester;

namespace clice::testing {

namespace {

/// The nodes of a unit the cases ask the resolver about, gathered in one
/// traversal. Every RecursiveASTVisitor a file instantiates adds seconds to
/// its compile: the file has this one.
struct Nodes : clang::RecursiveASTVisitor<Nodes> {
    llvm::SmallVector<const clang::NamedDecl*> decls;

    llvm::SmallVector<const clang::CallExpr*> calls;

    llvm::SmallVector<const clang::CXXDependentScopeMemberExpr*> members;

    llvm::SmallVector<const clang::DependentScopeDeclRefExpr*> qualified;

    explicit Nodes(clang::ASTContext& context) {
        TraverseAST(context);
    }

    bool VisitNamedDecl(const clang::NamedDecl* decl) {
        decls.push_back(decl);
        return true;
    }

    bool VisitCallExpr(const clang::CallExpr* expr) {
        calls.push_back(expr);
        return true;
    }

    bool VisitCXXDependentScopeMemberExpr(const clang::CXXDependentScopeMemberExpr* expr) {
        members.push_back(expr);
        return true;
    }

    bool VisitDependentScopeDeclRefExpr(const clang::DependentScopeDeclRefExpr* expr) {
        qualified.push_back(expr);
        return true;
    }

    /// The last declaration of kind `Decl` named `name`.
    template <typename Decl>
    const Decl* named(llvm::StringRef name) const {
        for(auto* decl: llvm::reverse(decls)) {
            auto* found = llvm::dyn_cast<Decl>(decl);
            if(found && found->getIdentifier() && found->getName() == name) {
                return found;
            }
        }
        return nullptr;
    }

    /// The last call whose callee is a `Callee`.
    template <typename Callee>
    const clang::CallExpr* call_through() const {
        for(auto* call: llvm::reverse(calls)) {
            if(llvm::isa<Callee>(call->getCallee()->IgnoreParenImpCasts())) {
                return call;
            }
        }
        return nullptr;
    }
};

/// Feed every dependent typedef and dependent name of the unit to its
/// resolver; how many there were.
unsigned scan(CompilationUnit& unit) {
    Nodes nodes(unit.context());
    auto& resolver = unit.get<types::TemplateResolver>();
    unsigned visited = 0;
    for(auto* decl: nodes.decls) {
        auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(decl);
        auto type = alias ? alias->getUnderlyingType() : clang::QualType();
        if(!type.isNull() && type->isDependentType()) {
            resolver.resolve(type);
            visited += 1;
        }
    }
    for(auto* member: nodes.members) {
        resolver.lookup(member);
        visited += 1;
    }
    for(auto* name: nodes.qualified) {
        resolver.lookup(name);
        visited += 1;
    }
    return visited;
}

auto resolved_aliases(CompilationUnit& unit) {
    return [nodes = Nodes(unit.context()),
            &resolver = unit.get<types::TemplateResolver>()](llvm::StringRef name) {
        auto* alias = nodes.named<clang::TypedefNameDecl>(name);
        ZASSERT(alias);
        return resolver.resolve(alias->getUnderlyingType()).getCanonicalType();
    };
}

ZEST_SUITE(TemplateResolver, Tester) {

ZEST_CASE(ReflectedMembers) {
    add_focus("main.cpp", R"cpp(
        struct Row { int count; long price; };
        struct Extended : Row { short count; };
        struct Other { short count; };
        using Info = decltype(^^int);
        consteval Info field_type(Info field) { return __builtin_meta_type_of(field); }
        template<class T, unsigned I, class Tag> struct Select {
            static constexpr auto field = __builtin_meta_nonstatic_data_member_at(^^T, I + 1);
            using result = typename [:field_type(field):];
            using first = typename [:__builtin_meta_type_of(^^T::count):];
        };
        template<auto Field, class Tag> struct Element {
            using result = typename [:__builtin_meta_remove_cvref(__builtin_meta_type_of(Field)):];
        };
        template<bool Price, class Tag> struct Chosen {
            using result = typename [:field_type(Price ? ^^Row::price : ^^Row::count):];
        };
        struct Line { const Row& row; };
        template<class T> using Pointer = T*;
        template<auto Family, class Tag> struct Storage {
            using handle = typename [:Family:]<Row>;
        };
        inline Row current;
        inline constexpr long limit = 42;
        template<auto Object, class Tag> struct View {
            using value = decltype([:Object:]);
        };
        template<auto Type, auto Field, class Tag>
        struct Column {
            using record = typename [:Type:];
            static record row;
            using result = decltype(row.[:Field:]);
        };
        template<class Tag> struct Report {
            using quantity = typename Column<^^Row, ^^Row::count, Tag>::result;
            using inherited = typename Column<^^Extended, ^^Row::count, Tag>::result;
            using unrelated = typename Column<^^Other, ^^Row::count, Tag>::result;
            using cost = typename Column<^^Row, ^^Row::price, Tag>::result;
            using source = typename Column<^^Row, ^^Row::price, Tag>::record;
            using pointer = typename Storage<^^Pointer, Tag>::handle;
            using value = typename View<^^current, Tag>::value;
            using object = typename View<__builtin_meta_object_of(^^current), Tag>::value;
            using constant = typename View<__builtin_meta_constant_of(^^limit), Tag>::value;
            using indexed = typename Select<Row, 0, Tag>::result;
            using named = typename Select<Row, 0, Tag>::first;
            using element = typename Element<^^Line::row, Tag>::result;
            using selected = typename Chosen<true, Tag>::result;
            using alternate = typename Chosen<false, Tag>::result;
        };
    )cpp");
    prepare("-std=c++26");
    params.input.arguments.push_back("-freflection");
    ZASSERT(try_compile());
    auto& context = unit->context();
    ZASSERT(!context.getDiagnostics().hasErrorOccurred());
    auto resolved = resolved_aliases(*unit);
    ZEXPECT(resolved("quantity") == context.IntTy);
    ZEXPECT(resolved("inherited") == context.IntTy);
    ZEXPECT(resolved("unrelated")->isDependentType());
    ZEXPECT(resolved("cost") == context.LongTy);
    ZASSERT(resolved("source")->getAsCXXRecordDecl());
    ZEXPECT(resolved("source")->getAsCXXRecordDecl()->getName() == "Row");
    ZEXPECT(resolved("pointer") == context.getPointerType(resolved("source")));
    ZEXPECT(resolved("value") == resolved("source"));
    ZEXPECT(resolved("object") == resolved("source"));
    ZEXPECT(resolved("constant") == context.LongTy);
    ZEXPECT(resolved("indexed") == context.LongTy);
    ZEXPECT(resolved("named") == context.IntTy);
    ZEXPECT(resolved("element") == resolved("source"));
    ZEXPECT(resolved("selected") == context.LongTy);
    ZEXPECT(resolved("alternate") == context.IntTy);
}

ZEST_CASE(ReflectedSelection) {
    add_focus("main.cpp", R"cpp(
        using Info = decltype(^^int);
        struct Row { int quantity; long price; };
        consteval Info select(Info field) { return __builtin_meta_type_of(field); }
        consteval Info select(unsigned, Info type = ^^Row) { return type; }
        template<auto Key, class Tag> struct Projection {
            using result = typename [:select(Key):];
        };
        template<class RowType, unsigned Index, class Tag> struct View {
            static constexpr Info columns[] = {^^RowType::price, ^^RowType::quantity};
            using type = typename [:select(columns[Index]):];
        };
        template<class RowType, class Tag, Info Field = ^^RowType::quantity>
        struct Default {
            using type = typename Projection<Field, Tag>::result;
        };
        template<Info Value, class Tag> struct ValueType {
            using type = typename [:__builtin_meta_is_type(Value) ? Value : select(Value):];
        };
        template<class T, class Tag> struct Width {
            using type = typename [:^^T == ^^long ? ^^int : ^^short:];
        };
        template<auto Source, auto Target, class Tag> struct Conversion {
            using type = typename [:Source == Target ? ^^void : select(Target):];
        };
        template<class Tag, Info... Members> struct Columns {
            using last = typename [:select(Members...[sizeof...(Members) - 1]):];
        };
        template<unsigned I, class Tag, class... Ts> struct Types {
            using element = typename [:^^Ts...[I]:];
            static constexpr Info rows[] = {^^Ts..., ^^short};
            using selected = typename [:rows[I]:];
        };
        template<class T> inline constexpr Info key = ^^T::quantity;
        template<class T> inline constexpr Info key<T*> = ^^T::price;
        template<> inline constexpr Info key<Row*> = ^^Row::quantity;
        struct Item { short quantity; long price; };
        template<auto Member> consteval Info column_type() {
            return __builtin_meta_type_of(Member);
        }
        template<class T, class Tag> struct Key {
            using result = typename [:select(key<T>):];
            using forwarded = typename [:column_type<key<T>>():];
        };
        template<class Tag, unsigned I, class... Pending> struct Query {
            using price = typename Projection<^^Row::price, Tag>::result;
            using row = typename Projection<1u, Tag>::result;
            using first = typename View<Row, 0, Tag>::type;
            using second = typename View<Row, 1, Tag>::type;
            using missing = typename View<Row, 2, Tag>::type;
            using undecided = typename View<Row, I, Tag>::type;
            using fallback = typename Default<Row, Tag>::type;
            using from_type = typename ValueType<^^int, Tag>::type;
            using from_member = typename ValueType<^^Row::price, Tag>::type;
            using narrow = typename Width<long, Tag>::type;
            using other = typename Width<int, Tag>::type;
            using identity = typename Conversion<^^Row::price, ^^Row::price, Tag>::type;
            using converted = typename Conversion<^^Row::quantity, ^^Row::price, Tag>::type;
            using tail = typename Columns<Tag, ^^Row::quantity, ^^Row::price>::last;
            using packed = typename Types<1, Tag, long, int>::element;
            using empty = typename Columns<Tag>::last;
            using pending = typename Types<I, Tag, long, int>::element;
            using expanded = typename Types<1, Tag, int, long>::selected;
            using trailing = typename Types<2, Tag, int, long>::selected;
            using no_rows = typename Types<0, Tag>::selected;
            using unknown = typename Types<1, Tag, Pending...>::selected;
            using regular = typename Key<Item, Tag>::result;
            using partial = typename Key<Item*, Tag>::result;
            using special = typename Key<Row*, Tag>::result;
            using by_key = typename Key<Item*, Tag>::forwarded;
            using by_override = typename Key<Row*, Tag>::forwarded;
        };
    )cpp");
    prepare("-std=c++26");
    params.input.arguments.push_back("-freflection");
    ZASSERT(try_compile());
    auto& context = unit->context();
    ZASSERT(!context.getDiagnostics().hasErrorOccurred());
    auto resolved = resolved_aliases(*unit);
    ZEXPECT(resolved("price") == context.LongTy);
    auto* row = resolved("row")->getAsCXXRecordDecl();
    ZASSERT(row);
    ZEXPECT(row->getName() == "Row");
    ZEXPECT(resolved("first") == context.LongTy);
    ZEXPECT(resolved("second") == context.IntTy);
    ZEXPECT(resolved("missing")->isDependentType());
    ZEXPECT(resolved("undecided")->isDependentType());
    ZEXPECT(resolved("fallback") == context.IntTy);
    ZEXPECT(resolved("from_type") == context.IntTy);
    ZEXPECT(resolved("from_member") == context.LongTy);
    ZEXPECT(resolved("narrow") == context.IntTy);
    ZEXPECT(resolved("other") == context.ShortTy);
    ZEXPECT(resolved("identity") == context.VoidTy);
    ZEXPECT(resolved("converted") == context.LongTy);
    ZEXPECT(resolved("tail") == context.LongTy);
    ZEXPECT(resolved("packed") == context.IntTy);
    ZEXPECT(resolved("empty")->isDependentType());
    ZEXPECT(resolved("pending")->isDependentType());
    ZEXPECT(resolved("expanded") == context.LongTy);
    ZEXPECT(resolved("trailing") == context.ShortTy);
    ZEXPECT(resolved("no_rows") == context.ShortTy);
    ZEXPECT(resolved("unknown")->isDependentType());
    ZEXPECT(resolved("regular") == context.ShortTy);
    ZEXPECT(resolved("partial") == context.LongTy);
    ZEXPECT(resolved("special") == context.IntTy);
    ZEXPECT(resolved("by_key") == context.LongTy);
    ZEXPECT(resolved("by_override") == context.IntTy);
}

ZEST_CASE(ReflectedNames) {
    add_focus("main.cpp", R"cpp(
        template<class T> struct Box { using value_type = T; };
        struct Catalog {
            struct Entry {};
            template<class T> using View = const T*;
            static int lookup(int);
            static long lookup(long);
        };
        template<class T, class Tag> struct Schema {
            using nested = typename [:^^T::Entry:];
            using element = typename [:^^T::value_type:];
            using view = typename [:^^T::template View<long>:];
            using box = typename [:^^T::template Box<int>:];
            using method = typename [:__builtin_meta_type_of(^^T::lookup):];
        };
        using Target = Box<int>;
        template<class Tag> struct Query {
            using entry = typename Schema<Catalog, Tag>::nested;
            using item = typename Schema<Box<long>, Tag>::element;
            using pointer = typename Schema<Catalog, Tag>::view;
            using rebound = typename Schema<Box<long>, Tag>::box;
            using ambiguous = typename Schema<Catalog, Tag>::method;
        };
    )cpp");
    prepare("-std=c++26");
    params.input.arguments.push_back("-freflection");
    ZASSERT(try_compile());
    auto& context = unit->context();
    ZASSERT(!context.getDiagnostics().hasErrorOccurred());
    auto resolved = resolved_aliases(*unit);
    auto* entry = resolved("entry")->getAsCXXRecordDecl();
    ZASSERT(entry);
    ZEXPECT(entry->getName() == "Entry");
    ZEXPECT(resolved("item") == context.LongTy);
    ZEXPECT(resolved("pointer") == context.getPointerType(context.LongTy.withConst()));
    ZEXPECT(resolved("rebound") == resolved("Target"));
    ZEXPECT(resolved("ambiguous")->isDependentType());
}

ZEST_CASE(ReflectedFunctions) {
    add_focus("main.cpp", R"cpp(
        using Info = decltype(^^int);
        struct Row { short quantity; long price; };
        template<class T, unsigned Offset = 0> consteval auto column(unsigned index) {
            constexpr Info row = ^^T;
            return __builtin_meta_nonstatic_data_member_at(row, index + Offset);
        }
        template<class T, bool Price = false> consteval Info choose() {
            if constexpr (__builtin_meta_is_type(^^T)) {
                if constexpr (Price)
                    return column<T, 1>(0);
            }
            return column<T>(0);
        }
        template<unsigned N> consteval Info select(Info type) {
            if constexpr (N == 0)
                return type;
            else
                return select<N - 1>(N == 1 ? ^^short : ^^long);
        }
        template<class T> consteval Info field_type(unsigned index) {
            const auto quantity = ^^T::quantity;
            if (index == 0)
                return __builtin_meta_type_of(quantity);
            if (index == 1)
                return __builtin_meta_type_of(^^T::price);
            return ^^void;
        }
        template<class T> consteval Info normalize(Info field) {
            return __builtin_meta_type_of(field);
        }
        template<> consteval Info normalize<int>(Info) {
            return ^^int;
        }
        template<Info Item> requires (__builtin_meta_is_type(Item))
        consteval Info describe() { return __builtin_meta_remove_cvref(Item); }
        template<Info Item> requires (!__builtin_meta_is_type(Item))
        consteval Info describe() { return __builtin_meta_type_of(Item); }
        template<Info Item> requires (__builtin_meta_is_type(Item))
        consteval Info only_type() { return ^^int; }
        template<Info Item, class Tag> struct Description {
            using result = typename [:describe<Item>():];
            using checked = typename [:only_type<Item>():];
        };
        template<Info... Fields> consteval Info last_type() {
            return __builtin_meta_type_of(Fields...[sizeof...(Fields) - 1]);
        }
        template<class Tag, class... Rows> struct Report {
            using tail = typename [:last_type<^^Rows::price...>():];
        };
        struct Discount { int price; };
        consteval Info field_at(const unsigned& index) {
            return __builtin_meta_nonstatic_data_member_at(^^Row, index);
        }
        template<class T, unsigned I, class Tag> struct Schema {
            using field = typename [:normalize<T>(column<T>(I)):];
            using by_index = typename [:field_type<T>(I):];
            using next = typename [:__builtin_meta_type_of(field_at(I + 1)):];
            using first = typename [:__builtin_meta_type_of(choose<T>()):];
            using last = typename [:__builtin_meta_type_of(choose<T, true>()):];
            using fixed = typename [:normalize<T>(^^Row::price):];
            using recursive = typename [:select<I>(^^long):];
        };
        template<class Tag, unsigned I> struct Query {
            using quantity = typename Schema<Row, 0, Tag>::field;
            using price = typename Schema<Row, 1, Tag>::field;
            using unknown = typename Schema<Row, I, Tag>::field;
            using successor = typename Schema<Row, 0, Tag>::next;
            using amount = typename Schema<Row, 0, Tag>::by_index;
            using cost = typename Schema<Row, 1, Tag>::by_index;
            using absent = typename Schema<Row, 2, Tag>::by_index;
            using pending = typename Schema<Row, I, Tag>::by_index;
            using front = typename Schema<Row, 0, Tag>::first;
            using back = typename Schema<Row, 0, Tag>::last;
            using overridden = typename Schema<int, 0, Tag>::fixed;
            using forwarded = typename Schema<Row, 1, Tag>::recursive;
            using described = typename Description<^^const short&, Tag>::result;
            using from_field = typename Description<^^Row::price, Tag>::result;
            using rejected = typename Description<^^Row::price, Tag>::checked;
            using final_price = typename Report<Tag, Row, Discount>::tail;
            using no_price = typename Report<Tag>::tail;
        };
    )cpp");
    prepare("-std=c++26");
    params.input.arguments.push_back("-freflection");
    ZASSERT(try_compile());
    auto& context = unit->context();
    ZASSERT(!context.getDiagnostics().hasErrorOccurred());
    auto resolved = resolved_aliases(*unit);
    ZEXPECT(resolved("quantity") == context.ShortTy);
    ZEXPECT(resolved("price") == context.LongTy);
    ZEXPECT(resolved("unknown")->isDependentType());
    ZEXPECT(resolved("successor") == context.LongTy);
    ZEXPECT(resolved("amount") == context.ShortTy);
    ZEXPECT(resolved("cost") == context.LongTy);
    ZEXPECT(resolved("absent") == context.VoidTy);
    ZEXPECT(resolved("pending")->isDependentType());
    ZEXPECT(resolved("front") == context.ShortTy);
    ZEXPECT(resolved("back") == context.LongTy);
    ZEXPECT(resolved("overridden") == context.IntTy);
    ZEXPECT(resolved("forwarded") == context.ShortTy);
    ZEXPECT(resolved("described") == context.ShortTy);
    ZEXPECT(resolved("from_field") == context.LongTy);
    ZEXPECT(resolved("rejected")->isDependentType());
    ZEXPECT(resolved("final_price") == context.IntTy);
    ZEXPECT(resolved("no_price")->isDependentType());
}

ZEST_CASE(ReflectionLookup) {
    add_focus("main.cpp", R"cpp(
        namespace std::meta {
            using info = decltype(^^int);
            enum class operators {};
            consteval bool is_type(info value) { return value == ^^int; }
        }
        template<class T> struct Traits { using key = std::meta::info; };
        template<class T> consteval bool check(typename Traits<T>::key value) {
            return is_type(value);
        }
    )cpp");
    prepare("-std=c++26");
    params.input.arguments.push_back("-freflection");
    ZASSERT(try_compile());
    ZASSERT(!unit->context().getDiagnostics().hasErrorOccurred());
    Nodes nodes(unit->context());
    auto* call = nodes.call_through<clang::UnresolvedLookupExpr>();
    ZASSERT(call);
    auto found = unit->get<types::TemplateResolver>().callees(call);
    ZASSERT(found.size() == 1);
    ZEXPECT(found.front() == nodes.named<clang::FunctionDecl>("is_type"));
}

ZEST_CASE(CallArityOccurrences) {
    /// The production occurrence path must apply the arity filter: the
    /// two-argument overload never appears for a one-argument call.
    add_focus("main.cpp", R"code(
        template <typename T>
        struct S {
            int foo(int);
            int foo(int, int);
            int foo(T);

            void call(T t) {
                foo(t);
            }
        };
    )code");
    ZASSERT(compile());

    auto semantics = Semantics::build(*unit);
    auto entries = semantics.node_entries();

    bool found = false;
    for(std::uint32_t i = 0; i < entries.size(); i += 1) {
        if(entries[i].node.get<clang::UnresolvedMemberExpr>()) {
            auto occurrences =
                resolve_occurrences(semantics, i, &unit->get<types::TemplateResolver>());
            ZEXPECT(occurrences.size() == 2);
            found = true;
        }
    }
    ZEXPECT(found);
}

ZEST_CASE(BrokenCodeScan) {
    /// Error-recovery ASTs are the resolver's everyday hostile input in an
    /// LSP; resolving anything in a broken TU must degrade, never crash.
    add_focus("main.cpp", R"code(
        template <typename T>
        struct A {
            using type = typename T::missing;
            using bad = typename unknown_ns::thing<T>::nested;
            using worse = typename A<typename T::gone>::type;
            T member;

            void f() {
                auto x = undeclared_function(member);
                member.no_such_member();
                member.get()[0][1].leaf;
            }
        };

        template <typename T>
        struct A<T*>;

        template <typename... Ts>
        struct B {
            using type = typename A<mistyped<Ts...>>::type;
            using other = typename B::unknown;
        };

        struct C : A<not_a_type> {
            using inherited = typename A<not_a_type>::type;
        };
    )code");
    prepare();
    ZASSERT(try_compile());

    ZEXPECT(scan(*unit) > 0);
}

ZEST_CASE(StandardScan) {
    /// Crash-safety scan: feed every dependent typedef and dependent
    /// expression in a libstdc++-heavy TU through the resolver. Results are
    /// irrelevant — under the assertion-enabled ASan Debug build, surviving
    /// the scan is the assertion.
    add_focus("main.cpp", R"code(
        #include <functional>
        #include <map>
        #include <memory>
        #include <vector>
    )code");
    ZASSERT(compile_driver());

    ZEXPECT(scan(*unit) > 0);
}

ZEST_CASE(ScopedBindingStaysLocal) {
    /// `Inner<U>::type` is `int` under `Holder<int>`'s binding and stays
    /// dependent without it, whichever the resolver meets first.
    for(bool deduce_first: {true, false}) {
        Tester tester;
        tester.add_focus("main.cpp", R"code(
            template <typename T>
            struct Holder {
                template <typename U>
                struct Inner {
                    using type = T;
                };

                template <typename U>
                void reset() {
                    auto first = typename Inner<U>::type();
                    using input = typename Inner<U>::type;
                }
            };

            template struct Holder<int>;
        )code");
        ZASSERT(tester.compile());

        Nodes nodes(tester.unit->context());
        auto* first = nodes.named<clang::VarDecl>("first");
        ZASSERT(first);
        auto* input = nodes.named<clang::TypedefNameDecl>("input");
        ZASSERT(input);

        auto& resolver = tester.unit->get<types::TemplateResolver>();
        auto check_deduced = [&] {
            auto deduced = resolver.deduce(first);
            ZASSERT(!deduced.isNull());
            ZEXPECT(deduced.getCanonicalType() == tester.unit->context().IntTy);
        };
        auto check_resolved = [&] {
            auto resolved = resolver.resolve(input->getUnderlyingType());
            ZASSERT(!resolved.isNull());
            ZEXPECT(resolved->isDependentType());
        };
        if(deduce_first) {
            check_deduced();
            check_resolved();
        } else {
            check_resolved();
            check_deduced();
        }
    }
}

ZEST_CASE(ProbeBindingsStayLocal) {
    /// Choosing `has_inner`'s pattern resolves `T::inner` once with `T`
    /// bound to `box<U>`, once to `bare<U>`, whose `inner` has no `type`.
    add_focus("main.cpp", R"code(
        template <class...> using void_t = void;
        template <class T> struct box { struct inner { using type = int; }; };
        template <class T> struct bare { struct inner {}; };
        template <class T, class = void> struct has_inner { using result = long; };
        template <class T> struct has_inner<T, void_t<typename T::inner::type>> {
            using result = int;
        };
        template <class U> struct user {
            using boxed = typename has_inner<box<U>>::result;
            using plain = typename has_inner<bare<U>>::result;
        };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* boxed = nodes.named<clang::TypedefNameDecl>("boxed");
    ZASSERT(boxed);
    auto* plain = nodes.named<clang::TypedefNameDecl>("plain");
    ZASSERT(plain);
    auto& resolver = unit->get<types::TemplateResolver>();
    auto chosen = resolver.resolve(boxed->getUnderlyingType());
    ZASSERT(!chosen.isNull());
    ZEXPECT(chosen.getCanonicalType() == unit->context().IntTy);
    auto primary = resolver.resolve(plain->getUnderlyingType());
    ZASSERT(!primary.isNull());
    ZEXPECT(primary.getCanonicalType() == unit->context().LongTy);
}

ZEST_CASE(QualifiedBindingNotParameter) {
    /// Inside `iter<N>`, `other` binds `N` to `const N`: what its `node`
    /// reads under that binding is no answer for `iter<N>`'s own.
    add_focus("main.cpp", R"code(
        template <class N> struct iter {
            N* node;
            using other = iter<const N>;
            void f() {
                auto a = other{}.node;
                auto b = this->node;
            }
        };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* a = nodes.named<clang::VarDecl>("a");
    ZASSERT(a);
    auto* b = nodes.named<clang::VarDecl>("b");
    ZASSERT(b);
    auto* N = nodes.named<clang::TemplateTypeParmDecl>("N");
    ZASSERT(N);
    auto& context = unit->context();
    auto parameter = context.getTypeDeclType(N);
    auto& resolver = unit->get<types::TemplateResolver>();
    auto other = resolver.deduce(a);
    ZASSERT(!other.isNull());
    ZEXPECT(context.hasSameType(other, context.getPointerType(parameter.withConst())));
    auto own = resolver.deduce(b);
    ZASSERT(!own.isNull());
    ZEXPECT(context.hasSameType(own, context.getPointerType(parameter)));
}

ZEST_CASE(KeptCallBindings) {
    /// A later query takes a call's candidates as an earlier one found them,
    /// with the bindings of the lookup that found them: the type of the
    /// call reads `A` through them.
    add_focus("main.cpp", R"code(
        template <typename A, typename B>
        struct Pair {
            A first();
        };

        template <typename T>
        void use(Pair<int, T> pair) {
            auto value = pair.first();
        }
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* call = nodes.call_through<clang::CXXDependentScopeMemberExpr>();
    ZASSERT(call);
    auto* value = nodes.named<clang::VarDecl>("value");
    ZASSERT(value);

    auto& resolver = unit->get<types::TemplateResolver>();
    ZEXPECT(resolver.callees(call).size() == 1);
    auto deduced = resolver.deduce(value);
    ZASSERT(!deduced.isNull());
    ZEXPECT(deduced.getCanonicalType() == unit->context().IntTy);
}

ZEST_CASE(KeptOpenDefaults) {
    /// The first query opens `N = T::value` for the first `make()`, then
    /// again for the second, which a later query takes as kept: it opens
    /// the default too, so `Bar<0>` may apply and the two `x` disagree.
    add_focus("main.cpp", R"code(
        template <int N>
        struct Bar {
            int x;
        };

        template <>
        struct Bar<0> {
            double x;
        };

        template <typename T, int N = T::value>
        struct Foo {
            static Bar<N> make();
        };

        template <typename A, typename B>
        void g(A, B);

        template <typename T>
        void use() {
            g(Foo<T>::make(), Foo<T>::make().x);
        }
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* call = nodes.call_through<clang::UnresolvedLookupExpr>();
    ZASSERT(call);
    ZASSERT(!nodes.members.empty());

    auto& resolver = unit->get<types::TemplateResolver>();
    resolver.callees(call);
    ZEXPECT(resolver.lookup(nodes.members.back()).empty());
}

ZEST_CASE(KeptPerView) {
    /// main.cpp declares a second erase_if and a partial specialization of
    /// traits before it includes util.h, which on its own sees lib.h's
    /// declarations alone. What a query keeps holds only for the places that
    /// see alike: from util.h the call names one candidate and `kind` is
    /// `int`, from main.cpp two and `long`, whichever place asked first.
    add_file("lib.h", R"code(
        #pragma once
        namespace ns {
        template <class T> struct vec {};
        template <class T> int erase_if(vec<T>& c) { return 0; }
        template <class T> struct traits { using type = int; };
        }
    )code");
    add_file("util.h", R"code(
        #pragma once
        #include "lib.h"
        template <class C> int remove_bad(C& c) { return ns::erase_if(c); }
        template <class C> using kind = typename ns::traits<C*>::type;
    )code");
    add_focus("main.cpp", R"code(
        #include "lib.h"
        namespace ns {
        template <class T> struct list {};
        template <class T> int erase_if(list<T>& c) { return 1; }
        template <class T> struct traits<T*> { using type = long; };
        }
        #include "util.h"
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* call = nodes.call_through<clang::UnresolvedLookupExpr>();
    ZASSERT(call);
    auto* kind = nodes.named<clang::TypeAliasDecl>("kind");
    ZASSERT(kind);
    auto* list = nodes.named<clang::ClassTemplateDecl>("list");
    ZASSERT(list);

    auto& resolver = unit->get<types::TemplateResolver>();
    auto& context = unit->context();
    for(auto from: {list->getLocation(), call->getBeginLoc(), list->getLocation()}) {
        resolver.see_from(from);
        bool in_main = from == list->getLocation();
        ZEXPECT(resolver.callees(call).size() == (in_main ? 2 : 1));
        auto resolved = resolver.resolve(kind->getUnderlyingType());
        ZASSERT(!resolved.isNull());
        ZEXPECT(resolved.getCanonicalType() == (in_main ? context.LongTy : context.IntTy));
    }
}

ZEST_CASE(UsingDeclarationPerView) {
    /// util.h's using-declaration names both erase_if overloads the unit
    /// declared before it; util.h on its own sees lib.h's alone.
    add_file("lib.h", R"code(
        #pragma once
        namespace ns {
        template <class T> struct vec {};
        template <class T> int erase_if(vec<T>& c) { return 0; }
        }
    )code");
    add_file("util.h", R"code(
        #pragma once
        #include "lib.h"
        namespace app {
        using ns::erase_if;
        template <class C> int remove_bad(C& c) { return erase_if(c); }
        }
    )code");
    add_focus("main.cpp", R"code(
        #include "lib.h"
        namespace ns {
        template <class T> struct list {};
        template <class T> int erase_if(list<T>& c) { return 1; }
        }
        #include "util.h"
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* call = nodes.call_through<clang::UnresolvedLookupExpr>();
    ZASSERT(call);

    auto& resolver = unit->get<types::TemplateResolver>();
    resolver.see_from(call->getBeginLoc());
    ZEXPECT(resolver.callees(call).size() == 1);
}

ZEST_CASE(InjectedClassKeepsParameters) {
    /// Through its own name the class reads its parameters as written. The
    /// canonical form names one by depth and index alone, which `all`'s own
    /// parameter at the same place would be taken for, `wrap<Ts>` nested
    /// into itself.
    add_focus("main.cpp", R"code(
        template <class T> struct wrap {};
        template <class... Ts> struct all {};
        template <class F, class... R> struct all<F, R...> { using type = F; };
        template <class... Ts> struct holder {
            using first = typename all<wrap<Ts>...>::type;
        };
        template <class... Ts> struct user : holder<Ts...> {
            void f() { typename user::first x; }
        };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* x = nodes.named<clang::VarDecl>("x");
    ZASSERT(x);

    auto resolved = unit->get<types::TemplateResolver>().resolve(x->getType());
    auto* wrap = resolved.isNull() ? nullptr : resolved->getAs<clang::TemplateSpecializationType>();
    ZASSERT(wrap);
    ZASSERT(wrap->template_arguments().size() == 1);
    auto argument = wrap->template_arguments()[0].getAsType();
    if(auto* expansion = argument->getAs<clang::PackExpansionType>()) {
        argument = expansion->getPattern();
    }
    auto* parameter = argument->getAs<clang::TemplateTypeParmType>();
    ZASSERT(parameter);
    ZEXPECT(parameter->getDecl() != nullptr);
}

ZEST_CASE(ExpansionOfCallerPack) {
    /// A pack bound to the caller's own `Ts...` stands for elements of a
    /// length not known: what expands over it expands over `Ts` in turn.
    add_focus("main.cpp", R"code(
        template <class T> struct wrap {};
        template <class... Ts> struct list {};
        template <class... Us> struct each { using type = list<wrap<Us>...>; };
        template <class... Ts> struct user {
            using wrapped = typename each<Ts...>::type;
        };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* alias = nodes.named<clang::TypedefNameDecl>("wrapped");
    ZASSERT(alias);
    auto resolved = unit->get<types::TemplateResolver>().resolve(alias->getUnderlyingType());
    auto* list = resolved.isNull() ? nullptr : resolved->getAs<clang::TemplateSpecializationType>();
    ZASSERT(list);
    ZASSERT(list->template_arguments().size() == 1);
    auto* expansion = list->template_arguments()[0].getAsType()->getAs<clang::PackExpansionType>();
    ZASSERT(expansion);
    auto* wrap = expansion->getPattern()->getAs<clang::TemplateSpecializationType>();
    ZASSERT(wrap);
    ZASSERT(wrap->template_arguments().size() == 1);
    ZEXPECT(wrap->template_arguments()[0].getAsType()->getAs<clang::TemplateTypeParmType>() !=
            nullptr);
}

ZEST_CASE(InjectedPartialKeepsParameters) {
    /// A partial specialization names its own parameters as written too.
    add_focus("main.cpp", R"code(
        template <class T> struct wrap {};
        template <class... Ts> struct all {};
        template <class F, class... R> struct all<F, R...> { using type = F; };
        template <class... Ts> struct holder {
            using first = typename all<wrap<Ts>...>::type;
        };
        template <class... Ts> struct user;
        template <class... Ts> struct user<int, Ts...> : holder<Ts...> {
            void f() { typename user::first x; }
        };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* x = nodes.named<clang::VarDecl>("x");
    ZASSERT(x);

    auto resolved = unit->get<types::TemplateResolver>().resolve(x->getType());
    auto* wrap = resolved.isNull() ? nullptr : resolved->getAs<clang::TemplateSpecializationType>();
    ZASSERT(wrap);
    ZASSERT(wrap->template_arguments().size() == 1);
    auto argument = wrap->template_arguments()[0].getAsType();
    if(auto* expansion = argument->getAs<clang::PackExpansionType>()) {
        argument = expansion->getPattern();
    }
    auto* parameter = argument->getAs<clang::TemplateTypeParmType>();
    ZASSERT(parameter);
    ZEXPECT(parameter->getDecl() != nullptr);
}

ZEST_CASE(ViewsBetweenIncludes) {
    /// A header sees the partial specialization extra.h declares only past
    /// its include; one name asked from both places answers each alike.
    add_file("lib.h", R"code(
        #pragma once
        namespace ns {
        template <class T> struct traits { using type = int; };
        }
    )code");
    add_file("extra.h", R"code(
        #pragma once
        #include "lib.h"
        namespace ns {
        template <class T> struct traits<T*> { using type = long; };
        }
    )code");
    add_file("util.h", R"code(
        #pragma once
        #include "lib.h"
        template <class C> using kind = typename ns::traits<C*>::type;
        #include "extra.h"
        template <class C> struct after {};
    )code");
    add_focus("main.cpp", R"code(
        #include "util.h"
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* kind = nodes.named<clang::TypeAliasDecl>("kind");
    ZASSERT(kind);
    auto* after = nodes.named<clang::ClassTemplateDecl>("after");
    ZASSERT(after);

    auto& resolver = unit->get<types::TemplateResolver>();
    auto& context = unit->context();
    for(auto from: {kind->getLocation(), after->getLocation(), kind->getLocation()}) {
        resolver.see_from(from);
        auto resolved = resolver.resolve(kind->getUnderlyingType());
        ZASSERT(!resolved.isNull());
        bool past = from == after->getLocation();
        ZEXPECT(resolved.getCanonicalType() == (past ? context.LongTy : context.IntTy));
    }
}

ZEST_CASE(CanonicalNamesKeepBindings) {
    /// `C::value_type` and `T::value_type` share their canonical form; the
    /// only instantiation binds `C` alone.
    add_focus("main.cpp", R"code(
        template <class X> struct box { using value_type = int; };
        template <class C> void sum(const C&) { typename C::value_type total{}; }
        template <class T> struct wrapper { typename T::value_type held; };
        void use() { sum(box<int>{}); }
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* total = nodes.named<clang::VarDecl>("total");
    ZASSERT(total);
    auto* held = nodes.named<clang::FieldDecl>("held");
    ZASSERT(held);
    auto& resolver = unit->get<types::TemplateResolver>();
    auto resolved = resolver.resolve(total->getType());
    ZASSERT(!resolved.isNull());
    ZEXPECT(resolved.getCanonicalType() == unit->context().IntTy);
    auto free = resolver.resolve(held->getType());
    ZASSERT(!free.isNull());
    ZEXPECT(free->getAs<clang::DependentNameType>() != nullptr);
}

ZEST_CASE(MemberValueUnderBindings) {
    /// A value argument written in the caller's parameters (`is_int<B>`)
    /// folds under the caller's bindings.
    add_focus("main.cpp", R"code(
        template <class T> struct is_int { static constexpr bool value = false; };
        template <> struct is_int<int> { static constexpr bool value = true; };
        template <bool B> struct flag { static constexpr bool value = B; };
        template <bool B> struct pick { using type = long; };
        template <> struct pick<true> { using type = int; };
        template <class A, class B> struct traits {
            static constexpr bool ok = flag<is_int<B>::value>::value;
        };
        template <class T> struct user {
            using t = typename pick<traits<T, int>::ok>::type;
        };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* t = nodes.named<clang::TypedefNameDecl>("t");
    ZASSERT(t);
    auto resolved = unit->get<types::TemplateResolver>().resolve(t->getUnderlyingType());
    ZASSERT(!resolved.isNull());
    ZEXPECT(resolved.getCanonicalType() == unit->context().IntTy);
}

ZEST_CASE(DefaultUnderBindings) {
    /// The default of `put`'s second parameter reads the class's `A`, bound
    /// to `float` by the object: it cannot form, and `put` is no candidate.
    add_focus("main.cpp", R"code(
        template <class T> struct is_int { static constexpr bool value = false; };
        template <> struct is_int<int> { static constexpr bool value = true; };
        template <bool B, class R = void> struct enable_if {};
        template <class R> struct enable_if<true, R> { using type = R; };
        template <class A, class B> struct holder {
            template <class U, class = typename enable_if<is_int<A>::value>::type> int put(U);
            template <class U> long put(U, int = 0);
        };
        template <class T> void use(holder<float, T> h) { h.put(1); }
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* call = nodes.call_through<clang::CXXDependentScopeMemberExpr>();
    ZASSERT(call);
    ZEXPECT(unit->get<types::TemplateResolver>().callees(call).size() == 1);
}

ZEST_CASE(StandardConditionalBase) {
    /// A base chosen by `conditional` whose condition is not known (MSVC's
    /// variant) has a member both choices give alike.
    add_focus("main.cpp", R"code(
        namespace std {
        template <bool B, class T, class F> struct conditional { using type = T; };
        template <class T, class F> struct conditional<false, T, F> { using type = F; };
        template <class T> constexpr bool trivial = __is_trivially_destructible(T);
        template <class... Ts> struct base { void reset(); };
        template <class... Ts> struct layer : base<Ts...> {};
        template <class... Ts>
        struct variant : conditional<(trivial<Ts> && ...), base<Ts...>, layer<Ts...>>::type {
            void f() { this->reset(); }
        };
        }
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    ZASSERT(!nodes.members.empty());
    auto& resolver = unit->get<types::TemplateResolver>();
    auto found = resolver.lookup(nodes.members.back());
    ZEXPECT(found.isSingleResult());
}

ZEST_CASE(StandardConditionalBasesNested) {
    /// Each layer is chosen by conditions not known among the layer below
    /// and two classes over it (MSVC's special member layers): looking
    /// through every choice at every layer would triple the work per layer.
    add_focus("main.cpp", R"code(
        namespace std {
        template <bool B, class T, class F> struct conditional { using type = T; };
        template <class T, class F> struct conditional<false, T, F> { using type = F; };
        template <bool B, class T, class F>
        using conditional_t = typename conditional<B, T, F>::type;
        template <class T> constexpr bool trivial = __is_trivially_destructible(T);
        template <class T> constexpr bool movable = __is_constructible(T, T&&);
        template <class... Ts> struct base { void reset(); };
        template <class B> struct over : B {};
        template <class B> struct deleted : B {};
        template <class B, class... Ts>
        using pick = conditional_t<(trivial<Ts> && ...), B,
                                   conditional_t<(movable<Ts> && ...), over<B>, deleted<B>>>;
        template <class B, class... Ts>
        using pick3 = pick<pick<pick<B, Ts...>, Ts...>, Ts...>;
        template <class... Ts>
        struct variant : pick3<pick3<pick3<pick3<base<Ts...>, Ts...>, Ts...>, Ts...>, Ts...> {
            void f() { this->reset(); }
        };
        }
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    ZASSERT(!nodes.members.empty());
    types::TemplateResolver resolver(*unit, {.audit = true});
    auto found = resolver.lookup(nodes.members.back());
    ZASSERT(found.isSingleResult());
    ZEXPECT(found.front()->getName() == "reset");
    ZASSERT(resolver.audits().size() == 1);
    auto& audit = resolver.audits().front();
    ZEXPECT(audit.troubles[static_cast<std::size_t>(types::Trouble::Steps)] == 0);
}

ZEST_CASE(StandardConditionalBasesRenamed) {
    /// The layers looked up from a function template's object bind the
    /// class's parameters to the function's own: each layer is still kept,
    /// for the same function.
    add_focus("main.cpp", R"code(
        namespace std {
        template <bool B, class T, class F> struct conditional { using type = T; };
        template <class T, class F> struct conditional<false, T, F> { using type = F; };
        template <bool B, class T, class F>
        using conditional_t = typename conditional<B, T, F>::type;
        template <class T> constexpr bool trivial = __is_trivially_destructible(T);
        template <class T> constexpr bool movable = __is_constructible(T, T&&);
        template <class... Ts> struct base { void reset(); };
        template <class B> struct over : B {};
        template <class B> struct deleted : B {};
        template <class B, class... Ts>
        using pick = conditional_t<(trivial<Ts> && ...), B,
                                   conditional_t<(movable<Ts> && ...), over<B>, deleted<B>>>;
        template <class B, class... Ts>
        using pick3 = pick<pick<pick<B, Ts...>, Ts...>, Ts...>;
        template <class... Ts>
        struct variant : pick3<pick3<pick3<pick3<base<Ts...>, Ts...>, Ts...>, Ts...>, Ts...> {};
        }
        template <class... Us>
        void use(std::variant<Us...>& v) { v.reset(); }
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    ZASSERT(!nodes.members.empty());
    types::TemplateResolver resolver(*unit, {.audit = true});
    auto found = resolver.lookup(nodes.members.back());
    ZASSERT(found.isSingleResult());
    ZEXPECT(found.front()->getName() == "reset");
    ZASSERT(resolver.audits().size() == 1);
    auto& audit = resolver.audits().front();
    ZEXPECT(audit.troubles[static_cast<std::size_t>(types::Trouble::Steps)] == 0);
}

ZEST_CASE(StandardTypeRules) {
    /// The standard's traits answer by rule. One of a parameter that may be
    /// anything waits for it.
    add_focus("main.cpp", R"code(
        namespace std {
        template <class T> struct remove_reference { using type = T; };
        template <class T> struct decay { using type = T; };
        template <bool B, class T, class F> struct conditional { using type = T; };
        template <bool B, class T = void> struct enable_if {};
        template <class T> struct enable_if<true, T> { using type = T; };
        template <class T> struct type_identity { using type = T; };
        template <class T> struct add_lvalue_reference { using type = T&; };
        template <class T> struct remove_const { using type = T; };
        template <class T> struct remove_cvref { using type = T; };
        template <class T> struct remove_pointer { using type = T; };
        template <class T> struct add_pointer { using type = T*; };
        template <class T> struct add_const { using type = const T; };
        }
        template <class T> struct uses {
            using stripped = typename std::remove_reference<T&>::type;
            using decayed = typename std::decay<const T[3]>::type;
            using chosen = typename std::conditional<true, T, int>::type;
            using enabled = typename std::enable_if<sizeof(T) == 4, T*>::type;
            using waiting = typename std::remove_reference<T>::type;
            using identity = typename std::type_identity<T>::type;
            using void_ref = typename std::add_lvalue_reference<
                typename std::conditional<true, void, T>::type>::type;
            using unconst = typename std::remove_const<const T[3]>::type;
            using unwritten = typename std::remove_const<T[3]>::type;
            using bare = typename std::remove_cvref<const T&>::type;
            using pointee = typename std::remove_pointer<T*>::type;
            using pointer = typename std::add_pointer<T&>::type;
            using reference = typename std::add_const<T&>::type;
            using constant = typename std::add_const<T*>::type;
            using function = typename std::decay<void(T)>::type;
            using alike = typename std::conditional<sizeof(T) == 4, T, T>::type;
            using disabled = typename std::enable_if<false, T>::type;
        };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* T = nodes.named<clang::TemplateTypeParmDecl>("T");
    ZASSERT(T);
    auto& context = unit->context();
    auto parameter = context.getTypeDeclType(T);
    auto& resolver = unit->get<types::TemplateResolver>();
    auto resolve = [&](llvm::StringRef name) {
        auto* alias = nodes.named<clang::TypedefNameDecl>(name);
        return alias ? resolver.resolve(alias->getUnderlyingType()) : clang::QualType();
    };
    auto same = [&](clang::QualType lhs, clang::QualType rhs) {
        return !lhs.isNull() && context.hasSameType(lhs, rhs);
    };
    ZEXPECT(same(resolve("stripped"), parameter));
    ZEXPECT(same(resolve("decayed"), context.getPointerType(parameter.withConst())));
    ZEXPECT(same(resolve("chosen"), parameter));
    ZEXPECT(same(resolve("enabled"), context.getPointerType(parameter)));
    auto waiting = resolve("waiting");
    ZASSERT(!waiting.isNull());
    ZEXPECT(waiting->getAs<clang::DependentNameType>() != nullptr);
    ZEXPECT(same(resolve("identity"), parameter));
    ZEXPECT(same(resolve("void_ref"), context.VoidTy));
    ZEXPECT(same(resolve("unconst"),
                 context.getConstantArrayType(parameter,
                                              llvm::APInt(64, 3),
                                              nullptr,
                                              clang::ArraySizeModifier::Normal,
                                              0)));
    auto unwritten = resolve("unwritten");
    ZASSERT(!unwritten.isNull());
    ZEXPECT(unwritten->getAs<clang::DependentNameType>() != nullptr);
    ZEXPECT(same(resolve("bare"), parameter));
    ZEXPECT(same(resolve("pointee"), parameter));
    ZEXPECT(same(resolve("pointer"), context.getPointerType(parameter)));
    ZEXPECT(same(resolve("reference"), context.getLValueReferenceType(parameter)));
    ZEXPECT(same(resolve("constant"), context.getPointerType(parameter).withConst()));
    auto function = resolve("function");
    ZASSERT(!function.isNull());
    ZEXPECT(function->isFunctionPointerType());
    ZEXPECT(same(resolve("alike"), parameter));
    /// Where `enable_if` holds no `type`, the library's definition says so.
    auto disabled = resolve("disabled");
    ZASSERT(!disabled.isNull());
    ZEXPECT(disabled->getAs<clang::DependentNameType>() != nullptr);
}

ZEST_CASE(StandardValueRules) {
    /// An argument known false decides a conjunction whatever the others
    /// are, one known true a disjunction; the library's partial
    /// specializations wait on the first argument.
    add_focus("main.cpp", R"code(
        namespace std {
        template <bool V> struct bool_constant { static constexpr bool value = V; };
        using true_type = bool_constant<true>;
        using false_type = bool_constant<false>;
        template <bool B, class T, class F> struct conditional { using type = T; };
        template <class T, class F> struct conditional<false, T, F> { using type = F; };
        template <bool, class First, class...> struct _Conjunction { using type = First; };
        template <class True, class Next, class... Rest>
        struct _Conjunction<true, True, Next, Rest...> {
            using type = typename _Conjunction<Next::value, Next, Rest...>::type;
        };
        template <class... Traits> struct conjunction : true_type {};
        template <class First, class... Rest>
        struct conjunction<First, Rest...> : _Conjunction<First::value, First, Rest...>::type {};
        template <class... Traits> struct disjunction : false_type {};
        template <class First, class... Rest>
        struct disjunction<First, Rest...>
            : conditional<First::value, First, disjunction<Rest...>>::type {};
        template <class T> struct negation : bool_constant<!T::value> {};
        }
        template <class T> struct trait : std::bool_constant<sizeof(T) == 4> {};
        template <class T> struct box {
            using none = typename std::conditional<
                std::conjunction<trait<T>, std::false_type>::value, T*, T&>::type;
            using some = typename std::conditional<
                std::disjunction<trait<T>, std::true_type>::value, T*, T&>::type;
            using negated = typename std::conditional<
                std::negation<std::disjunction<trait<T>, std::true_type>>::value, T*, T&>::type;
        };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* T = nodes.named<clang::TemplateTypeParmDecl>("T");
    ZASSERT(T);
    auto& context = unit->context();
    auto parameter = context.getTypeDeclType(T);
    auto& resolver = unit->get<types::TemplateResolver>();
    auto resolve = [&](llvm::StringRef name) {
        auto* alias = nodes.named<clang::TypedefNameDecl>(name);
        return alias ? resolver.resolve(alias->getUnderlyingType()) : clang::QualType();
    };
    auto same = [&](clang::QualType lhs, clang::QualType rhs) {
        return !lhs.isNull() && context.hasSameType(lhs, rhs);
    };
    ZEXPECT(same(resolve("none"), context.getLValueReferenceType(parameter)));
    ZEXPECT(same(resolve("some"), context.getPointerType(parameter)));
    ZEXPECT(same(resolve("negated"), context.getLValueReferenceType(parameter)));
}

ZEST_CASE(StandardConditionalBaseDiffers) {
    /// Where the two bases a `conditional` may choose give different
    /// members, the member is neither.
    add_focus("main.cpp", R"code(
        namespace std {
        template <bool B, class T, class F> struct conditional { using type = T; };
        template <class T> constexpr bool trivial = __is_trivially_destructible(T);
        template <class... Ts> struct base { void reset(); };
        template <class... Ts> struct layer : base<Ts...> { void reset(); };
        template <class... Ts>
        struct variant : conditional<(trivial<Ts> && ...), base<Ts...>, layer<Ts...>>::type {
            void f() { this->reset(); }
        };
        }
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    ZASSERT(!nodes.members.empty());
    auto& resolver = unit->get<types::TemplateResolver>();
    ZEXPECT(resolver.lookup(nodes.members.back()).empty());
}

ZEST_CASE(OperatorCallFoldsBuiltin) {
    /// With an `operator&&` in scope, clang leaves `&&` on dependent operands
    /// a call; its operands' values fold it as the builtin one.
    add_focus("main.cpp", R"code(
        struct S {};
        bool operator&&(S, S);
        template <class T> struct is_int { static constexpr bool value = false; };
        template <> struct is_int<int> { static constexpr bool value = true; };
        template <bool B> struct pick { using type = long; };
        template <> struct pick<true> { using type = int; };
        template <class T> void f() {
            typename pick<is_int<T>::value && !is_int<T*>::value>::type x;
        }
        void g() { f<int>(); }
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* x = nodes.named<clang::VarDecl>("x");
    ZASSERT(x);
    auto resolved = unit->get<types::TemplateResolver>().resolve(x->getType());
    ZASSERT(!resolved.isNull());
    ZEXPECT(resolved.getCanonicalType() == unit->context().IntTy);
}

ZEST_CASE(UnknownOperandOfAnd) {
    /// `false` decides `&&` on either side of an operand not known.
    add_focus("main.cpp", R"code(
        template <bool B, class T, class F> struct choose { using type = T; };
        template <class T, class F> struct choose<false, T, F> { using type = F; };
        template <class T> struct both {
            using left = typename choose<(sizeof(T) > 4) && false, int, char>::type;
            using right = typename choose<false && (sizeof(T) > 4), int, char>::type;
        };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto& resolver = unit->get<types::TemplateResolver>();
    auto& context = unit->context();
    for(auto name: {"left", "right"}) {
        auto* alias = nodes.named<clang::TypedefNameDecl>(name);
        ZASSERT(alias);
        auto resolved = resolver.resolve(alias->getUnderlyingType());
        ZASSERT(!resolved.isNull());
        ZEXPECT(context.hasSameType(resolved, context.CharTy));
    }
}

ZEST_CASE(UnknownLengthExpansion) {
    /// An expansion whose length is not known may hold none of the elements
    /// a partial specialization needs: the patterns disagree on `type`.
    add_focus("main.cpp", R"code(
        template <class... Ts> struct pick { using type = void; };
        template <class T, class... Rest> struct pick<T, Rest...> { using type = T; };
        template <class... Ts> struct user { using first = typename pick<Ts...>::type; };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* first = nodes.named<clang::TypedefNameDecl>("first");
    ZASSERT(first);
    auto& resolver = unit->get<types::TemplateResolver>();
    auto resolved = resolver.resolve(first->getUnderlyingType());
    ZASSERT(!resolved.isNull());
    ZEXPECT(resolved->getAs<clang::DependentNameType>() != nullptr);
}

ZEST_CASE(RecursiveValueUnknown) {
    /// A recursive value whose operands are not known folds down a chain per
    /// argument, not a tree: past an unknown operand the other is not folded.
    add_focus("main.cpp", R"code(
        template <long X, long Y> constexpr long gcd = gcd<Y, X % Y>;
        template <long X> constexpr long gcd<X, 0> = X;
        template <bool B, class T = void> struct enable_if {};
        template <class T> struct enable_if<true, T> { using type = T; };
        template <class R> struct reduced {
            using type = typename enable_if<gcd<R::num, R::den> != 0, int>::type;
        };
    )code");
    ZASSERT(compile());

    Nodes nodes(unit->context());
    auto* type = nodes.named<clang::TypedefNameDecl>("type");
    ZASSERT(type);
    types::TemplateResolver resolver(*unit, {.audit = true});
    resolver.resolve(type->getUnderlyingType());
    ZASSERT(resolver.audits().size() == 1);
    auto& audit = resolver.audits().front();
    ZEXPECT(audit.troubles[static_cast<std::size_t>(types::Trouble::Evaluation)] < 32);
}

ZEST_CASE(UndecidedConditionLayers) {
    /// reflect-cpp's remove_fields over libstdc++: with the count unknown,
    /// `remove_one` recurses on its primary down to the depth limit, each
    /// layer holding the one before in both branches of a condition it
    /// cannot decide. Its type doubles a layer as a tree, not as the parts
    /// it shares: walked part by part the scan ends, path by path it does
    /// not.
    add_focus("main.cpp", R"code(
        namespace std {
        template <bool C, class T, class F> struct conditional { using type = T; };
        template <class T, class F> struct conditional<false, T, F> { using type = F; };
        }
        template <class... Fields> struct List {};
        template <class L> struct size;
        template <int I, class L> struct element;
        template <class L, class Field> struct append;
        template <class Old, int Name, class New, int I>
        struct remove_one {
            static constexpr int count = size<Old>::value;
            using Field = typename element<count - I, Old>::type;
            using Next = typename std::conditional<Name == Field::name, New,
                                                   typename append<New, Field>::type>::type;
            using type = typename remove_one<Old, Name, Next, I - 1>::type;
        };
        template <class Old, int Name, class New>
        struct remove_one<Old, Name, New, 0> { using type = New; };
        template <class Old, int Head, int... Tail>
        struct remove_all {
            static constexpr int count = size<Old>::value;
            using Next = typename remove_one<Old, Head, List<>, count>::type;
            using type = typename remove_all<Next, Tail...>::type;
        };
        template <class Old, int Head>
        struct remove_all<Old, Head> {
            static constexpr int count = size<Old>::value;
            using type = typename remove_one<Old, Head, List<>, count>::type;
        };
    )code");
    ZASSERT(compile());

    ZEXPECT(scan(*unit) > 0);
}

};  // ZEST_SUITE(TemplateResolver)

}  // namespace

}  // namespace clice::testing
