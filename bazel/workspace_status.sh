#!/bin/sh
# Bazel's --workspace_status_command: STABLE_CLICE_VERSION and
# STABLE_CLICE_COMMIT for version.cpp (bazel/BUILD.bazel).
#
# Base version comes from the root VERSION file (even-minor X.Y.Z):
#   - Release commit (HEAD modified VERSION or carries tag v<VERSION>): X.Y.Z
#   - Development commit: X.<odd>.YYYYMMDD+g<short_sha> (UTC commit date,
#     with -dirty on tracked local changes)
#   - Source archive (no .git): reads export-subst metadata from
#     bazel/archive_info when expanded by `git archive`, else falls back to
#     VERSION alone.

set -u

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$script_dir/.." && pwd)

base=$(tr -d '\r\n ' < "$root/VERSION")
major=${base%%.*}
rest=${base#*.}
minor=${rest%%.*}
if [ $((minor % 2)) -eq 0 ]; then
    dev_minor=$((minor + 1))
else
    dev_minor=$minor
fi

version=$base
commit=

# Only inspect git when this workspace itself has a .git directory or file:
# a source archive unpacked inside another checkout must not describe it.
if [ -e "$root/.git" ] && full=$(git -C "$root" rev-parse --verify HEAD 2>/dev/null); then
    commit=$full
    short=$(git -C "$root" rev-parse --short HEAD 2>/dev/null || printf '%s' "$full")
    date=$(TZ=UTC0 git -C "$root" show -s --date=short-local --format=%cd HEAD 2>/dev/null | tr -d '-')

    dirty=
    if ! git -C "$root" diff --quiet HEAD -- 2>/dev/null; then
        dirty=-dirty
    fi

    is_release=0
    if git -C "$root" tag --points-at HEAD "v$base" 2>/dev/null | grep -qxF "v$base"; then
        is_release=1
    elif git -C "$root" rev-parse --verify -q HEAD~1 >/dev/null 2>&1; then
        # Modified (M) only: adding VERSION for the first time is not a release.
        if ! git -C "$root" diff --diff-filter=M --quiet HEAD~1 HEAD -- VERSION 2>/dev/null; then
            is_release=1
        fi
    fi

    if [ "$is_release" -eq 1 ]; then
        version="${base}${dirty}"
    elif [ -n "$date" ]; then
        version="${major}.${dev_minor}.${date}+g${short}${dirty}"
    else
        version="${major}.${dev_minor}.0+g${short}${dirty}"
    fi
elif [ -f "$root/bazel/archive_info" ]; then
    archive_commit=
    archive_short=
    archive_date=
    archive_refs=
    while IFS='=' read -r key value || [ -n "$key" ]; do
        value=$(printf '%s' "$value" | tr -d '\r')
        case "$key" in
            commit) archive_commit=$value ;;
            short) archive_short=$value ;;
            date) archive_date=$value ;;
            refs) archive_refs=$value ;;
        esac
    done < "$root/bazel/archive_info"

    # Unexpanded placeholders still start with '$Format:'.
    case "$archive_commit" in
        '$Format:'*|'') ;;
        *)
            commit=$archive_commit
            archive_date=$(printf '%s' "$archive_date" | tr -d '-')
            case ", $archive_refs," in
                *", tag: v$base,"*) version=$base ;;
                *)
                    if [ -n "$archive_date" ]; then
                        version="${major}.${dev_minor}.${archive_date}+g${archive_short}"
                    else
                        version="${major}.${dev_minor}.0+g${archive_short}"
                    fi
                    ;;
            esac
            ;;
    esac
fi

printf 'STABLE_CLICE_VERSION %s\n' "$version"
printf 'STABLE_CLICE_COMMIT %s\n' "$commit"
exit 0
