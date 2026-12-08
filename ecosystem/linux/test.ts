import { perf, regression } from "@clice/tools/ecosystem";

regression({
    known: [
        {
            issue: "10-27#5",
            why: "the server gives a format string in a macro's body one string token, inspect splits out its specifiers",
            kind: "disagree",
            request: "semanticTokens",
            // Each line of a string or specifier piece on a macro's line.
            detail: /^[-+]\s+(?:\{ at = '(?:#\s*define [^'\n]*|[^'\n]*\\)', type = "(?:string|formatSpecifier)" \},|at = '(?:#\s*define [^'\n]*|[^'\n]*\\)',|type = "(?:string|formatSpecifier)",|\{|\},)$/m,
        },
        {
            issue: "11-15#26",
            why: "a name in a #define body that only the preamble expands gets no highlight from the server, which reads the preamble from its PCH",
            kind: "disagree",
            request: "highlights",
            file: "arch/x86/entry/syscall_32.c",
            detail: /^-\s+\{ at = "#define __SYSCALL\(nr, sym\) extern long __ia32_##sym\(const struct ⟦pt_regs⟧ \*\);", kind = "text" \},\n-\s+\{\n-\s+at = "#define __SYSCALL_NORETURN\(nr, sym\) extern long __noreturn __ia32_##sym\(const struct ⟦pt_regs⟧ \*\);",\n-\s+kind = "text",\n-\s+\},$/m,
        },
    ],
});

perf("startup", {}, async (p) => {
    await p.sample(["kernel/sched/core.c", "fs/ext4/inode.c", "include/linux/sched.h"], {
        wipe: "cache",
    });
    await p.duringIndex("kernel/sched/core.c", { minutes: 25 });
});
