# Code Action

<!-- The cards in the sections below are generated from the documented cases
     in tests/code_actions/. Do not edit the regions between the
     GENERATED markers by hand — edit the cases' README.md and run
     `pixi run docs-update`. -->

clice offers code actions on a selection: refactorings that generate or reshape code from what the compiler knows about it, quick fixes for names the file does not reach, and the fixes the compiler and clang-tidy attach to their diagnostics, one at a time or all at once. Every action is computed to completion when it is offered, so applying one never waits on a second request; edits carry the document version they were computed for, and an editor refuses them once the buffer moved on. The same actions run headless through `clice inspect code-action`.

An action anchors on the innermost construct the selection covers — a method declaration, a class name, a `switch`, an `auto` — so the list stays short: a click on a method name offers what applies to that method, a click on the class name what applies to the class.

## Running Actions

In VS Code, the actions at the cursor are behind the lightbulb and `Ctrl+.`, and the refactorings are also listed by **Refactor...** in the editor's context menu (`Ctrl+Shift+R`). Renaming a symbol, `F2`, is a request of its own rather than a code action.

Each refactoring has its own code action kind, so an editor can ask for one alone:

| Action                                                                                                                                                   | Kind                                             |
| -------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------ |
| Define a method inline, move a body to its declaration                                                                                                   | `refactor.rewrite.define.inline`                 |
| Define a function or move its body to another place                                                                                                      | `refactor.rewrite.define.outOfLine`              |
| Define the missing members of a class                                                                                                                    | `refactor.rewrite.define.missing`                |
| Declare a function in its module's interface                                                                                                             | `refactor.rewrite.declare`                       |
| Implement pure virtual methods                                                                                                                           | `refactor.rewrite.implementPureVirtuals`         |
| Generate a memberwise constructor                                                                                                                        | `refactor.rewrite.generateMemberwiseConstructor` |
| Initialize a member from a constructor parameter                                                                                                         | `refactor.rewrite.memberFromParameter`           |
| Declare the implicit special members                                                                                                                     | `refactor.rewrite.declareSpecialMembers`         |
| Add the missing enum cases to a switch                                                                                                                   | `refactor.rewrite.populateSwitch`                |
| Convert an enum to a scoped enum                                                                                                                         | `refactor.rewrite.scopifyEnum`                   |
| Expand a deduced type                                                                                                                                    | `refactor.rewrite.expandDeducedType`             |
| Use designated initializers                                                                                                                              | `refactor.rewrite.designatedInitializers`        |
| Add argument name comments                                                                                                                               | `refactor.rewrite.argumentComments`              |
| Reorder definitions by declaration order                                                                                                                 | `refactor.rewrite.reorderDefinitions`            |
| Apply a function's new signature everywhere                                                                                                              | `refactor.rewrite.changeSignature`               |
| Remove an unused function                                                                                                                                | `refactor.rewrite.removeFunction`                |
| Replace `using namespace` with using-declarations                                                                                                        | `refactor.rewrite.usingDeclarations`             |
| Remove `using namespace`, qualifying the names it brings                                                                                                 | `refactor.rewrite.removeUsingNamespace`          |
| Add a using-declaration for a qualified name                                                                                                             | `refactor.rewrite.addUsing`                      |
| Drop the qualifiers a using-declaration or an alias makes redundant                                                                                      | `refactor.rewrite.dropQualifiers`                |
| Extract a variable                                                                                                                                       | `refactor.extract.variable`                      |
| Inline a variable                                                                                                                                        | `refactor.inline.variable`                       |
| Extract a function                                                                                                                                       | `refactor.extract.function`                      |
| Remove the braces around a statement                                                                                                                     | `refactor.rewrite.removeBraces`                  |
| Swap the branches of an `if`                                                                                                                             | `refactor.rewrite.swapIfBranches`                |
| Swap the operands of a binary operator                                                                                                                   | `refactor.rewrite.swapOperands`                  |
| Convert between raw and escaped string literals                                                                                                          | `refactor.rewrite.toggleRawString`               |
| Expand a macro                                                                                                                                           | `refactor.inline.macro`                          |
| Expand a macro one level                                                                                                                                 | `refactor.inline.macroOneLevel`                  |
| Add an include, an import or a using-declaration, declare a called function, move a nested definition, fix an argument comment, apply a diagnostic's fix | `quickfix`                                       |

The VS Code extension has a command for each refactoring, named `clice.` followed by its kind and titled after the action in the Command Palette ("clice: Add Missing Enum Cases to Switch"). It applies the action at once when it is the only one offered, and lets you pick otherwise. Bind a key to it in `keybindings.json`:

```json
{
  "key": "ctrl+alt+s",
  "command": "clice.refactor.rewrite.populateSwitch",
  "when": "editorLangId == cpp"
}
```

A kind also covers the kinds below it: given `refactor.rewrite.define`, VS Code's own `editor.action.codeAction` command offers every way to define the function at the cursor.

```json
{
  "key": "ctrl+alt+d",
  "command": "editor.action.codeAction",
  "args": { "kind": "refactor.rewrite.define", "apply": "ifSingle" },
  "when": "editorLangId == cpp"
}
```

In Neovim, `:LspCliceRefactor {kind}` does the same.

The action applying every fix of the file has the kind `source.fixAll`, which editors run on save. In VS Code, turn it on in `settings.json`, or run it with the **Fix All** command:

