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

ZEST_SUITE(TemplateResolver, Tester) {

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
    /// The definition outside its class names `Holder`'s parameter through
    /// a list of its own, which a deduction binds for its query alone:
    /// `Wrap<T>::type` is `int` under that binding and stays dependent
    /// without it, whichever the resolver meets first.
    for(bool deduce_first: {true, false}) {
        Tester tester;
        tester.add_focus("main.cpp", R"code(
            template <typename X>
            struct Wrap {
                using type = X;
            };

            template <typename T>
            struct Holder {
                void reset();
            };

            template <typename T>
            void Holder<T>::reset() {
                auto first = typename Wrap<T>::type();
                using input = typename Wrap<T>::type;
            }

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

ZEST_CASE(OnlyInstantiationStaysLocal) {
    /// `T::type` and `T::make()` in `Box` resolve as `Box<A>`, its only
    /// instantiation, gives them, and as `B` where `use` binds `T` to `B`,
    /// whichever the resolver meets first.
    for(bool inside_first: {true, false}) {
        Tester tester;
        tester.add_focus("main.cpp", R"code(
            struct A {
                using type = int;
                static constexpr int make() {
                    return 0;
                }
            };

            struct B {
                using type = long;
                static constexpr long make() {
                    return 0;
                }
            };

            template <typename X>
            struct Pick {
                using type = B;
            };

            template <typename T>
            struct Box {
                using alias = typename T::type;
                using alias2 = alias;
                static constexpr auto value = T::make();
                decltype(value) probe;
            };

            template <typename V>
            void use() {
                using used = typename Box<typename Pick<V>::type>::alias;
                auto used_value = Box<typename Pick<V>::type>::value;
            }

            template struct Box<A>;
        )code");
        ZASSERT(tester.compile());

        Nodes nodes(tester.unit->context());
        auto* alias = nodes.named<clang::TypedefNameDecl>("alias");
        ZASSERT(alias);
        auto* alias2 = nodes.named<clang::TypedefNameDecl>("alias2");
        ZASSERT(alias2);
        auto* probe = nodes.named<clang::FieldDecl>("probe");
        ZASSERT(probe);
        auto* used = nodes.named<clang::TypedefNameDecl>("used");
        ZASSERT(used);
        auto* used_value = nodes.named<clang::VarDecl>("used_value");
        ZASSERT(used_value);

        auto& resolver = tester.unit->get<types::TemplateResolver>();
        auto check_inside = [&] {
            auto resolved = resolver.resolve(alias->getUnderlyingType());
            ZASSERT(!resolved.isNull());
            ZEXPECT(resolved.getCanonicalType() == tester.unit->context().IntTy);

            auto substituted = resolver.resolve(alias2->getUnderlyingType());
            ZASSERT(!substituted.isNull());

            auto probed = resolver.resolve(probe->getType());
            ZASSERT(!probed.isNull());
            ZEXPECT(probed.getCanonicalType().getUnqualifiedType() == tester.unit->context().IntTy);
        };
        auto check_outside = [&] {
            auto resolved = resolver.resolve(used->getUnderlyingType());
            ZASSERT(!resolved.isNull());
            ZEXPECT(resolved.getCanonicalType() == tester.unit->context().LongTy);

            auto deduced = resolver.deduce(used_value);
            ZASSERT(!deduced.isNull());
            ZEXPECT(deduced.getCanonicalType() == tester.unit->context().LongTy);
        };
        if(inside_first) {
            check_inside();
            check_outside();
        } else {
            check_outside();
            check_inside();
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
