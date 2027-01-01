# 代码操作

<!-- The cards in the sections below are generated from the documented cases
     in tests/code_actions/. Do not edit the regions between the
     GENERATED markers by hand — edit the cases' README.md and run
     `pixi run docs-update`. -->

clice 针对选区提供代码操作：依据编译器掌握的信息生成或改写代码的重构、为文件尚未触及的名称提供的快速修复，以及编译器和 clang-tidy 附在诊断上的修复，这些修复既可逐个应用，也可一次全部应用。每项操作在给出时就已计算完毕，应用时无需再等待第二次请求；编辑内容附带计算时所依据的文档版本，一旦缓冲区已继续修改，编辑器就会拒绝应用。同一批操作也可通过 `clice inspect code-action` 以无头方式运行。

每项操作都锚定在选区覆盖的最内层结构上——方法声明、类名、`switch`、`auto`——从而保持列表简短：点击方法名给出适用于该方法的操作，点击类名给出适用于该类的操作。

## 执行操作

在 VS Code 中，光标处的操作可通过灯泡图标或 `Ctrl+.` 打开，重构还会列在编辑器右键菜单的 **Refactor...** 中（`Ctrl+Shift+R`）。重命名符号（`F2`）是独立的请求，不属于代码操作。

每种重构都有各自的代码操作种类（kind），编辑器可以只请求其中一种：

| 操作                                                                                              | 种类                                             |
| ------------------------------------------------------------------------------------------------- | ------------------------------------------------ |
| 就地定义方法，或将函数体移入其声明                                                                | `refactor.rewrite.define.inline`                 |
| 定义函数，或将其函数体移到别处                                                                    | `refactor.rewrite.define.outOfLine`              |
| 定义类中缺失的成员                                                                                | `refactor.rewrite.define.missing`                |
| 在所属模块的接口中声明函数                                                                        | `refactor.rewrite.declare`                       |
| 实现纯虚方法                                                                                      | `refactor.rewrite.implementPureVirtuals`         |
| 生成逐成员构造函数                                                                                | `refactor.rewrite.generateMemberwiseConstructor` |
| 以构造函数参数初始化成员                                                                          | `refactor.rewrite.memberFromParameter`           |
| 声明隐式的特殊成员                                                                                | `refactor.rewrite.declareSpecialMembers`         |
| 为 switch 补全缺失的枚举分支                                                                      | `refactor.rewrite.populateSwitch`                |
| 将枚举转为有作用域枚举                                                                            | `refactor.rewrite.scopifyEnum`                   |
| 展开推导类型                                                                                      | `refactor.rewrite.expandDeducedType`             |
| 改用指定初始化器（designated initializers）                                                       | `refactor.rewrite.designatedInitializers`        |
| 添加实参名注释                                                                                    | `refactor.rewrite.argumentComments`              |
| 按声明顺序重排定义                                                                                | `refactor.rewrite.reorderDefinitions`            |
| 将函数的新签名应用到各处                                                                          | `refactor.rewrite.changeSignature`               |
| 删除未使用的函数                                                                                  | `refactor.rewrite.removeFunction`                |
| 将 `using namespace` 替换为 using 声明（using-declarations）                                      | `refactor.rewrite.usingDeclarations`             |
| 删除 `using namespace`，并为它引入的名称加上限定                                                  | `refactor.rewrite.removeUsingNamespace`          |
| 为带限定的名称添加 using 声明                                                                     | `refactor.rewrite.addUsing`                      |
| 去掉因 using 声明或别名而变得多余的限定符                                                         | `refactor.rewrite.dropQualifiers`                |
| 提取变量                                                                                          | `refactor.extract.variable`                      |
| 内联变量                                                                                          | `refactor.inline.variable`                       |
| 提取函数                                                                                          | `refactor.extract.function`                      |
| 移除语句外的花括号                                                                                | `refactor.rewrite.removeBraces`                  |
| 交换 `if` 的两个分支                                                                              | `refactor.rewrite.swapIfBranches`                |
| 交换二元运算符的操作数                                                                            | `refactor.rewrite.swapOperands`                  |
| 在原始字符串与转义字符串之间转换                                                                  | `refactor.rewrite.toggleRawString`               |
| 展开宏                                                                                            | `refactor.inline.macro`                          |
| 将宏展开一层                                                                                      | `refactor.inline.macroOneLevel`                  |
| 添加头文件包含、模块导入或 using 声明，声明被调用的函数，移出嵌套定义，修正实参注释，应用诊断修复 | `quickfix`                                       |

VS Code 扩展为每种重构提供了一条命令，命令名为 `clice.` 加上对应种类，在命令面板中的标题取自该操作（“clice: Add Missing Enum Cases to Switch”）。若只给出一个候选操作则立即应用，否则让你选择。可在 `keybindings.json` 中为其绑定快捷键：

```json
{
  "key": "ctrl+alt+s",
  "command": "clice.refactor.rewrite.populateSwitch",
  "when": "editorLangId == cpp"
}
```

一个种类也涵盖其下属子种类：传入 `refactor.rewrite.define` 时，VS Code 自带的 `editor.action.codeAction` 命令会列出定义光标处函数的所有方式。

```json
{
  "key": "ctrl+alt+d",
  "command": "editor.action.codeAction",
  "args": { "kind": "refactor.rewrite.define", "apply": "ifSingle" },
  "when": "editorLangId == cpp"
}
```

在 Neovim 中，`:LspCliceRefactor {kind}` 的效果相同。

应用文件中全部修复的操作，其种类为 `source.fixAll`，编辑器会在保存时运行它。在 VS Code 中，可在 `settings.json` 中开启它，或通过 **Fix All** 命令运行：

```json
{
  "editor.codeActionsOnSave": { "source.fixAll": "explicit" }
}
```

在 Neovim 中，`:LspCliceRefactor source.fixAll` 会应用该操作。

无法应用的操作——例如仍被使用的函数、其值被代码转换为整数的枚举——会以禁用状态连同原因一起提供给能显示此类操作的编辑器：VS Code 在重构菜单中将其显示为灰色，并在绑定到该操作的快捷键请求它时显示原因。

## 定义函数

