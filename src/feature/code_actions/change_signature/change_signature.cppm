/// Changing a function's signature: the parameters the user wrote into one
/// declaration of it, carried to its other declarations, to the overrides
/// it is linked with and to every call of them. The old parameters are the
/// declaration as the index read the file, before the edit; where its
/// name is spelled comes from rename's plan of it (spelled_name), so that
/// what rename leaves alone or refuses, this does too. The other files are
/// read as the index holds them, which their open buffers' own compiles
/// describe: an open file's unsaved edits never reach another's compile.

module clice:feature.code_actions.change_signature;

import :feature.rename;
import :index.query;
import :support.prelude;
import :syntax.token;
import :vfs.file_table;
import :vfs.ids;

namespace clice::feature {

/// A parameter's text, its name at `name` — for an unnamed one an empty
/// range where the name would go.
struct ParameterText {
    std::string text;
    LocalSourceRange name;
};

/// One parameter as the user wrote it into the edited declaration.
struct WrittenParameter {
    /// Where it stands in the focus file, its default argument included.
    LocalSourceRange range;

    /// As the declaration writes it, its default argument left out.
    ParameterText written;

    /// The default argument as written, empty for none.
    std::string default_argument;

    /// As the function's other declarations write it: as written where the
    /// edited declaration stands in the scope it declares the function in,
    /// else spelled for that scope.
    ParameterText declared;

    /// As the other functions of an override hierarchy write it, spelled
    /// from file scope; nullopt where only the function's scope names its
    /// type.
    std::optional<ParameterText> anywhere;
};

/// The parameters the user wrote into a declaration of the focus file,
/// which its function's other declarations and calls take on once the
/// index finds the function as the file was before.
struct SignatureRequest {
    std::string function;

    /// Where the declaration spells the function's name.
    std::uint32_t name = 0;

    /// The text between the parentheses of its parameter list.
    LocalSourceRange list;

    std::vector<WrittenParameter> parameters;
};

/// One replacement of a file's text.
struct SignatureEdit {
    index::Site site;
    std::string text;
};

struct SignatureChange {
    /// The focus file's edits, at bytes of its buffer.
    std::vector<TextReplacement> focus;

    /// The other files' edits, sorted by file, then offset, at sites of the
    /// text their index read.
    std::vector<SignatureEdit> others;

    /// Why the change cannot be made; empty when it can.
    std::string refusal;

    /// What the change leaves alone and why: uses of the function no call
    /// spells, calls a macro's body writes or a template the index sees no
    /// instantiation of.
    std::string notice;
};

/// What a change of signature reads: the index with the focus file read
/// as closed, from the shard of its text before the edit; the focus file
/// and its buffer, the path its clang-format style is found from; and
/// where the change may edit.
struct SignatureInputs {
    const index::IndexQuery& query;
    FileTable& files;
    Fid file;
    llvm::StringRef path;
    llvm::StringRef content;

    /// Its units_pending is not read: `units_pending` tells it, asked once
    /// there is a change to plan, as an editor asks for actions wherever
    /// the cursor stops.
    const RenameScope& scope;

    llvm::function_ref<bool()> units_pending;
};

/// The change the parameters `request` holds make, measured against the
/// declaration as the index read it. Nullopt when there is none to make:
/// the index does not hold the file's text before the edit, the buffer
/// differs from it elsewhere than in the parameter list before it, or the
/// parameters are the same.
std::optional<SignatureChange> plan_signature_change(const SignatureRequest& request,
                                                     const SignatureInputs& inputs);

}  // namespace clice::feature
