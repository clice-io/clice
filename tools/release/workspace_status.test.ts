import { execFileSync } from "node:child_process";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import { pathToFileURL } from "node:url";
import { afterEach, describe, expect, test } from "vitest";

const REPO_ROOT = path.resolve(import.meta.dirname, "../..");
const SCRIPT_NAME = process.platform === "win32" ? "workspace_status.cmd" : "workspace_status.sh";
const SOURCE_SCRIPT = path.join(REPO_ROOT, "bazel", SCRIPT_NAME);
const SOURCE_ARCHIVE_INFO = path.join(REPO_ROOT, "bazel", "archive_info");

const tempDirs: string[] = [];

afterEach(() => {
    for (const dir of tempDirs.splice(0)) {
        fs.rmSync(dir, { recursive: true, force: true });
    }
});

function makeTempDir(): string {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "clice-workspace-status-"));
    tempDirs.push(dir);
    return dir;
}

function installScripts(workspace: string): void {
    const bazelDir = path.join(workspace, "bazel");
    fs.mkdirSync(bazelDir, { recursive: true });
    const targetScript = path.join(bazelDir, SCRIPT_NAME);
    fs.copyFileSync(SOURCE_SCRIPT, targetScript);
    if (process.platform !== "win32") {
        fs.chmodSync(targetScript, 0o755);
    }
    fs.copyFileSync(SOURCE_ARCHIVE_INFO, path.join(bazelDir, "archive_info"));
    fs.writeFileSync(path.join(workspace, ".gitattributes"), "bazel/archive_info export-subst\n");
}

// Git for Windows reads /dev/null as the null device, and fails on os.devNull.
const ISOLATED_GIT_ENV: NodeJS.ProcessEnv = {
    GIT_CONFIG_GLOBAL: "/dev/null",
    GIT_CONFIG_NOSYSTEM: "1",
};

function git(cwd: string, args: readonly string[], env?: NodeJS.ProcessEnv): string {
    return execFileSync("git", args, {
        cwd,
        encoding: "utf8",
        env: { ...process.env, ...ISOLATED_GIT_ENV, ...env },
        stdio: ["ignore", "pipe", "pipe"],
    }).trim();
}

function runStatus(workspace: string): { version: string; commit: string } {
    const script = path.join(workspace, "bazel", SCRIPT_NAME);
    const env = { ...process.env, ...ISOLATED_GIT_ENV };
    const stdout =
        process.platform === "win32"
            ? execFileSync("cmd.exe", ["/c", script], { cwd: workspace, encoding: "utf8", env })
            : execFileSync(script, [], { cwd: workspace, encoding: "utf8", env });
    const fields = new Map<string, string>();
    for (const raw of stdout.split(/\r?\n/)) {
        if (raw === "") {
            continue;
        }
        const space = raw.indexOf(" ");
        if (space < 0) {
            continue;
        }
        fields.set(raw.slice(0, space), raw.slice(space + 1));
    }
    const version = fields.get("STABLE_CLICE_VERSION");
    const commit = fields.get("STABLE_CLICE_COMMIT");
    if (version === undefined || commit === undefined) {
        throw new Error(`unexpected workspace_status output:\n${stdout}`);
    }
    return { version, commit };
}

function initRepo(version: string): { dir: string; head: string; short: string } {
    const dir = makeTempDir();
    git(dir, ["init", "-b", "main"]);
    git(dir, ["config", "user.email", "test@clice.io"]);
    git(dir, ["config", "user.name", "clice test"]);
    installScripts(dir);
    fs.writeFileSync(path.join(dir, "README.md"), "hello\n");
    git(dir, ["add", "."]);
    const dateEnv = {
        GIT_AUTHOR_DATE: "2026-06-12T01:00:00+08:00",
        GIT_COMMITTER_DATE: "2026-06-12T01:00:00+08:00",
    };
    git(dir, ["commit", "-m", "initial"], dateEnv);
    fs.writeFileSync(path.join(dir, "VERSION"), `${version}\n`);
    git(dir, ["add", "VERSION"]);
    git(dir, ["commit", "-m", "add VERSION"], dateEnv);
    return {
        dir,
        head: git(dir, ["rev-parse", "HEAD"]),
        short: git(dir, ["rev-parse", "--short", "HEAD"]),
    };
}