已声明的函数可以就地定义、在所属类之后定义，或定义到与头文件一同编译的源文件中。已定义的函数可以将函数体在声明处与该源文件之间来回移动，声明本身保留。在类名上执行操作时，所有尚未定义的成员会一次性生成定义。

<!-- BEGIN GENERATED ITEMS: code_actions/define -->

<!-- BEGIN CAPABILITY: supported clangd#445 -->

**定义已声明的方法**

方法声明处既可就地补出函数体，也可在所属类之后生成类外定义

类外定义复写声明并在函数名前加上 `S::`，同时去掉默认实参等仅属于声明的部分。

```case
tests/code_actions/define/01_method_out_of_line
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**类模板成员**

类模板成员的定义带有模板头，并在限定符中写出模板实参

模板头中不会重复默认模板实参。

```case
tests/code_actions/define/04_class_template_member
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**构造函数、析构函数与运算符**

特殊成员函数按其书写时使用的类名生成定义

转换函数和运算符保留完整写法。

```case
tests/code_actions/define/06_special_members
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**自由函数声明**

已声明的自由函数紧接声明之后、在同一命名空间内生成定义

命名空间内的函数名无需限定符；返回类型采用适用于该作用域的写法。

```case
tests/code_actions/define/07_free_function
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**放在已有定义之后**

若该类在当前文件中已有类外定义，新定义会放在最后一个之后

限定符遵循那个定义所在的作用域，而非类声明所在的作用域。

```case
tests/code_actions/define/08_placement_after_definitions
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#445 -->

**定义所有缺失的成员**

在类名处，所有尚无定义的成员函数会按声明顺序一次性生成定义

已有定义的成员、纯虚方法以及默认化（defaulted）成员保持不变。

```case
tests/code_actions/define/09_missing_members
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**从定义处补全缺失成员**

在类外定义内部，同样可以为该类其余未定义的成员生成定义

源文件正是这样补全在他处声明的类的：新定义会并入文件中已有的定义之后。

```case
tests/code_actions/define/10_missing_from_definition
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#445 -->

**定义到宿主源文件中**

在头文件中，成员还可以定义到与该头文件一同编译的源文件里

生成的定义带完整限定符，并与该类在目标文件中的其他定义放在一起；已在某个源文件中定义过的成员不再提供此操作。模板、内联函数以及对其他文件不可见的函数仍留在头文件中；其余在头文件中于类外定义的函数都会标上 `inline`。

```case
tests/code_actions/define/11_host_source
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#445 -->

**将函数体移到源文件**

头文件中定义的函数可以将函数体移到与该头文件一同编译的源文件中

头文件保留声明及其默认实参；推导的返回类型在两处都会展开为具体类型。定义放在源文件中该类其他定义之后；若没有，则放入源文件中该函数所属命名空间的块内；再没有则放在文件末尾。模板、内联函数以及对其他文件不可见的函数，函数体仍留在头文件中。

```case
tests/code_actions/define/26_move_to_host
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#445 -->

**将函数体移入声明**

源文件中的定义可以将函数体移入它所定义的那条声明，无论声明位于类中还是头文件中

声明会改用定义为形参取的名字；头文件在类外定义的函数会标上 `inline`。函数体若用到了头文件看不到的函数或类，则留在原处。

```case
tests/code_actions/define/27_move_to_declaration
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**定义嵌套类**

类中只声明而未定义的类，可以在类外定义，或定义到与头文件一同编译的源文件中

定义经由外围类逐层限定该类的名称，私有实现类（`struct Impl;`）正是这种形式。

```case
tests/code_actions/define/28_nested_class
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 模块单元

在模块中，接口声明的函数可以定义到该模块的某个实现单元或接口的私有模块片段中，已有的函数体也可以移到那里；实现单元定义的函数可以在接口中声明。每个实现单元或接口各自作为一个操作提供：与当前文件共享内容最多的排在最前，其次是与它同名的那个。

<!-- BEGIN GENERATED ITEMS: code_actions/modules -->

<!-- BEGIN CAPABILITY: supported clice#1162 -->

**定义到实现单元中**

模块接口中的声明可以定义到所属模块的某个实现单元中，接口中的定义也可以将函数体移到实现单元

定义放入实现单元中该函数所属命名空间的块内，否则放在文件末尾。接口保留声明及其默认实参，推导的返回类型在两处都会展开为具体类型。接口旁已有实现单元时，就不会再为它开启私有模块片段。

```case
tests/code_actions/modules/01_implementation_unit
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1162 -->

**定义到私有模块片段中**

作为模块唯一单元的主模块接口，可以在其私有模块片段中定义自己的函数

文件中还没有私有模块片段时，会在文件末尾开启一个；已有的片段则将定义放入其中该函数所属命名空间的块内。

```case
tests/code_actions/modules/02_private_fragment
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1162 -->

**在接口中声明**

实现单元定义的函数可以在所属模块的接口单元中声明并导出

声明放入接口中该函数所属命名空间的最后一个块内，否则放在其模块辖域（purview）的末尾；默认实参随之移到声明上，推导的返回类型在两处都会展开为具体类型。具有内部链接的函数不提供此操作。

```case
tests/code_actions/modules/05_declare_in_interface
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 实现接口

继承自抽象基类的派生类会为每个仍需重写的纯虚方法获得一条声明。

<!-- BEGIN GENERATED ITEMS: code_actions/implement -->

<!-- BEGIN CAPABILITY: supported clangd#1037 -->

**实现纯虚方法**

继承自抽象基类的派生类会为每个尚未实现的纯虚方法补上一条 `override` 声明

这些声明插入在类体末尾。

```case
tests/code_actions/implement/01_pure_virtuals
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**继承链上的纯虚方法**

只声明整条继承链上没有任何类实现过的方法，且 `class` 会为它们加上 `public:` 标签

```case
tests/code_actions/implement/02_inheritance_chain
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 构造函数

为类生成构造函数，用对应参数初始化每个字段。

<!-- BEGIN GENERATED ITEMS: code_actions/constructor -->

<!-- BEGIN CAPABILITY: supported -->

**逐成员构造函数**