```json
{
  "editor.codeActionsOnSave": { "source.fixAll": "explicit" }
}
```

In Neovim, `:LspCliceRefactor source.fixAll` applies it.

An action that cannot be applied — a function still used, an enum whose values the code converts to integers — is offered disabled, with the reason, to an editor that shows such actions: VS Code lists it faded in the refactoring menu, and shows the reason when a key bound to the action asks for it.

## Defining Functions

A declared function can be defined inline, after its class, or in the source file a header is compiled with. A defined one can move its body between its declaration and that source file, the declaration staying. On a class name, every member still missing a definition is defined at once.

<!-- BEGIN GENERATED ITEMS: code_actions/define -->

<!-- BEGIN CAPABILITY: supported clangd#445 -->

**Define a declared method**

A method declaration offers an inline body and an out-of-line definition after its class

The out-of-line definition repeats the declaration with `S::` before the name and drops what belongs to the declaration alone, such as default arguments.

```case
tests/code_actions/define/01_method_out_of_line
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Class template member**

The definition of a class template's member carries the template head and the template arguments in its qualifier

Default template arguments are not repeated on the head.

```case
tests/code_actions/define/04_class_template_member
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Constructors, destructors and operators**

Special member functions are defined under the class name they are spelled with

Conversion functions and operators keep their full spelling.

```case
tests/code_actions/define/06_special_members
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Free function declaration**

A declared free function is defined right after its declaration, in the same namespace

The name needs no qualifier inside the namespace; the return type is spelled for that scope.

```case
tests/code_actions/define/07_free_function
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Placement after existing definitions**

When the class already has out-of-line definitions in the file, the new one goes after the last of them

The qualifier follows the scope of that definition, not the class's.

```case
tests/code_actions/define/08_placement_after_definitions
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#445 -->

**Define all missing members**

On the class name, every member function without a definition is defined at once, in declaration order

Members that already have a definition, pure virtuals and defaulted members are left alone.

```case
tests/code_actions/define/09_missing_members
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Missing members from a definition**

Inside an out-of-line definition, the class's remaining undefined members are offered too

This is how a source file completes a class declared elsewhere: the definitions join the ones already there.

```case
tests/code_actions/define/10_missing_from_definition
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#445 -->

**Define in the host source**

In a header, a member can also be defined in the source file the header is compiled with

The definition is fully qualified and joins the class's other definitions in that file; members already defined in some source file are not offered again. Templates, inline functions and functions other files cannot see stay in the header; any other function defined there out of the class is marked `inline`.

```case
tests/code_actions/define/11_host_source
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#445 -->

**Move bodies to the source**

A function defined in a header can move its body to the source file the header is compiled with

The header keeps the declaration, with its default arguments; a deduced return type is spelled out in both places. The definition goes after the class's other definitions in the source file, else into the source file's block of the function's namespace, else at its end. Templates, inline functions and functions other files cannot see keep their bodies in the header.

```case
tests/code_actions/define/26_move_to_host
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#445 -->

**Move bodies into declarations**

A definition in a source file can move its body into the declaration it defines, in the class or in the header

The declaration takes the names the definition gives the parameters, and a function a header defines out of its class becomes `inline`. A body that uses a function or a class the header does not see stays where it is.

```case
tests/code_actions/define/27_move_to_declaration
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Define a nested class**

A class a class declares without defining can be defined out of line, or in the source file the header is compiled with

The definition names the class through its enclosing classes, the shape a private implementation class (`struct Impl;`) takes.

```case
tests/code_actions/define/28_nested_class
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Module Units

In a module, a function an interface declares can be defined, or have its body moved, in an implementation unit of the module, or in the interface's private module fragment; a function an implementation unit defines can be declared in an interface. Each implementation unit or interface is offered apart, those sharing the most with the file first, then one of the same name.

<!-- BEGIN GENERATED ITEMS: code_actions/modules -->

<!-- BEGIN CAPABILITY: supported clice#1162 -->

**Define in the implementation unit**

A module interface's declaration can be defined in an implementation unit of its module, and a definition there can move its body to one

The definition goes into the implementation unit's block of the function's namespace, else at its end. The interface keeps the declaration and its default arguments, and a deduced return type is spelled out in both places. With an implementation unit beside it, the interface takes no private module fragment.

```case
tests/code_actions/modules/01_implementation_unit
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1162 -->

**Define in the private fragment**

A primary module interface that is its module's only unit can define its functions in its private module fragment

The fragment is opened at the end of the file when it has none; one it has takes the definition into its block of the function's namespace.

```case
tests/code_actions/modules/02_private_fragment
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1162 -->

**Declare in the interface**

A function an implementation unit defines can be declared, exported, in an interface unit of its module

The declaration goes into the interface's last block of the function's namespace, else at the end of its purview; the default arguments move to it, and a deduced return type is spelled out in both places. A function with internal linkage is not offered.

```case
tests/code_actions/modules/05_declare_in_interface
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Implementing Interfaces

A class deriving from an abstract base receives a declaration for each pure virtual method it still has to override.

<!-- BEGIN GENERATED ITEMS: code_actions/implement -->

<!-- BEGIN CAPABILITY: supported clangd#1037 -->

**Implement pure virtual methods**

A class deriving from an abstract base receives an `override` declaration for each unimplemented pure virtual method

The declarations go at the end of the class body.