function unpackArchive(repoDir: string, ref: string): string {
    const outDir = makeTempDir();
    const archivePath = path.join(outDir, "src.tar");
    git(repoDir, ["archive", "--format=tar", "-o", archivePath, ref]);
    const unpacked = path.join(outDir, "unpacked");
    fs.mkdirSync(unpacked);
    const tar =
        process.platform === "win32"
            ? path.join(process.env["SystemRoot"] ?? "C:\\Windows", "System32", "tar.exe")
            : "tar";
    execFileSync(tar, ["-xf", archivePath, "-C", unpacked]);
    return unpacked;
}

describe("workspace_status", () => {
    test("adding VERSION for the first time reports a dev version, not a release", () => {
        const { dir, head, short } = initRepo("1.2.0");
        expect(runStatus(dir)).toEqual({
            version: `1.3.20260612+g${short}`,
            commit: head,
        });
    });

    test("tracks dirty changes on tracked files but ignores untracked files", () => {
        const { dir, head, short } = initRepo("1.2.0");
        fs.writeFileSync(path.join(dir, "untracked.txt"), "noise\n");
        expect(runStatus(dir)).toEqual({
            version: `1.3.20260612+g${short}`,
            commit: head,
        });

        fs.writeFileSync(path.join(dir, "README.md"), "modified\n");
        expect(runStatus(dir)).toEqual({
            version: `1.3.20260612+g${short}-dirty`,
            commit: head,
        });
    });

    test("modifying VERSION stamps the exact release version and resumes dev on the next commit", () => {
        const { dir } = initRepo("1.2.0");
        const dateEnv = {
            GIT_AUTHOR_DATE: "2026-06-13T12:00:00Z",
            GIT_COMMITTER_DATE: "2026-06-13T12:00:00Z",
        };
        fs.writeFileSync(path.join(dir, "VERSION"), "1.4.0\n");
        git(dir, ["add", "VERSION"]);
        git(dir, ["commit", "-m", "release 1.4.0"], dateEnv);
        const releaseHead = git(dir, ["rev-parse", "HEAD"]);

        expect(runStatus(dir)).toEqual({
            version: "1.4.0",
            commit: releaseHead,
        });

        fs.writeFileSync(path.join(dir, "README.md"), "dirty\n");
        expect(runStatus(dir)).toEqual({
            version: "1.4.0-dirty",
            commit: releaseHead,
        });

        git(dir, ["checkout", "--", "README.md"]);
        fs.writeFileSync(path.join(dir, "README.md"), "post-release\n");
        git(dir, ["add", "README.md"]);
        git(dir, ["commit", "-m", "next change"], dateEnv);
        const nextHead = git(dir, ["rev-parse", "HEAD"]);
        const nextShort = git(dir, ["rev-parse", "--short", "HEAD"]);

        expect(runStatus(dir)).toEqual({
            version: `1.5.20260613+g${nextShort}`,
            commit: nextHead,
        });
    });

    test("shallow depth-1 clones distinguish tagged releases from dev commits", () => {
        const { dir } = initRepo("1.2.0");
        const dateEnv = {
            GIT_AUTHOR_DATE: "2026-06-14T08:00:00Z",
            GIT_COMMITTER_DATE: "2026-06-14T08:00:00Z",
        };
        fs.writeFileSync(path.join(dir, "VERSION"), "1.4.0\n");
        git(dir, ["add", "VERSION"]);
        git(dir, ["commit", "-m", "release 1.4.0"], dateEnv);
        git(dir, ["tag", "v1.4.0"]);
        const releaseHead = git(dir, ["rev-parse", "HEAD"]);

        fs.writeFileSync(path.join(dir, "README.md"), "after release\n");
        git(dir, ["add", "README.md"]);
        git(dir, ["commit", "-m", "after release"], dateEnv);
        const tipHead = git(dir, ["rev-parse", "HEAD"]);
        const tipShort = git(dir, ["rev-parse", "--short", "HEAD"]);

        const repoUrl = pathToFileURL(dir).href;
        const shallowMain = makeTempDir();
        git(shallowMain, ["clone", "--depth", "1", repoUrl, "."]);
        expect(runStatus(shallowMain)).toEqual({
            version: `1.5.20260614+g${tipShort}`,
            commit: tipHead,
        });

        const shallowTag = makeTempDir();
        git(shallowTag, ["clone", "--depth", "1", "--branch", "v1.4.0", repoUrl, "."]);
        expect(runStatus(shallowTag)).toEqual({
            version: "1.4.0",
            commit: releaseHead,
        });
    });

    test("git archive tarballs match checkout versions for tag and branch archives", () => {
        const { dir } = initRepo("1.2.0");
        const dateEnv = {
            GIT_AUTHOR_DATE: "2026-06-15T01:00:00+08:00",
            GIT_COMMITTER_DATE: "2026-06-15T01:00:00+08:00",
        };
        fs.writeFileSync(path.join(dir, "VERSION"), "1.4.0\n");
        git(dir, ["add", "VERSION"]);
        git(dir, ["commit", "-m", "release 1.4.0"], dateEnv);
        git(dir, ["tag", "v1.4.0"]);
        const releaseHead = git(dir, ["rev-parse", "HEAD"]);

        fs.writeFileSync(path.join(dir, "README.md"), "next\n");
        git(dir, ["add", "README.md"]);
        git(dir, ["commit", "-m", "next"], dateEnv);
        const mainHead = git(dir, ["rev-parse", "HEAD"]);
        const mainShort = git(dir, ["rev-parse", "--short", "HEAD"]);

        const tagArchive = unpackArchive(dir, "v1.4.0");
        expect(runStatus(tagArchive)).toEqual({
            version: "1.4.0",
            commit: releaseHead,
        });

        const mainArchive = unpackArchive(dir, "main");
        expect(runStatus(mainArchive)).toEqual(runStatus(dir));
        expect(runStatus(mainArchive)).toEqual({
            version: `1.5.20260615+g${mainShort}`,
            commit: mainHead,
        });
    });

    test("expanded archive_info with an empty date falls back to .0 instead of corrupting the version", () => {
        const dir = makeTempDir();
        installScripts(dir);
        fs.writeFileSync(path.join(dir, "VERSION"), "1.4.0\n");
        fs.writeFileSync(
            path.join(dir, "bazel", "archive_info"),
            "commit=0123456789abcdef0123456789abcdef01234567\nshort=0123456\ndate=\nrefs=HEAD -> main\n",
        );

        expect(runStatus(dir)).toEqual({
            version: "1.5.0+g0123456",
            commit: "0123456789abcdef0123456789abcdef01234567",
        });
    });

    test("plain source tree without .git or archive expansion falls back to VERSION, even inside another repo", () => {
        const outerRepo = makeTempDir();
        git(outerRepo, ["init", "-b", "main"]);
        git(outerRepo, ["config", "user.email", "test@clice.io"]);
        git(outerRepo, ["config", "user.name", "clice test"]);
        fs.writeFileSync(path.join(outerRepo, "outer.txt"), "outer\n");
        git(outerRepo, ["add", "outer.txt"]);
        git(outerRepo, ["commit", "-m", "outer"]);

        const nested = path.join(outerRepo, "unpacked-clice");
        fs.mkdirSync(nested);
        installScripts(nested);
        fs.writeFileSync(path.join(nested, "VERSION"), "1.4.0\n");

        expect(runStatus(nested)).toEqual({
            version: "1.4.0",
            commit: "",
        });
    });
});