为类生成按顺序接收每个字段的构造函数，标量按值传递，可拷贝的类按 const 引用传递

```case
tests/code_actions/constructor/01_memberwise
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**不重复生成已有构造函数**

若类已声明了参数个数与字段数相同的构造函数，则不再生成

```case
tests/code_actions/constructor/02_existing_constructor
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**单字段构造函数带 explicit**

只有一个字段的类会生成 `explicit` 构造函数；若类末尾处于其他访问控制段，则放在 `public:` 标签之下

```case
tests/code_actions/constructor/03_single_field
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**基类无默认构造函数**

若基类需要显式初始化，则不会生成构造函数，因为逐成员构造函数只初始化字段

```case
tests/code_actions/constructor/05_base_without_default
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**仅可移动的字段**

类型可移动但不可拷贝的字段按值接收并移动构造，右值引用字段则经 `std::move` 绑定传入的实参

文件会补上 `#include <utility>`，只要类之前尚未声明 `std::move`。既不可拷贝也不可移动的类不会生成构造函数。

```case
tests/code_actions/constructor/07_move_only_fields
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 参数转为成员

构造函数的参数转为类的成员，并由该参数初始化。

<!-- BEGIN GENERATED ITEMS: code_actions/member -->

<!-- BEGIN CAPABILITY: supported clangd#454 -->

**将参数转为成员**

构造函数的参数转为类的成员，并在成员初始化列表中由该参数初始化

按值或按右值引用接收的类类型参数若没有其他地方读取，会移动进成员，否则拷贝；按 `const` 引用接收的参数会被拷贝，标量也是如此。成员放在类的末尾，在 `class` 中位于 `private:` 之下，并遵循该类字段的命名约定：尾随 `_` 或前缀 `m_`。

```case
tests/code_actions/member/01_parameter_to_member
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 特殊成员

编译器为类隐式声明的默认构造函数、拷贝操作和移动操作，会显式写进类中：写作 `= default`，编译器删除的写作 `= delete`；编译器抑制或删除的移动操作则不予声明。

<!-- BEGIN GENERATED ITEMS: code_actions/special_members -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**成员显式声明**

类的成员可拷贝、可移动时，类的拷贝和移动操作都会获得显式的 `= default` 声明

这些声明附加在类体末尾：类没有构造函数时先是默认构造函数，然后依次是拷贝构造函数、移动构造函数、拷贝赋值运算符、移动赋值运算符。它们声明的正是编译器原本隐式声明的内容，因此该类的各处使用都照常编译，行为也与之前相同；只有聚合类型会失去聚合初始化。

```case
tests/code_actions/special_members/01_defaulted
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**无法实现的操作声明为 delete**

成员使之无法实现的拷贝操作声明为 `= delete`，无法实现的移动操作则不予声明

类型只能移动的成员使拷贝操作无法实现；引用成员或 `const` 成员使赋值无法实现。此时移动赋值不予声明：重载决议（overload resolution）从不选择编译器删除的移动操作，却会选中声明为 `= delete` 的那一个。

```case
tests/code_actions/special_members/02_deleted
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**只生成缺失的成员**

已经声明了部分操作的类只会补上所缺的声明，写法与编译器的处理一致

声明了移动操作的类会获得两条 `= delete` 拷贝声明：声明移动操作会删除隐式的拷贝操作。声明了拷贝构造函数的类会获得拷贝赋值，但不会获得移动声明：编译器在这种情况下不声明移动操作，右值由用户编写的构造函数拷贝，声明移动操作就会改变这一点。

```case
tests/code_actions/special_members/03_partial
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**声明为 public**

当类体结束于其他访问段时，生成的声明放在 `public:` 标签之下

```case
tests/code_actions/special_members/04_access
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**类模板**

类模板的操作遵循语言规则，编译器会声明的操作写作 `= default`，每个实例化再删除自己无法执行的操作

`Box<int>` 依然可以拷贝，`Box<MoveOnly>` 依然只能移动。声明移动操作会在每个实例化中删除隐式的拷贝操作，因此声明了移动构造函数的模板会获得 `= delete` 拷贝声明。

```case
tests/code_actions/special_members/05_template
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**保留默认构造函数**

没有构造函数的类还会获得默认构造函数，否则显式声明的拷贝构造函数会让它消失

编译器会删除默认构造函数时，它声明为 `= delete`，例如类中有一个没有任何初始化的引用成员。对聚合类型而言，自 C++20 起，声明了构造函数就不能再进行聚合初始化：应用此操作后，`Point{1, 2}` 将无法通过编译。

```case
tests/code_actions/special_members/08_default_constructor
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clice#1111 -->

**右值照旧拷贝**

编译器未声明或声明为删除的移动操作不予声明，右值照旧拷贝

声明了析构函数或拷贝操作，编译器就不再隐式声明移动操作；无法移动的成员则会删除隐式的移动操作，重载决议随即跳过它们。无论哪种情况，当前代码都会拷贝右值。写成 `= delete` 会让这样的代码无法编译，而在带析构函数的类上写成 `= default`，则会移动用户代码原本拷贝的成员。

```case
tests/code_actions/special_members/09_undeclared_moves
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## switch 分支

针对枚举的 `switch` 会为每个尚未处理的枚举项补上一条 `case` 分支。

<!-- BEGIN GENERATED ITEMS: code_actions/switch_cases -->

<!-- BEGIN CAPABILITY: supported clangd#807 -->

**缺失的枚举分支**

针对枚举的 switch 会补上尚未处理的枚举项，每项后接一条 `break`

与已处理值相等的枚举项视为已覆盖。

```case
tests/code_actions/switch_cases/01_missing_cases
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**插在 default 之前的分支**

存在 `default` 时，缺失的分支会紧插在它前面并直落（fall through）进入其中，保持原有行为

在 switch 内部的任意位置都会提供该操作。

```case
tests/code_actions/switch_cases/02_before_default
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**命名空间中的无作用域枚举**

若 switch 位于枚举所属命名空间之外，无作用域枚举的枚举项会带上该命名空间限定

```case
tests/code_actions/switch_cases/03_unscoped_enum
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**完整的 switch 不提供操作**