```case
tests/code_actions/implement/01_pure_virtuals
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Pure virtuals through a chain**

Only the methods no class in the chain implemented are declared, and a `class` gets a `public:` label for them

```case
tests/code_actions/implement/02_inheritance_chain
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Constructors

A class receives a constructor that initializes each of its fields from an argument.

<!-- BEGIN GENERATED ITEMS: code_actions/constructor -->

<!-- BEGIN CAPABILITY: supported -->

**Memberwise constructor**

A class receives a constructor taking every field in order, scalars by value and copyable classes by const reference

```case
tests/code_actions/constructor/01_memberwise
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Existing constructor not duplicated**

No constructor is generated when the class already declares one taking as many arguments as it has fields

```case
tests/code_actions/constructor/02_existing_constructor
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Single field is explicit**

A one-field class gets an `explicit` constructor, placed under a `public:` label when the class ends in another section

```case
tests/code_actions/constructor/03_single_field
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Base without a default constructor**

No constructor is generated when a base class needs its own initializer, since the memberwise one initializes fields alone

```case
tests/code_actions/constructor/05_base_without_default
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Move-only fields**

A field whose class moves but does not copy is taken by value and moved from, and an rvalue reference field binds its argument through `std::move`

The file gains `#include <utility>` when nothing declares `std::move` before the class. A class that neither copies nor moves gets no constructor.

```case
tests/code_actions/constructor/07_move_only_fields
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Parameters into Members

A constructor's parameter becomes a member of the class, initialized from it.

<!-- BEGIN GENERATED ITEMS: code_actions/member -->

<!-- BEGIN CAPABILITY: supported clangd#454 -->

**Parameter into a member**

A constructor's parameter becomes a member of the class, initialized from it in the member initializer list

A class taken by value or by rvalue reference is moved into the member when nothing else reads it, else copied; one taken by reference to `const` is copied, and a scalar too. The member goes at the end of the class, under `private:` in a `class`, and follows the class's naming convention for its fields: a trailing `_` or a leading `m_`.

```case
tests/code_actions/member/01_parameter_to_member
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Special Members

A class receives explicit declarations of the default constructor and the copy and move operations the compiler declares for it implicitly: `= default`, or `= delete` where the compiler deletes one; a move the compiler suppresses or deletes is left undeclared.

<!-- BEGIN GENERATED ITEMS: code_actions/special_members -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**Members made explicit**

A class whose members copy and move gains explicit `= default` declarations of its copy and move operations

The declarations are appended to the end of the class body: the default constructor when the class has no constructor, then the copy constructor, move constructor, copy assignment and move assignment. They declare what the compiler declared implicitly, so the uses of the class compile and behave as before; only an aggregate loses its aggregate initialization.

```case
tests/code_actions/special_members/01_defaulted
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**Impossible operations deleted**

A copy operation a member makes impossible is declared `= delete`, and a move it makes impossible is left undeclared

A member class that only moves makes the copy operations impossible; a reference member or a `const` member makes the assignments impossible. The move assignment then stays undeclared: overload resolution never chooses a move the compiler deletes, but would choose one declared `= delete`.

```case
tests/code_actions/special_members/02_deleted
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**Only the missing members**

A class that already declares some operations gets the declarations it lacks, as the compiler has them

A class declaring its move operations gets two `= delete` copy declarations: declaring a move deletes the implicit copies. A class declaring its copy constructor gets its copy assignment and no move declaration: the compiler declares no move there, rvalues are copied by the user's constructor, and a declared move would change that.

```case
tests/code_actions/special_members/03_partial
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**Declarations are public**

The generated declarations go under a `public:` label when the class body ends in another section

```case
tests/code_actions/special_members/04_access
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**Class templates**

A class template's operations follow the language's rules, `= default` where the compiler would declare them, and each instantiation deletes those it cannot perform

`Box<int>` still copies and `Box<MoveOnly>` still only moves. Declaring a move deletes the implicit copies in every instantiation, so a template that declares its move constructor gets `= delete` copy declarations.

```case
tests/code_actions/special_members/05_template
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**Default constructor kept**

A class without a constructor also gains its default constructor, which the declared copy constructor would otherwise remove

It is `= delete` where the compiler deletes it, as for a reference member nothing initializes. On an aggregate the declared constructors end aggregate initialization since C++20: `Point{1, 2}` no longer compiles once the action is applied.

```case
tests/code_actions/special_members/08_default_constructor
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**Rvalues keep copying**

A move the compiler does not declare, or declares deleted, is left undeclared, and rvalues keep copying

A declared destructor or copy operation suppresses the implicit moves; a member that cannot move deletes them, and overload resolution then passes over them. Either way an rvalue is copied today. `= delete` would make it fail to compile, and `= default` on a class with a destructor would move members the user's code copied.

```case
tests/code_actions/special_members/09_undeclared_moves
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Switch Cases

A `switch` over an enum receives a `case` for each enumerator it does not handle yet.

<!-- BEGIN GENERATED ITEMS: code_actions/switch_cases -->

<!-- BEGIN CAPABILITY: supported clangd#807 -->

**Missing enum cases**

A switch over an enum receives the enumerators it does not handle, followed by a `break`

Enumerators sharing a handled value are considered covered.

```case
tests/code_actions/switch_cases/01_missing_cases
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Cases before the default**

With a `default` present, the missing cases go right before it and fall through into it, keeping the behavior

The action is offered from anywhere inside the switch.

