# C++20 Modules

clice builds the modules a file imports when it compiles the file, so module units and their importers work like any other source: hover, navigation and completion reach across `import`. The feature pages show what each feature does in module units; this page shows the modules themselves.

<!-- The cards in the sections below are generated from the documented cases
     in tests/modules/. Do not edit the regions between the
     GENERATED markers by hand — edit the cases' README.md and run
     `pixi run docs-update`. -->

## Imports

A file that imports a module sees the names the module exports, and those of the modules it re-exports. The standard library modules (`std` and `std.compat`) build from their entry in `compile_commands.json` when the build lists one, and otherwise from the toolchain's standard library module manifest (including `-fmodules-driver` and single-file builds).

<!-- BEGIN GENERATED ITEMS: modules/imports -->

<!-- BEGIN CAPABILITY: supported -->

**Imported symbols**

A name imported from a module reads its declaration on hover, in a file that imports the module

The importing file compiles against the module's interface, which clice
builds when the file opens; nothing else needs to be open.

```case
tests/modules/imports/01_imported_symbol
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Re-exported modules**

A module that re-exports another with `export import` gives its importers the names of both

```case
tests/modules/imports/04_reexport
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Exports

A declaration is exported on its own, in an `export` block, or as a member of an `export namespace`.

<!-- BEGIN GENERATED ITEMS: modules/exports -->

<!-- BEGIN CAPABILITY: supported -->

**Export blocks and namespaces**

An `export { … }` block exports every declaration inside it, and `export namespace` every member of the namespace

```case
tests/modules/exports/01_export_forms
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Module Units

A module can be split into partitions, and a unit can include headers in its global module fragment.

<!-- BEGIN GENERATED ITEMS: modules/units -->

<!-- BEGIN CAPABILITY: supported -->

**Module partitions**

A module split into partitions gives its importers what every partition its primary interface re-exports declares

A partition imports a sibling by its partition name alone, `import :Types;`,
and the primary interface uses what its partitions declare.

```case
tests/modules/units/01_partitions
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Global module fragment**

A module unit includes headers in its global module fragment, ahead of the module declaration, and imports modules after it

```case
tests/modules/units/03_global_fragment
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**A module unit compiled once**

A module unit is compiled once, into the module file its importers read, and that compile indexes it too

The build of the module file merges the unit's index into the project's, which the background index then finds current, and a file importing the module completes the names the module exports from the module file its compile loads.

```case
tests/modules/units/08_indexed_by_its_build
```

<!-- END CAPABILITY -->

<!-- BEGIN CAPABILITY: supported -->

**Module units built by cl**

A project built by cl, with CMake or MSBuild, gets its modules built like any other, its `.ixx` interfaces included

What a unit is comes from its module declaration, whatever its suffix; the interface files cl writes and reads are left to the build.

```case
tests/modules/units/14_cl_module_commands
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Edits

An edit to a module interface reaches its importers once it is saved.

<!-- BEGIN GENERATED ITEMS: modules/edits -->

<!-- BEGIN CAPABILITY: supported -->

**Interface edits reach importers**

An importer sees what its module's interface declares once the interface is saved, not while the edit is unsaved

```case
tests/modules/edits/03_unsaved_interface
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Build Failures

A module that fails to build reports its errors, and the files importing it report the import.

<!-- BEGIN GENERATED ITEMS: modules/failures -->

<!-- BEGIN CAPABILITY: supported -->

**Broken modules**

A module that fails to build reports its own errors, and the files importing it say why it did not build

```case
tests/modules/failures/01_broken_module
```

<!-- END CAPABILITY -->

<!-- END GENERATED ITEMS -->

## Known Limitations

- **Header units**. `import "util.h";` and `import <util.h>;` are not supported. Each such import is an error saying so, and nothing the header declares is visible after it; include the header instead.