已处理全部枚举项的 switch，或针对非枚举值的 switch，不提供任何操作

```case
tests/code_actions/switch_cases/04_complete_switch
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 有作用域枚举

无作用域的 `enum` 转为 `enum class`，其枚举项的各处使用都加上枚举名限定。

<!-- BEGIN GENERATED ITEMS: code_actions/scopify -->

<!-- BEGIN CAPABILITY: supported -->

**为枚举加上作用域**

无作用域的 `enum` 转为 `enum class`，枚举项的每处使用都加上枚举名限定

已带限定的使用保持不变，枚举项自身的初始化式也一样。比较该枚举的两个值，以及标签全部指名该枚举的 switch，在加上作用域后都照常工作。

```case
tests/code_actions/scopify/01_scopify
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**有转换的枚举保持不变**

代码将其值转换为整数的枚举保持无作用域：操作会指出转换发生在哪里

有作用域枚举不会隐式转换为任何类型，因此 `Read | Write` 和 `flag == 1` 将无法再通过编译。其他文件中的使用通过项目索引查找，索引能给出位置，却无法说明它们如何使用这些值：因此其他文件用到的枚举同样不会转换。

```case
tests/code_actions/scopify/02_conversions
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 推导类型

将 `auto` 或 `decltype` 替换为其所代表的类型，并采用在书写位置能够指代该类型的写法。

<!-- BEGIN GENERATED ITEMS: code_actions/deduced_type -->

<!-- BEGIN CAPABILITY: supported -->

**展开 auto 类型**

auto 声明处可将 auto 替换为推导出的类型

`const`、`&` 和 `*` 等限定符与声明符保留在原位。

```case
tests/code_actions/deduced_type/01_auto_declarations
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**推导的返回类型**

函数由 `auto` 推导出的返回类型会展开为具体类型，采用适用于该函数作用域的写法

```case
tests/code_actions/deduced_type/02_auto_return
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**展开 decltype**

`decltype` 说明符会展开为它所表示的类型，若该类型本身也是用 `decltype` 声明的则继续穿透展开

```case
tests/code_actions/deduced_type/03_decltype
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**无法命名的类型保持 auto**

Lambda、依赖类型、结构化绑定（structured bindings）以及在声明处无法命名的类型不会展开

属于另一个函数局部的类型、当前声明无权访问的成员类型，以及尚未声明标准名称时 `sizeof` 的结果类型都无法命名（MSVC 兼容模式会隐式声明 `size_t`）。

```case
tests/code_actions/deduced_type/04_unnameable_types
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**按作用域书写的名称**

名称省去外层命名空间时，以缩短后的名称仍能查找到同一类型为限

被离展开处更近的声明遮蔽的名称会保留限定符；若连带限定符的名称也被遮蔽，则从全局作用域写起。

```case
tests/code_actions/deduced_type/06_shadowed_names
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**内置类型的标准名称**

`sizeof`、指针差值和 `nullptr` 的类型在对应标准名称已声明的位置会展开为标准名称

本例由头文件声明这些名称，与标准头文件的做法一致。

```case
tests/code_actions/deduced_type/07_standard_names
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 指定初始化器

聚合类型的花括号初始化器写明每个元素所初始化的成员，并列出它省略的成员。

<!-- BEGIN GENERATED ITEMS: code_actions/designated -->

<!-- BEGIN CAPABILITY: supported clangd#2559 -->

**指定初始化器**

聚合类型的花括号初始化器写明它初始化的每个成员，并列出它省略的成员，全部按声明顺序排列

省略的成员写作 `.member = {}`，其初始化效果与省略时相同；带默认成员初始化器的成员仍然省略，因为它取的正是该初始化器的值。此操作在 C++20 及以后的标准和 C 中提供。

```case
tests/code_actions/designated/01_designated_initializers
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 实参注释

调用的各实参会标上所传参数的名称，指错参数的标注会被修正。

<!-- BEGIN GENERATED ITEMS: code_actions/arguments -->

<!-- BEGIN CAPABILITY: supported clangd#1971 -->

**实参名注释**

调用的各实参按所传参数的名称加上 `/*name=*/` 注释

已有注释的实参，或本身写的就是参数名的实参，保持不变；调用中省略的默认实参也是如此。

```case
tests/code_actions/arguments/01_argument_comments
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1971 -->

**错误的实参注释**

`/*name=*/` 注释指名的参数与其实参所传的参数不符时，会给出改正该名称的修复

名称的比较方式与 clang-tidy 的 `bugprone-argument-comment` 相同：不区分大小写，也不计首尾的下划线。

```case
tests/code_actions/arguments/02_wrong_comment
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1877 -->

**取自参数注释的名称**

未命名的参数以写在其位置上的注释为名，许多头文件都这样为参数命名

`int /* depth */` 将参数命名为 `depth`。

```case
tests/code_actions/arguments/03_commented_parameters
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 重排定义

与声明分开的定义会按声明顺序重排。

<!-- BEGIN GENERATED ITEMS: code_actions/reorder -->

<!-- BEGIN CAPABILITY: supported -->

**按声明顺序重排定义**

类成员的类外定义会重排，以匹配类中的声明顺序

每个定义都会连同紧邻其上的注释块一起移动。

```case
tests/code_actions/reorder/01_class_members
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**按声明顺序重排自由函数**

在自由函数定义处，与它并列声明的各函数定义会按声明顺序重排

```case
tests/code_actions/reorder/03_free_functions
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**依赖中间内容的定义**

若移动某个定义会使其排在它所使用的内容（如夹在各定义之间的变量或宏定义）之前，该定义会留在原处，其余定义围绕它重排

```case
tests/code_actions/reorder/05_dependencies
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 修改签名

在函数的某个声明中修改它写出的参数——调整顺序、增加、删除、改名或改类型——然后在保存文件之前，对该声明执行 **Apply the new signature everywhere** 操作。clice 会将这些参数与索引为该声明记录的参数比对，再把改动作为一次编辑，带到该函数的其他声明和定义、虚函数的各个重写函数，以及项目中的每一处调用。新旧参数按名称对应，未命名的参数按类型对应，改了名的参数则按位置对应。

