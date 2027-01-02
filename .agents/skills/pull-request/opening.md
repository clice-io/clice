# Opening a PR

## Self-review

Commit all work first (`git status` clean): the reviewers read `git diff origin/main...HEAD` — never the local `main`, which goes stale.

1. **Subagent reviewers, in parallel.** One subagent (inheriting the current model) per dimension, all launched in one message:
   - correctness — logic errors, edge cases, undefined behavior, coroutine interleavings (cpp-style, "Concurrency & Async");
   - project rules — AGENTS.md and the cpp-style skill (write-tests for test code);
   - tests — new behavior covered, no existing test broken, skipped or weakened;
   - docs — only when the branch touched `docs/` or documented cases;
   - design simplification — when the branch changed code (skip for docs-only or trivial one-line edits).

   Each defect-review prompt (correctness, project rules, tests, docs) names its dimension, the diff command and the rule files to read, has the changed files read in full with the callers and callees of what changed — not only the diff's lines — and ends with the same fixed text: _Report only defects that lead to a concrete failure scenario — the input or state, and the wrong result it produces — each with file:line. Nothing outside this diff's scope. No refactoring, restructuring or style-preference suggestions. No findings is a valid answer._

   The design-simplification subagent reads `.agents/skills/simplify-design/SKILL.md`, `AGENTS.md`, and `.agents/skills/cpp-style/SKILL.md`, inspects `git diff origin/main...HEAD` together with the changed files in full (and the requirement from the task), and runs Steps 1–4 of `simplify-design` read-only — do not edit files. It reports only concrete mechanisms the branch added (flags, states, caches, fallbacks, wrappers, parallel paths, structural splits) that can be cut or collapsed to fewer concepts without losing required behavior, each with file:line and the simpler shape; _Already the simplest shape_ is a valid answer.

2. **External agents, in addition — each only where it works.** In the background, beside the subagent reviewers, every agent of the external-agents skill gets its review prompt; one not installed, not logged in or out of quota is skipped without mention.
3. Every defect finding is a hypothesis: confirm it with a probe that fails on the defect before fixing it. Every simplification finding is judged against `simplify-design` Step 5 (fewer concepts, behavior intact, propose first when AGENTS.md "Calibrate confirmation to impact" requires it — user-visible changes, public interfaces, new `// LIMITATION:`, or deleted tests). Fix everything confirmed and apply accepted simplifications, then commit; the checks then run on the fixed tree.

## The PR

- One PR is one complete, user-perceivable capability. Implementation stages order the work and isolate risk; they are commit layering, not PR boundaries.
- The title follows the commit format of the pull-request skill.
- The body follows `.github/pull_request_template.md`. "Tests" lists only the tests added or changed and what CI does **not** run or show (extra platforms/builds outside CI, an ecosystem run, measured numbers) — never list routine checks CI already runs (`format`, `npm run check`, `check-layers`, `docs-check`, or standard CI suites), never mention internal infrastructure ("on a box"), and never write a run as verified before it has finished. Each push rewrites the body to the branch's final state.
- Never reference local file paths, private notes, internal stage names or ledger numbers ("PR 2", "batch C", bug-list ids), or other material a reader without this machine cannot see.
- After `gh pr edit --body-file`, read the body back and check its length: an API timeout in a `gh pr view | gh pr edit` chain writes an empty body. Never pipe the two in one command.
- An external contributor's PR gets its title and body rewritten before merge — the title is the squash commit's subject, and the body must describe the post-review state, including fixes made on their behalf.
