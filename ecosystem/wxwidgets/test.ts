import { regression } from "@clice/tools/ecosystem";

regression({
    known: [
        {
            issue: "10-25#1",
            why: "the server marks a comment on an `#ifdef` line inactive",
            kind: "disagree",
            request: "semanticTokens",
            file: "3rdparty/pcre/src/pcre2_maketables.c",
            // The comment's token, and the same with the modifier, which the
            // diff aligns against the next token's opening brace.
            detail: /^-\s+\{ at = "#ifdef PCRE2_DFTABLES [^\n]*", type = "comment" \},\n {5}\{\n\+\s+at = "#ifdef PCRE2_DFTABLES [^\n]*",\n\+\s+type = "comment",\n\+\s+modifiers = \["inactive"\],\n\+\s+\},\n\+\s+\{$/m,
        },
    ],
});