<!-- BEGIN GENERATED ITEMS: code_actions/signature -->

<!-- BEGIN CAPABILITY: supported clangd#460 -->

**修改函数签名**

在一处声明中修改的参数，会同步到该函数的其他声明和项目中的每一处调用

在函数声明处调整参数的顺序、增加、删除、改名或改类型，然后在保存前于该处执行操作：定义随之换上新参数，每处调用按新顺序传递实参。新增的参数在调用处取其默认实参：能省略它的调用就省略。

```case
tests/code_actions/signature/01_parameters_everywhere
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#77 -->

**从定义修改**

在定义中修改参数后，头文件中的声明随之更新，函数体也会跟上改名后的参数

```case
tests/code_actions/signature/02_edit_in_definition
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**默认实参**

省略参数而取默认实参的调用，能继续省略时保持省略，无法再省略时则补上该默认实参

默认实参留在写出它们的声明上，写在定义上的默认实参会移到那个声明上。新增的参数需要有默认实参，调用处才有值可传：先写上默认实参并执行操作；若不想保留，再删去它，操作便会在每处调用中传入该值。

```case
tests/code_actions/signature/03_default_arguments
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**重写函数随基类一同修改**

虚函数的各个重写函数换上新参数，经由其中任何一个发起的调用也随之更新

每个重写函数的声明也会换上新的默认实参，因为经由它发起的调用读取的是它自己的默认实参。

```case
tests/code_actions/signature/04_overrides
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**保持不变的用法**

操作无法修改的用法会在应用后的消息中指出：指向该函数的指针、宏体中写出的调用

经由指针的调用取决于指针的类型，而操作不会修改该类型；宏体在另一次展开中调用的可能是另一个函数。

```case
tests/code_actions/signature/05_left_alone
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 删除函数

没有任何地方使用的函数会连同它在项目各个文件中的所有声明一起删除。

<!-- BEGIN GENERATED ITEMS: code_actions/remove -->

<!-- BEGIN CAPABILITY: supported clangd#2580 clangd#448 -->

**删除未使用的函数**

没有任何地方使用的函数会连同它的每个声明和定义一起删除，其上方的注释也一并删除

该操作在函数名上提供，声明和定义中的函数名均可。其他文件中的声明和定义也会一并删除，位置由项目索引确定。

```case
tests/code_actions/remove/01_unused
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#2580 -->

**仍被使用的函数保留**

仍被使用的函数不会删除：操作会指出它在哪里被使用

按名称请求该操作时，编辑器会显示原因，VS Code 的重构菜单就是如此；灯泡中则不列出该操作。其他文件中的使用通过项目索引查找。不写出名称的使用看不到，例如指名该函数的 `alias` 属性。

```case
tests/code_actions/remove/02_used
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## using 声明

`using namespace` 可以改为 using 声明或带限定的名称，带限定的名称可以获得一条 using 声明，using 声明或类型别名则会取代因它而变得多余的写法。

<!-- BEGIN GENERATED ITEMS: code_actions/using -->

<!-- BEGIN CAPABILITY: supported clangd#1067 -->

**以 using 声明替换指令**

`using namespace` 改为 using 声明，文件用到的该命名空间中每个名称各一条

经由该指令使用的命名空间会获得一个命名空间别名。也可以删除该指令，并为它引入的每个名称加上限定，如下一个示例所示。using 声明会让命名空间外的函数重载不再可见，而该指令原本让它们保持可见。

```case
tests/code_actions/using/01_using_declarations
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**删除 using namespace**

删除 `using namespace`，并为它引入其作用域的每个名称加上限定

块中的指令只作用于该块的剩余部分。名称无法加上限定的地方不提供删除操作：依赖调用、字面量运算符，以及由宏写出的名称。运算符保持原样，由其操作数所属的命名空间找到。

```case
tests/code_actions/using/02_remove_using_namespace
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**添加 using 声明**

带限定的名称获得一条 using 声明，光标处名称的限定符随之去掉

using 声明放在文件中位于该使用之前的最后一条 using 声明之后，若没有则放在包含该使用的声明之前。头文件的全局作用域中不会添加：它会波及每个包含该头文件的文件。

```case
tests/code_actions/using/03_add_using
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1619 -->

**去掉多余的限定符**

在 using 声明上，其后因它而变得多余的限定符会被去掉

类名限定符会保留：`Base::f()` 不会调用重写版本。若离某处使用更近的另一条声明与它同名，去掉限定符后的名称会找到那条声明。

```case
tests/code_actions/using/04_drop_qualifiers
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1619 -->

**使用类型别名**

在类型别名上，其后每处写出它所指类型的地方都替换为该别名

只替换同一类型且写法相同之处：`geo::Grid<long>` 保持不变。

```case
tests/code_actions/using/05_alias
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#976 -->

**纠正名称时的 using 声明**

编译器只能以带限定形式找到的名称，除带限定的写法外还会给出一条 using 声明

编译器的纠正会在使用处写上限定符；using 声明则让使用处保持原样。

```case
tests/code_actions/using/06_unresolved_name
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 提取变量

选中的表达式会提取为局部变量，紧接在使用它的语句之前声明。若语句会有条件地或重复地对该表达式求值，则不提供此操作。

<!-- BEGIN GENERATED ITEMS: code_actions/extract_variable -->

<!-- BEGIN CAPABILITY: supported clangd#446 -->

**提取变量**

选中的表达式会变为一个变量，紧接在使用它的语句之前声明

值会拷贝到变量中；表达式指代的对象（如数组元素）则按引用绑定，因此通过该变量写入时，写入的仍是该元素。

```case
tests/code_actions/extract_variable/01_extract_expression
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#924 -->

**替换每一处出现**

代码块中重复出现同一表达式时，可以用一个变量替换它的每一处出现

只有每一处出现的值都相同时才会提供：表达式不调用任何函数，且它读取的内容在第一处与最后一处出现之间都没有被写入。

```case
tests/code_actions/extract_variable/02_all_occurrences
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1197 -->

**宏实参中的表达式**

宏实参中的表达式会被提取到调用该宏的语句之前

宏必须只使用该实参一次，且既不将其字符串化也不拼接它，如本例中的 `ADD`；`MAX` 会对实参求值两次，`CHECK` 会将它打印出来，在这些宏中提取变量会改变程序的行为。

```case
tests/code_actions/extract_variable/03_macro_argument
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 内联变量