```case
tests/code_actions/switch_cases/02_before_default
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Unscoped enum in a namespace**

Enumerators of an unscoped enum are qualified with the enum's namespace when the switch lies outside it

```case
tests/code_actions/switch_cases/03_unscoped_enum
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Complete switch offers nothing**

A switch handling every enumerator, or one over a non-enum value, offers no action

```case
tests/code_actions/switch_cases/04_complete_switch
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Scoped Enums

An unscoped `enum` becomes an `enum class`, its enumerators' uses qualified with its name.

<!-- BEGIN GENERATED ITEMS: code_actions/scopify -->

<!-- BEGIN CAPABILITY: supported -->

**Scope an enum**

An unscoped `enum` becomes an `enum class`, each use of its enumerators qualified with its name

A use already qualified is left alone, and so are the enumerators' own initializers. Comparing two of its values and switching over it with labels that all name it work the same once it is scoped.

```case
tests/code_actions/scopify/01_scopify
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Conversions keep an enum**

An enum whose values the code converts to an integer stays unscoped: the action says where it is converted

A scoped enum converts to nothing implicitly, so `Read | Write` and `flag == 1` would no longer compile. Uses in other files are found through the project's index, which tells their places but not what they do with the values: an enum other files use is not converted either.

```case
tests/code_actions/scopify/02_conversions
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Deduced Types

An `auto` or a `decltype` is replaced by the type it stands for, spelled so that it names that type where it is written.

<!-- BEGIN GENERATED ITEMS: code_actions/deduced_type -->

<!-- BEGIN CAPABILITY: supported -->

**Spelled-out auto types**

An auto declaration offers to replace auto with the type it deduced

Qualifiers and declarators such as `const`, `&` and `*` stay where they are.

```case
tests/code_actions/deduced_type/01_auto_declarations
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Deduced return type**

A function's deduced `auto` return type expands to the deduced type, spelled for the function's scope

```case
tests/code_actions/deduced_type/02_auto_return
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Expand decltype**

A `decltype` specifier expands to the type it denotes, through any `decltype` that type was itself declared with

```case
tests/code_actions/deduced_type/03_decltype
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Unnameable types stay auto**

Lambdas, dependent types, structured bindings and types the declaration cannot name are not expanded

A type cannot be named where it is local to another function, a member type the declaration has no access to, or the type of `sizeof` with no standard name for it declared yet (MSVC compatibility declares `size_t` implicitly).

```case
tests/code_actions/deduced_type/04_unnameable_types
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Names spelled for the scope**

A name drops the enclosing namespaces only as far as the shorter name still finds the same type

A name hidden by a declaration closer to the expansion keeps its qualifier, and one hidden even when fully qualified starts from the global scope.

```case
tests/code_actions/deduced_type/06_shadowed_names
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Standard names of builtin types**

The types of `sizeof`, a pointer difference and `nullptr` expand to their standard names where those are declared

Here a header declares them, as the standard headers do.

```case
tests/code_actions/deduced_type/07_standard_names
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Designated Initializers

A braced initializer of an aggregate names the member each element initializes, and lists the members it leaves out.

<!-- BEGIN GENERATED ITEMS: code_actions/designated -->

<!-- BEGIN CAPABILITY: supported clangd#2559 -->

**Designated initializers**

An aggregate's braced initializer names each member it initializes, and lists the members it leaves out, in declaration order

A member left out is written `.member = {}`, which initializes it as leaving it out did; one with a default member initializer stays out, as that initializer is what it takes. Offered in C++20 and later, and in C.

```case
tests/code_actions/designated/01_designated_initializers
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Argument Comments

A call's arguments are labeled with the names of the parameters they pass, and a label naming the wrong parameter is fixed.

<!-- BEGIN GENERATED ITEMS: code_actions/arguments -->

<!-- BEGIN CAPABILITY: supported clangd#1971 -->

**Argument name comments**

A call's arguments get a `/*name=*/` comment from the names of the parameters they pass

An argument already commented, or one spelling the parameter's own name, is left alone; so are the default arguments the call leaves out.

```case
tests/code_actions/arguments/01_argument_comments
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1971 -->

**Wrong argument comment**

A `/*name=*/` comment naming another parameter than the one its argument passes offers a fix renaming it

The names compare as clang-tidy's `bugprone-argument-comment` compares them: ignoring case, and underscores at either end.

```case
tests/code_actions/arguments/02_wrong_comment
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1877 -->

**Names from parameter comments**

A parameter left unnamed takes its name from a comment written in its place, as many headers name them

`int /* depth */` names the parameter `depth`.

```case
tests/code_actions/arguments/03_commented_parameters
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Reordering Definitions

Out-of-line definitions are reordered to follow the order of their declarations.

<!-- BEGIN GENERATED ITEMS: code_actions/reorder -->

<!-- BEGIN CAPABILITY: supported -->

**Reorder definitions by declaration**

The out-of-line definitions of a class's members are reordered to follow the declaration order in the class

Each definition moves with the comment block directly above it.

```case
tests/code_actions/reorder/01_class_members
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Free functions by declaration order**

From a free function's definition, the definitions of the functions declared alongside it are reordered as declared

```case
tests/code_actions/reorder/03_free_functions
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Definitions using what lies between**

A definition stays where it is when moving it would put it before something it uses, such as a variable or macro defined between the definitions; the others are reordered around it

```case
tests/code_actions/reorder/05_dependencies
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Changing Signatures

