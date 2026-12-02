# Conversions keep an enum

An enum whose values the code converts to an integer stays unscoped: the action says where it is converted

A scoped enum converts to nothing implicitly, so `Read | Write` and `flag == 1` would no longer compile. Uses in other files are found through the project's index, which tells their places but not what they do with the values: an enum other files use is not converted either, nor one whose values the file passes to a function template another file defines, which may convert them where the editor's compile reads no body.