若初始化器在每一处使用位置计算出的值都相同，局部变量的各处使用会替换为其初始化器，其声明也会删除。

<!-- BEGIN GENERATED ITEMS: code_actions/inline_variable -->

<!-- BEGIN CAPABILITY: supported clangd#446 -->

**内联变量**

局部变量的各处使用会替换为其初始化器，并删除其声明

在声明处和任意一处使用上都会提供该操作。不调用任何函数的初始化器，只要它读取的内容没有改变，就可以替换任意多处使用；代入时会加上括号，让其中的运算符仍结合在一起。

```case
tests/code_actions/inline_variable/01_inline_uses
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**调用仍只求值一次**

调用了函数的初始化器只会内联到下一条语句中的唯一一处使用

内联到别处时，调用会执行不止一次，或者排到原本在它之后执行的代码后面。

```case
tests/code_actions/inline_variable/02_computed_once
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**引用内联为它指代的对象**

引用会替换为指代其对象的表达式，通过引用进行的写入也是如此

该表达式在每处使用时都必须仍指代同一个对象。

```case
tests/code_actions/inline_variable/04_references
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 提取函数

选中的语句或表达式会变成一个新函数，原处替换为对它的调用。

<!-- BEGIN GENERATED ITEMS: code_actions/extract_function -->

<!-- BEGIN CAPABILITY: supported clangd#698 -->

**将语句提取为函数**

选中的语句会变成一个声明在所在函数之前的函数，原处替换为对它的调用

语句读取的所在函数中的变量会成为参数，按其声明顺序排列：数值和指针按值传递，其余按 const 引用传递，语句写入的变量则按引用传递。

```case
tests/code_actions/extract_function/01_statements
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#698 -->

**将表达式提取为函数**

选中的表达式会变成一个返回其值的函数，并在表达式原来的位置调用

指代对象而非计算值的表达式按引用返回。

```case
tests/code_actions/extract_function/02_expression
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#653 -->

**会返回的语句**

在每条路径上都会返回的语句会整体移入新函数，调用处直接返回新函数的返回值

新函数沿用所在函数书写的返回类型：`auto` 仍是 `auto`，因此类型从相同的表达式推导而来。

```case
tests/code_actions/extract_function/03_return_values
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**使用所属类的代码**

使用当前对象或所属类中名称的代码会变成该类的私有成员

从类内编写的成员函数中提取时，新成员定义在类中；从类外定义的成员函数中提取时，新成员在类中声明，并定义在所在函数之前。所在成员函数为 `const` 时，新成员也是 `const`。

```case
tests/code_actions/extract_function/04_members
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 花括号

移除包裹单条语句的花括号，或包裹无需独立作用域的多条语句的花括号。

<!-- BEGIN GENERATED ITEMS: code_actions/braces -->

<!-- BEGIN CAPABILITY: supported -->

**单条语句外的花括号**

`if`、`else`、`for` 或 `while` 只含一条语句时，其外的花括号可以移除

光标位于花括号或代码块所属的关键字上时都会提供该操作；该语句仍保留在原来的行上。

```case
tests/code_actions/braces/01_branch_body
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**独立代码块**

位于其他语句之间的代码块，其中的语句会并入外围代码

位于其他语句之间时，这些行会向外移到代码块本身所在的缩进层级；位于 `case` 标签下时，它们仍留在该标签之下。含有声明的代码块会保留花括号：声明的作用域和生命周期正是在那里结束。

```case
tests/code_actions/braces/03_standalone_block
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**悬空 else（dangling else）**

若移除花括号会使 `else` 归属内层的 `if`，花括号会保留

否则 `else` 会归属代码块末尾的那个 `if`，在与原先不同的情况下执行。后面没有跟 `else` 的代码块照常移除花括号。

```case
tests/code_actions/braces/04_dangling_else
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## if 分支

带 `else` 的 `if` 会交换两个分支，并对条件取反。

<!-- BEGIN GENERATED ITEMS: code_actions/if_branches -->

<!-- BEGIN CAPABILITY: supported -->

**交换分支**

带 `else` 的 `if` 会互换两个分支，并改用取反后的条件

从 `if` 到条件的右括号之间以及 `else` 上都会提供该操作；每个分支连同其排版和内部的注释一起移动。

```case
tests/code_actions/if_branches/01_swap_branches
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**条件取反**

条件以最简形式取反

开头的 `!` 会被去掉，内置比较会变为相反的比较。其他条件一律加 `!` 取反，必要时加上括号。

```case
tests/code_actions/if_branches/02_negated_conditions
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**else if 链**

在 `else if` 链中，只有最后一个 `if`（即带普通 `else` 的那个）会交换分支

链中靠前的各个 `if` 没有单独的分支可供交换。若 `else` 分支以一个自身不带 `else` 的 `if` 结尾，同样不会交换：否则 `else` 会移到它后面并归属于它。

```case
tests/code_actions/if_branches/03_else_if_chains
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 交换操作数

在交换不改变含义的前提下，二元运算符的两个操作数互换位置。

<!-- BEGIN GENERATED ITEMS: code_actions/swap -->

<!-- BEGIN CAPABILITY: supported -->

**交换操作数**

二元运算符的两个操作数互换位置，关系运算随之变为其镜像：`a < b` 变为 `b > a`

只对操作数可交换或可镜像的内置运算符提供，且两个操作数都不能调用或修改任何东西；从不对 `&&` 和 `||` 提供，因为右操作数是否执行取决于左操作数。若移过去的操作数会按另一种方式结合，则加上括号以保持原有分组。

```case
tests/code_actions/swap/01_swap_operands
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 原始字符串

字符串字面量可在转义形式与原始形式之间来回转换，所含字符保持不变。

<!-- BEGIN GENERATED ITEMS: code_actions/raw_strings -->

<!-- BEGIN CAPABILITY: supported -->

**转义字符串转为原始字符串**