Edit the parameters of a function where one of its declarations writes them — reorder, add, remove, rename or retype them — then apply **Apply the new signature everywhere** on that declaration, before saving the file. clice compares the parameters with the ones the index recorded for that declaration, and carries the change to the function's other declarations and definitions, to the overrides of a virtual function, and to every call in the project, as one edit. A parameter keeps its identity by its name, an unnamed one by its type, and one whose name changed by its place.

<!-- BEGIN GENERATED ITEMS: code_actions/signature -->

<!-- BEGIN CAPABILITY: supported clangd#460 -->

**Change a signature**

Parameters edited in one declaration reach the function's other declarations and every call in the project

Reorder, add, remove, rename or retype the parameters where the function is declared, then apply the action there before saving: the definition takes the new parameters, and each call passes its arguments in the new order. A new parameter takes its default argument at the calls, which leave it out where they can.

```case
tests/code_actions/signature/01_parameters_everywhere
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#77 -->

**From the definition**

A definition whose parameters were edited updates its declaration in the header, and its body follows a renamed parameter

```case
tests/code_actions/signature/02_edit_in_definition
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Default arguments**

A call that leaves a parameter to its default keeps doing so where it can, and is passed the default where it no longer can

The default arguments stay on the declaration that writes them, and one written on the definition moves there. A new parameter needs a default for the calls to pass: write one, apply the action, then remove the default if you want, and the action passes it at every call.

```case
tests/code_actions/signature/03_default_arguments
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Overrides change with the base**

A virtual function's overrides take its new parameters, and so do the calls through any of them

Each override's declaration takes the new default arguments too, as a call through it reads its own.

```case
tests/code_actions/signature/04_overrides
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Uses left alone**

What the action cannot change is named in a message once it is applied: a pointer to the function, a call a macro's body writes

The calls through a pointer depend on its type, which the action does not change, and a macro's body may call another function in another expansion.

```case
tests/code_actions/signature/05_left_alone
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Removing Functions

A function nothing uses is removed with all its declarations, in every file of the project.

<!-- BEGIN GENERATED ITEMS: code_actions/remove -->

<!-- BEGIN CAPABILITY: supported clangd#2580 clangd#448 -->

**Remove an unused function**

A function nothing uses is removed with every declaration and definition of it, the comments above them included

The action is offered on the function's name, in a declaration or the definition. Declarations and definitions in other files go too, as the project's index places them.

```case
tests/code_actions/remove/01_unused
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#2580 -->

**A used function stays**

A function still used is not removed: the action says where it is used

An editor shows the reason when the action is asked for by name, as VS Code's refactoring menu does, and leaves the action out of the light bulb. Uses in other files are found through the project's index. A use that spells no name, such as an `alias` attribute naming the function, is not seen.

```case
tests/code_actions/remove/02_used
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Using-Declarations

A `using namespace` gives way to using-declarations or to qualified names, a qualified name gets a using-declaration, and a using-declaration or a type alias takes over the spellings it makes redundant.

<!-- BEGIN GENERATED ITEMS: code_actions/using -->

<!-- BEGIN CAPABILITY: supported clangd#1067 -->

**Using-declarations for a directive**

`using namespace` gives way to a using-declaration for each name of the namespace the file uses

A namespace used through the directive gets a namespace alias. The directive can also be removed with every name it brings qualified, as the next example shows. A using-declaration hides a function's overloads from outside the namespace, which the directive left visible.

```case
tests/code_actions/using/01_using_declarations
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Remove using namespace**

`using namespace` is removed and each name it brings into its scope is qualified

A directive in a block reaches the rest of that block only. The removal is not offered where a name cannot take the qualifier: a dependent call, a literal operator, or a name a macro writes. Operators stay as they are, found through their operands' namespaces.

```case
tests/code_actions/using/02_remove_using_namespace
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Add a using-declaration**

A qualified name gets a using-declaration, and the qualifier goes from the name at the cursor

The using-declaration goes after the file's last one before the use, else before the declaration holding the use. A header's global scope takes none: it would reach every file including the header.

```case
tests/code_actions/using/03_add_using
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1619 -->

**Drop redundant qualifiers**

On a using-declaration, the qualifiers it makes redundant after it are removed

A class's qualifier stays: `Base::f()` calls no override. Where a declaration closer to a use has the same name, the name without its qualifier finds that one instead.

```case
tests/code_actions/using/04_drop_qualifiers
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1619 -->

**Use a type alias**

On a type alias, each later spelling of the type it names is replaced by the alias

Only spellings of the same type, written the same way, are replaced: `geo::Grid<long>` stays.

```case
tests/code_actions/using/05_alias
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#976 -->

**Using-declaration for a correction**

A name the compiler finds only qualified offers a using-declaration beside the qualified spelling

The compiler's correction writes the qualifier at the use; the using-declaration leaves the use as written.

```case
tests/code_actions/using/06_unresolved_name
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Extracting Variables

A selected expression becomes a local variable, declared right before the statement that uses it. It is not offered for an expression the statement evaluates conditionally or repeatedly.

<!-- BEGIN GENERATED ITEMS: code_actions/extract_variable -->

<!-- BEGIN CAPABILITY: supported clangd#446 -->

**Extract a variable**

A selected expression becomes a variable declared right before the statement that uses it

A value is copied into the variable; an object the expression names, such as an array element, is bound by reference, so that writing through the variable still writes the element.

```case
tests/code_actions/extract_variable/01_extract_expression
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#924 -->

