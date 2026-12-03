/// Changing a function's signature: the parameters the user wrote into one
/// declaration of it, carried to its other declarations, to the overrides
/// it is linked with and to every call of them. The old parameters are the
/// declaration as the index read the file, before the edit; where its
/// name is spelled comes from rename's plan of it (spelled_name), so that
/// what rename leaves alone or refuses, this does too. The other files are
/// read as the index holds them, which their open buffers' own compiles
/// describe: an open file's unsaved edits never reach another's compile.

module clice:feature.code_actions.change_signature;

import :feature.code_actions;
import :feature.rename;
import :index.query;
import :support.prelude;
import :syntax.token;
import :vfs.file_table;
import :vfs.ids;

namespace clice::feature {

struct SignatureChange {
    /// The focus file's edits, at bytes of its buffer.
    std::vector<TextReplacement> focus;

    /// The other files' edits, at bytes of the text their index read.
    std::vector<FileEdits> others;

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

    /// Its units_pending is not read: `units_pending` tells it.
    const RenameScope& scope;

    bool units_pending = false;
};

/// The change the parameters `request` holds make, measured against the
/// declaration as the index read it. Nullopt when there is none to make:
/// the index does not hold the file's text before the edit, the buffer
/// differs from it elsewhere than in the parameter list before it, or the
/// parameters are the same.
std::optional<SignatureChange> plan_signature_change(const SignatureRequest& request,
                                                     const SignatureInputs& inputs);

}  // namespace clice::feature