含简单转义序列的字符串字面量会转为所含字符相同的原始字符串字面量

在原始字面量中，`\n` 变为换行，`\t` 变为制表符，`\\`、`\"`、`\'` 和 `\?` 则去掉反斜杠。不含转义序列的字面量不作处理，含其他转义的字面量也一样：数值转义或通用字符名、`\r`、行拼接（line splice）。

```case
tests/code_actions/raw_strings/01_to_raw
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**原始字符串转为转义字符串**

原始字符串字面量会转为写在一行内的转义字符串字面量

反斜杠和引号会被转义，换行变为 `\n`，制表符变为 `\t`。

```case
tests/code_actions/raw_strings/02_to_escaped
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 宏

将宏调用替换为它展开后的代码，可以完全展开，也可以一次展开一层。

<!-- BEGIN GENERATED ITEMS: code_actions/macro -->

<!-- BEGIN CAPABILITY: supported -->

**展开宏调用**

宏调用会替换为它展开后的 Token

实参会完成代入；光标位于宏名或其实参内的任意位置时都会提供该操作。

```case
tests/code_actions/macro/01_expand_macro
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**嵌套宏完全展开**

宏体中调用了其他宏时，会一直展开为最终的 Token

```case
tests/code_actions/macro/02_nested_expansion
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#820 -->

**将宏展开一层**

宏调用也可以只替换为它自身的宏体，宏体中调用的其他宏保持原样

实参按原文代入，不会像预处理器那样先行展开，并按宏体的要求字符串化和拼接。

```case
tests/code_actions/macro/09_one_level
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 缺失的头文件包含与导入

当前文件访问不到的名称会给出引入它的方式：标准库或项目中声明它的头文件，或导出它的模块的导入声明。

<!-- BEGIN GENERATED ITEMS: code_actions/include -->

<!-- BEGIN CAPABILITY: supported -->

**标准库头文件包含**

未解析的标准库名称会根据标准库映射给出声明它的头文件

包含指令会插入在文件顶部已有的包含指令之后。

```case
tests/code_actions/include/01_standard_library
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**项目符号的头文件包含**

名称声明在当前文件尚未包含的项目头文件中时，会给出该头文件，路径按相对于当前文件的形式书写

候选头文件来自项目索引：因为另一个源文件包含了 `lib.h`，索引已知该头文件。

```case
tests/code_actions/include/02_project_header
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**文件的首条包含指令**

尚无包含指令的文件会在文件开头插入该指令；若有 `#pragma once` 则插在其后

```case
tests/code_actions/include/03_no_include_yet
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**条件编译下的包含指令**

嵌套在特性条件编译块内的包含指令不适合接纳必须始终生效的新指令：新指令会跟在文件顶层最后一条包含指令之后，或跟在头文件保护宏（include guard）之后

```case
tests/code_actions/include/04_conditional_includes
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**模块导出名称的导入**

只由模块声明的名称会给出该模块的导入声明；在使用模块的文件中，模块导出的头文件名称同样给出导入声明

若项目构建了 `std` 模块，标准库名称会给出 `import std;`，其他模块再导出的头文件名称则给出该模块的导入声明；不使用模块的文件仍改为包含头文件。未限定的 C 名称（`printf`）在任何文件中都包含其头文件：`std` 不导出全局命名空间中的任何名称。

```case
tests/code_actions/include/25_module_imports
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 头文件清理（Include Cleaner）

当 `[diagnostics.include_cleaner]` 报告未使用或缺失的直接头文件包含时，快速修复可以移除未使用的包含指令、用 `// IWYU pragma: keep` 标记保留、插入缺失的头文件，或一次性清理文件中的所有包含指令。

<!-- BEGIN GENERATED ITEMS: code_actions/include_cleaner -->

<!-- BEGIN CAPABILITY: supported -->

**头文件清理快速修复**

快速修复可移除未使用的头文件包含、添加 IWYU keep pragma，或插入缺失的直接头文件包含

单项操作与批量操作（“Remove all unused includes”、“Add all missing includes”和“Fix all includes”）均遵循 `[code_completion]` 的定界符规则与 `.clang-format` 的包含分类，且不纳入 `source.fixAll`，避免保存时自动删除头文件。

```case
tests/code_actions/include_cleaner/01_quick_fixes
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 根据使用生成声明

调用未声明的函数或方法时，会给出它的声明，其类型取自该调用。

<!-- BEGIN GENERATED ITEMS: code_actions/create -->

<!-- BEGIN CAPABILITY: supported clangd#467 -->

**声明被调用的函数**

调用未声明的函数时会给出它的声明，参数类型取自实参

声明放在包含该调用的函数之前，位于同一命名空间。参数以传给它的变量命名，类类型按 `const` 引用接收。返回类型取决于使用方式：单独成句的调用为 `void`，用于初始化变量时为该变量的类型，用作条件时为 `bool`，被函数返回时为该函数的返回类型。若使用方式无法确定返回类型，例如 `auto made = make();`，则不提供操作；若文件在调用之后才声明该函数，同样不提供操作，此时应把已有的声明移到调用之前。

```case
tests/code_actions/create/01_free_function
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#467 -->

**声明被调用的方法**

调用类中缺少的方法时，会在类中给出它的声明

在 `const` 对象上调用时，方法声明为 `const`。从类外调用时声明在 `public:` 之下，由类自身的方法调用时声明在 `private:` 之下；若类定义在头文件中，声明会写进该头文件。

```case
tests/code_actions/create/02_member
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 嵌套定义

定义在另一个函数体内的函数可以移出该函数，或改为 Lambda。

<!-- BEGIN GENERATED ITEMS: code_actions/nested -->

<!-- BEGIN CAPABILITY: supported clangd#996 -->

**嵌套的函数定义**

写在另一个函数体内的函数定义不为语言所允许，可以移到该函数之前，或改为 Lambda

只要它的代码没有指名外层函数中的任何内容，且它的名称在目标位置未被占用，就提供移出操作；宏不算指名外层函数的内容，无论它展开成什么。Lambda 用到所在作用域中的任何名称时按引用捕获，否则不捕获任何内容，以便仍能转换为函数指针；除非该函数调用自身，否则都提供改为 Lambda 的操作，因为 Lambda 无法通过自己的名称调用自身。

```case
tests/code_actions/nested/01_nested_definition
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 诊断修复