**Replace every occurrence**

When the block repeats the expression, one variable can replace every occurrence of it

This is offered where every occurrence has the same value: the expression calls nothing, and nothing it reads is written between the first occurrence and the last.

```case
tests/code_actions/extract_variable/02_all_occurrences
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1197 -->

**Inside macro arguments**

An expression in a macro's argument is extracted to before the statement invoking the macro

The macro must use the argument once and neither stringize nor paste it, as `ADD` does here; where `MAX` evaluates it twice, or `CHECK` prints it, the variable would change what the program does.

```case
tests/code_actions/extract_variable/03_macro_argument
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Inlining Variables

A local variable is replaced by its initializer wherever it is used, and its declaration removed, where the initializer computes the same value at each use.

<!-- BEGIN GENERATED ITEMS: code_actions/inline_variable -->

<!-- BEGIN CAPABILITY: supported clangd#446 -->

**Inline a variable**

A local variable's uses are replaced by its initializer, and its declaration is removed

The action is offered on the declaration and on any use. An initializer that calls nothing can replace any number of uses while nothing it reads changes; parentheses keep its operators together where it lands.

```case
tests/code_actions/inline_variable/01_inline_uses
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Calls stay computed once**

An initializer that calls a function is inlined only into a single use in the next statement

Inlined anywhere else, the call would run more than once, or after code it ran before.

```case
tests/code_actions/inline_variable/02_computed_once
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**References inline as their object**

A reference is replaced by the expression naming its object, writes through it included

That expression must keep naming the same object at every use.

```case
tests/code_actions/inline_variable/04_references
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Extracting Functions

Selected statements, or a selected expression, become a new function, and a call to it takes their place.

<!-- BEGIN GENERATED ITEMS: code_actions/extract_function -->

<!-- BEGIN CAPABILITY: supported clangd#698 -->

**Extract statements into a function**

Selected statements become a function declared before the enclosing one, and a call replaces them

What the statements read of the enclosing function become parameters, in the order they are declared: a number or a pointer is passed by value, anything else by reference to const, and what the statements write by reference.

```case
tests/code_actions/extract_function/01_statements
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#698 -->

**Expression into a function**

A selected expression becomes a function returning its value, called where the expression was

An expression naming an object, rather than computing a value, is returned by reference.

```case
tests/code_actions/extract_function/02_expression
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#653 -->

**Statements that return**

Statements returning on every path move whole, and the call returns what the new function returns

The new function has the enclosing one's return type as written: an `auto` stays `auto`, so the type is deduced from the same expressions.

```case
tests/code_actions/extract_function/03_return_values
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Code using its class**

Code using the object or the names of its class becomes a private member of that class

A member written in the class is defined there; one defined out of line gets a declaration in the class and a definition before it. The new member is `const` where the enclosing one is.

```case
tests/code_actions/extract_function/04_members
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Braces

Braces around a single statement, or around statements that need no scope of their own, are removed.

<!-- BEGIN GENERATED ITEMS: code_actions/braces -->

<!-- BEGIN CAPABILITY: supported -->

**Braces around one statement**

The braces around the single statement of an `if`, `else`, `for` or `while` can be removed

The action is offered on the braces and on the keyword the block belongs to; the statement keeps its own lines.

```case
tests/code_actions/braces/01_branch_body
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Standalone blocks**

A block standing among other statements gives its statements to the code around it

Among other statements its lines move out to the block's own indentation; under a `case` label they stay under the label. A block declaring something keeps its braces, which end the declaration's scope and lifetime.

```case
tests/code_actions/braces/03_standalone_block
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Dangling else**

Braces whose removal would hand an `else` to an inner `if` stay

The `else` would then belong to the `if` the block ends with, and run in other cases than before. A block the `else` does not follow loses its braces as usual.

```case
tests/code_actions/braces/04_dangling_else
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## If Branches

An `if` with an `else` trades its branches and negates its condition.

<!-- BEGIN GENERATED ITEMS: code_actions/if_branches -->

<!-- BEGIN CAPABILITY: supported -->

**Swap the branches**

An `if` with an `else` trades its two branches and takes the negated condition

The action is offered on the `if` up to its closing parenthesis and on the `else`; each branch moves with its layout and the comments inside it.

```case
tests/code_actions/if_branches/01_swap_branches
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Negated conditions**

The condition is negated in its shortest form

A leading `!` is dropped and a built-in comparison turns into its opposite. Any other condition is negated with a `!`, parenthesized when it needs it.

```case
tests/code_actions/if_branches/02_negated_conditions
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Else-if chains**

In an `else if` chain only the last `if`, the one with a plain `else`, swaps its branches

The earlier links have no single branch to trade with. An `else` that ends in an `if` without an `else` of its own is not swapped either: the `else` would move behind it and belong to it.

```case
tests/code_actions/if_branches/03_else_if_chains
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Swapping Operands

The operands of a binary operator trade places where the swap keeps the meaning.

<!-- BEGIN GENERATED ITEMS: code_actions/swap -->

<!-- BEGIN CAPABILITY: supported -->

**Swap the operands**

A binary operator's operands trade places, a relation turning into its mirror: `a < b` becomes `b > a`

Offered for the built-in operators whose operands commute or mirror, when neither operand calls or changes anything; never for `&&` and `||`, whose right operand runs only as the left one lets it. Parentheses keep the grouping where the moved operand would group the other way.

```case
tests/code_actions/swap/01_swap_operands
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Raw Strings

A string literal turns from its escaped form into a raw one and back, holding the same characters.

<!-- BEGIN GENERATED ITEMS: code_actions/raw_strings -->

<!-- BEGIN CAPABILITY: supported -->

**Escaped to raw string**

A string literal with simple escape sequences becomes a raw string literal holding the same characters

A `\n` becomes a line break and a `\t` a tab inside the raw literal, and `\\`, `\"`, `\'` and `\?` lose their backslash. A literal without escapes is left alone, and so is one with any other escape: a numeric or universal character, a `\r`, a line splice.

```case
tests/code_actions/raw_strings/01_to_raw
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Raw to escaped string**

A raw string literal becomes an escaped string literal on one line

Backslashes and quotes are escaped, line breaks become `\n` and tabs `\t`.

```case
tests/code_actions/raw_strings/02_to_escaped
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Macros

A macro invocation is replaced by the code it expands to, fully or one level at a time.

<!-- BEGIN GENERATED ITEMS: code_actions/macro -->

<!-- BEGIN CAPABILITY: supported -->

**Expand a macro invocation**

A macro invocation is replaced by the tokens it expands to

Arguments are substituted; the action is offered from the macro name or anywhere inside its arguments.

```case
tests/code_actions/macro/01_expand_macro
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Nested macros expand fully**

A macro whose body invokes other macros expands to the final tokens

```case
tests/code_actions/macro/02_nested_expansion
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#820 -->

**Expand a macro one level**

A macro invocation can also be replaced by its own body alone, the macros that body invokes left as written

The arguments are put in as written, not expanded first as the preprocessor does, and stringized and pasted as the body says.

```case
tests/code_actions/macro/09_one_level
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Missing Includes and Imports

A name the file does not reach offers what brings it: the header declaring it, from the standard library or from the project, or the import of the module exporting it.

<!-- BEGIN GENERATED ITEMS: code_actions/include -->

<!-- BEGIN CAPABILITY: supported -->

**Standard library include**

An unresolved standard library name offers the header declaring it, from the standard library mapping

The directive goes after the includes at the top of the file.

```case
tests/code_actions/include/01_standard_library
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Include for a project symbol**

A name declared in a project header the file does not include offers that header, spelled relative to the file

The candidates come from the project index: `lib.h` is known because another source file includes it.

```case
tests/code_actions/include/02_project_header
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**First include of a file**

A file without includes receives the directive at its start, after a `#pragma once` when there is one

```case
tests/code_actions/include/03_no_include_yet
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Includes under conditionals**

An include nested in a feature condition is not where a directive that must always apply goes: it follows the last one at the file's own level, or the include guard

```case
tests/code_actions/include/04_conditional_includes
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Imports for module names**

A name only a module declares offers the module's import, and a file using modules imports a header's name that a module exports

The standard library's names come with `import std;` where the project builds the `std` module, and
a header's name another module re-exports with that module's import; a file using no modules
includes the header instead. An unqualified C name (`printf`) takes its header everywhere: `std`
exports nothing of the global namespace.

```case
tests/code_actions/include/25_module_imports
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Include Cleaner

When `[diagnostics.include_cleaner]` reports unused or missing direct includes, quick fixes remove unused directives, mark them with `// IWYU pragma: keep`, insert missing headers, or clean up all includes in the file at once.

<!-- BEGIN GENERATED ITEMS: code_actions/include_cleaner -->

<!-- BEGIN CAPABILITY: supported -->

**Include cleaner quick fixes**

Quick fixes remove unused includes, add IWYU keep pragmas, or insert missing direct includes

Individual and batch actions ("Remove all unused includes", "Add all missing includes", and "Fix all includes") respect `[code_completion]` delimiter rules and `.clang-format` include categories, and are kept out of `source.fixAll` so saving never deletes headers automatically.

```case
tests/code_actions/include_cleaner/01_quick_fixes
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Declaring from Usage

A call to a function or a method nothing declares offers its declaration, its types taken from the call.

<!-- BEGIN GENERATED ITEMS: code_actions/create -->

<!-- BEGIN CAPABILITY: supported clangd#467 -->

**Declare a called function**

A call to a function nothing declares offers its declaration, its parameter types taken from the arguments

The declaration goes before the function holding the call, in the same namespace. A parameter is named after the variable passed to it, and a class is taken by reference to `const`. The return type comes from the use: `void` for a call standing alone, the type of the variable it initializes, `bool` for a condition, the return type of the function returning it. Where the use does not tell, as for `auto made = make();`, nothing is offered; nor where the file declares the function after the call, whose declaration is the one to move up.

```case
tests/code_actions/create/01_free_function
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#467 -->

**Declare a called method**

A call of a method the class lacks offers its declaration in the class

The method is `const` when called on a `const` object. It is declared under `public:` when called from outside the class, under `private:` when the class's own methods call it, and goes into the class's header when the class is defined there.