选区下的诊断会将其附带的修复作为快速修复提供，编译器和 clang-tidy 的诊断均如此；若文件中还有同类诊断，还会再提供一个快速修复，一次应用它们全部的修复。其中需要修改宏定义内部或其他文件的修复不会提供。在类外定义、但类中并未声明的成员，可以在类中补上声明。

<!-- BEGIN GENERATED ITEMS: code_actions/fix -->

<!-- BEGIN CAPABILITY: supported -->

**编译器修复**

编译器附在诊断上的修复会作为快速修复提供

只有一处修改时，标题会直接写出修改内容。

```case
tests/code_actions/fix/01_compiler_fix
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**clang-tidy 修复**

clang-tidy 检查结果的修复会作为快速修复提供

文件上层目录中没有 `.clang-tidy` 时，会运行一小组默认检查。

```case
tests/code_actions/fix/02_tidy_fix
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**来自附注（note）的修复**

每条附带修复的附注都会将其作为快速修复提供，标题取自该附注

```case
tests/code_actions/fix/03_note_fixes
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#2454 -->

**声明已定义的成员**

在类外定义、而类中没有相应声明的成员函数，可以在类中补上声明

声明可作为 public 或 private 成员放入类中，无论该类写在哪个文件里；默认实参随之移到声明上。

```case
tests/code_actions/fix/06_undeclared_member
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#830 -->

**同类诊断的全部修复**

除了诊断自身的修复，另一个快速修复会一次修复文件中所有同类诊断

示例中两个未使用的命名空间别名被删除，而 `#endif` 之后多余的 Token 属于另一类诊断，保持不变。

```case
tests/code_actions/fix/07_every_fix_of_a_kind
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 应用全部修复

一项操作即可应用文件中警告附带的所有修复，编译器和 clang-tidy 的都包括在内，编辑器会在保存时运行它。它只采用警告自身附带的修复：不采用附注的修复，因为那是供你选择的几种备选方案；也不采用错误的修复，因为那只是编译器对原意的猜测。两个修复若修改同一段文本，或作用在同一位置，后一个要等文件按前一个修改并重新编译之后，在下一次运行时再应用。

<!-- BEGIN GENERATED ITEMS: code_actions/fix_all -->

<!-- BEGIN CAPABILITY: supported clangd#1446 -->

**一次应用全部修复**

无论光标在哪里，一项操作即可应用文件中警告附带的所有修复，编译器和 clang-tidy 的都包括在内

这就是编辑器在保存时运行的 `source.fixAll` 操作。附注附带的修复不会应用，与 clang-tidy 的 `--fix` 一致：示例中未使用的 using 声明保留了下来，删除它的修复由附注提供。

```case
tests/code_actions/fix_all/01_every_fix
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported clangd#1446 -->

**不修复错误**

错误的修复不随其他修复一同应用：每个都仍作为快速修复供你选择

错误的修复是编译器对原意的猜测。示例中把 `totl` 改为 `total` 能够通过编译，但这可能并非你想要的名字。

```case
tests/code_actions/fix_all/02_errors_left
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 格式化

若项目中有适用于当前文件的 clang-format 样式，生成的文本会按该样式格式化，使生成的函数定义或一组 `case` 标签契合周围代码的排版。

<!-- BEGIN GENERATED ITEMS: code_actions/formatting -->

<!-- BEGIN CAPABILITY: supported -->

**项目格式化样式**

生成的代码遵循适用于当前文件的 clang-format 样式

若文件上层目录中没有 `.clang-format`，或设置了 `DisableFormat`，生成的文本则保留其他示例中展示的排版。

```case
tests/code_actions/formatting/01_project_style
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## 已知限制

- 放入宿主源文件或模块其他单元的定义，会排在索引已知的、该文件中该类成员的最后一个定义之后；若没有，则放入该文件中该函数所属命名空间的块内；再没有则放在文件末尾。哪个源文件充当头文件的宿主，取决于该头文件的编译上下文。
- 已在另一个源文件中定义的成员，只有在项目索引记录了该定义时才会从“定义缺失的成员”操作中排除；只要索引尚未收录定义它们的文件，所有未定义的成员仍会全部列出。
- 在类模板中，只有参数直接指名类本身时，“声明隐式的特殊成员”操作才能识别类已声明的拷贝或移动操作：若参数类型要到实例化后才成为该类（如 `std::pair` 的条件拷贝赋值），或其后跟着参数包（parameter pack），该操作会被再次声明，导致类无法通过编译。它声明的拷贝操作接受 `const` 参数，若某个实例化的成员只能从非 const 对象拷贝（如 `std::auto_ptr`），该实例化就会删除这些拷贝操作。
- 缺失头文件的候选来自标准库映射以及项目索引见过的头文件；未被任何已索引源文件包含过的头文件不会出现在建议中。
- 只有移入声明的函数体会受检查，且只检查它指名的声明是否出现在该声明之前；using 指令、宏或目标位置自身的声明带来的变化不在检查之列，移动后的代码可能无法编译。
- 修改签名以索引上次读取的文件为准：要在保存前应用，且文件中不能有其他未保存的修改。构造函数、运算符和可变参数函数上不提供此操作。
- 删除函数和为枚举加上作用域这两项操作从项目索引得知其他文件中的使用：索引尚未收录构建中的全部文件时，或某个自索引以来修改过的文件指名了它们时，这些操作会以禁用状态提供。
- 其他文件用到的枚举不会加上作用域：索引能指出它们在哪里使用该枚举，却无法说明它们是否将其值转换为整数。
- 替换 `using namespace` 的 using 声明只涵盖文件本身在该指令之后写出的名称；文件在该指令之后包含的头文件不会读取。
- 将表达式的每一处出现提取为同一变量，或将变量内联到多处使用时，都假定其间的函数调用不会改变表达式读取的内容。
- 在函数模板或泛型 Lambda 中不提供提取函数的操作；需要所属类的代码，若所在成员函数的类定义在另一个文件中，也不提供该操作。