```case
tests/code_actions/create/02_member
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Nested Definitions

A function defined inside another function's body moves out of it, or becomes a lambda.

<!-- BEGIN GENERATED ITEMS: code_actions/nested -->

<!-- BEGIN CAPABILITY: supported clangd#996 -->

**Nested function definition**

A function definition written in another function's body, which the language rejects, can move out before that function or become a lambda

Moving it out is offered while its text names nothing of the function around it, and its name is free there; a macro counts as no name of the function's, whatever it expands to. The lambda captures by reference when it names anything of the scope it stands in, and nothing otherwise, so that it still converts to a function pointer; it is offered unless the function calls itself, which a lambda cannot do by its name.

```case
tests/code_actions/nested/01_nested_definition
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Diagnostic Fixes

A diagnostic under the selection offers its fix as a quick fix, the compiler's and clang-tidy's alike, and, where the file has others of its kind, a second quick fix applying all their fixes at once. A fix of theirs that would edit inside a macro definition or another file is not offered. A member defined out of its class, which does not declare it, can be declared in the class.

<!-- BEGIN GENERATED ITEMS: code_actions/fix -->

<!-- BEGIN CAPABILITY: supported -->

**Compiler fix**

A fix the compiler attaches to its diagnostic is offered as a quick fix

The title spells out a single edit.

```case
tests/code_actions/fix/01_compiler_fix
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**clang-tidy fix**

A clang-tidy finding's fix is offered as a quick fix

Without a `.clang-tidy` above the file, a small default set of checks runs.

```case
tests/code_actions/fix/02_tidy_fix
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Fixes from notes**

Each note that carries a fix offers it as a quick fix, titled by the note

```case
tests/code_actions/fix/03_note_fixes
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#2454 -->

**Declare a defined member**

A member function defined out of its class, which declares no such member, can be declared in the class

The declaration goes into the class, public or private, wherever the class is written, and the default arguments move to it.

```case
tests/code_actions/fix/06_undeclared_member
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#830 -->

**Every fix of a kind**

Beside a diagnostic's fix, another fixes every diagnostic of its kind in the file at once

Here the two unused namespace aliases go, and the extra tokens after `#endif`, of another kind, stay.

```case
tests/code_actions/fix/07_every_fix_of_a_kind
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Applying Every Fix

One action applies every fix the file's warnings carry, the compiler's and clang-tidy's, as an editor runs it on save. It takes the fixes the warnings carry themselves: not those of their notes, which are alternatives to choose from, nor those of errors, which are the compiler's guess at what was meant. Of two fixes changing the same text, or made at one place, the second waits for the next run, once the file compiled with the first.

<!-- BEGIN GENERATED ITEMS: code_actions/fix_all -->

<!-- BEGIN CAPABILITY: supported clangd#1446 -->

**Apply every fix**

One action applies every fix the file's warnings carry, the compiler's and clang-tidy's, wherever the cursor is

It is the `source.fixAll` action an editor runs on save. A fix a note carries is left out, as clang-tidy's `--fix` leaves it: the unused using-declaration stays, whose removal its note offers.

```case
tests/code_actions/fix_all/01_every_fix
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1446 -->

**Errors are left alone**

The fixes of errors are not applied with the others: each stays a quick fix to choose

An error's fix is the compiler's guess at what was meant. Here the correction of `totl` to `total` would compile, and could be another name than the one intended.

```case
tests/code_actions/fix_all/02_errors_left
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Formatting

Generated text is formatted with the project's clang-format style when one applies to the file, so a definition or a block of `case` labels lands in the surrounding code's layout.

<!-- BEGIN GENERATED ITEMS: code_actions/formatting -->

<!-- BEGIN CAPABILITY: supported -->

**Project formatting style**

Generated code follows the clang-format style that applies to the file

Without a `.clang-format` above the file, or with `DisableFormat`, the text keeps the layout shown in the other examples.

```case
tests/code_actions/formatting/01_project_style
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Known Limitations

- A definition placed in the host source, or in another unit of a module, goes after the last definition of the class's members the index knows in that file, else into that file's block of the function's namespace, else at the end of the file. Which source file hosts a header follows the header's compilation context.
- Members already defined in another source file are left out of a "define missing members" action only when the project index knows that definition; while the index does not hold the file defining them, every undefined member is offered.
- In a class template, the special members action recognizes a copy or move the class declares only when its parameter names the class itself: one spelled through a type that becomes the class only in an instantiation (`std::pair`'s conditional copy assignment), or followed by a parameter pack, is declared again, and the class no longer compiles. The copies it declares take a `const` parameter, which an instantiation whose member copies only from a non-const object (`std::auto_ptr`) deletes.
- Missing-include candidates come from the standard library mapping and from headers the project index has seen; a header no indexed source file includes is not suggested.
- Only a body moved into a declaration is checked, for the declarations it names coming before it; what a using-directive, a macro or the destination's own declarations change is not, and moved code may not compile.
- Changing a signature works from the file as the index last read it: apply it before saving, with no other unsaved change in the file. It is not offered on constructors, operators or variadic functions.
- Removing a function and scoping an enum learn of the uses in other files from the project index: while it does not hold every file of the build yet, or a file changed since it was indexed names them, the actions are offered disabled.
- An enum that other files use is not scoped: the index tells where they use it, not whether they convert its values to integers.
- The using-declarations replacing a `using namespace` cover the names the file itself writes after the directive; a header the file includes after the directive is not read.
- Extracting every occurrence of an expression, or inlining a variable into several uses, assumes that the calls in between leave what the expression reads unchanged.
- Extracting a function is not offered in a function template or a generic lambda, nor, for code that needs its class, from a member function whose class is defined in another file.
