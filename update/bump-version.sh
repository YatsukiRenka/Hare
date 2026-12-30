#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Yatsuki Renka

set -uo pipefail

show_help() {
  echo "--version <X.Y.Z> (aliases: -version, -tag, or positional)"
  echo "    Target semantic version matching ^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$ (0..65535 per part),"
  echo "    strictly greater than the current version in VERSION."
  echo "--basetag <tag> (alias: -basetag)"
  echo "    Base version tag for --updatelog changelog generation (defaults to current VERSION)."
  echo "--updatelog (alias: -updatelog)"
  echo "    Prepend generated commit entries to CHANGELOG.md."
  echo "--commit"
  echo "    Explicitly stage and commit updated VERSION (and CHANGELOG.md when --updatelog is set)."
  echo "--tag"
  echo "    Explicitly create an annotated Git tag for the new version (requires --commit)."
  echo "-h, --help"
  echo "    Show this help text."
}

parse_semver3() {
  local val="$1"
  val="${val%$'\r'}"
  if [[ ! "$val" =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]]; then
    return 1
  fi
  local maj="${BASH_REMATCH[1]}"
  local min="${BASH_REMATCH[2]}"
  local pat="${BASH_REMATCH[3]}"
  if (( 10#$maj > 65535 || 10#$min > 65535 || 10#$pat > 65535 )); then
    return 1
  fi
  PARSED_MAJ="$maj"
  PARSED_MIN="$min"
  PARSED_PAT="$pat"
  PARSED_STR="${maj}.${min}.${pat}"
  return 0
}

compare_semver3() {
  local amaj="$1" amin="$2" apat="$3"
  local bmaj="$4" bmin="$5" bpat="$6"
  if (( 10#$amaj != 10#$bmaj )); then
    if (( 10#$amaj < 10#$bmaj )); then echo -1; else echo 1; fi
    return 0
  fi
  if (( 10#$amin != 10#$bmin )); then
    if (( 10#$amin < 10#$bmin )); then echo -1; else echo 1; fi
    return 0
  fi
  if (( 10#$apat != 10#$bpat )); then
    if (( 10#$apat < 10#$bpat )); then echo -1; else echo 1; fi
    return 0
  fi
  echo 0
}

restore_modified_files() {
  if [[ "$VERSION_MODIFIED" -eq 1 ]]; then
    printf '%s' "$ORIG_VERSION_CONTENT" > VERSION
    echo "Restored VERSION" >&2
  fi
  if [[ "$CHANGELOG_MODIFIED" -eq 1 ]]; then
    printf '%s' "$ORIG_CHANGELOG_CONTENT" > CHANGELOG.md
    echo "Restored CHANGELOG.md" >&2
  fi
}

update_changelog() {
  local new_tag="$1"
  local old_tag="$2"
  local commits
  if ! commits="$(git log "${old_tag}..HEAD" --pretty=format:"%s (%h)")"; then
    return 1
  fi

  declare -A grouped_commits=()
  local -a group_order=(feat fix build ci docs style refactor test chore commit)
  declare -A grouped_title=(
    [build]="Builds"
    [ci]="Continuous Integration"
    [fix]="Bug Fixes"
    [feat]="Features"
    [docs]="Documents"
    [style]="Code Style"
    [refactor]="Code Refactor"
    [test]="Tests"
    [chore]="Chores"
    [commit]="Commits"
  )

  shopt -s nocasematch
  while IFS= read -r commit; do
    [[ -z "$commit" ]] && continue
    if [[ "$commit" =~ ^(build|ci|fix|feat|docs|style|refactor|test|chore)(\([^\)]+\))?: ]]; then
      local prefix="${BASH_REMATCH[1],,}"
      grouped_commits["$prefix"]+="* ${commit}"$'\n'
    else
      grouped_commits["commit"]+="* ${commit}"$'\n'
    fi
  done <<< "$commits"
  shopt -u nocasematch

  local changelog=""
  local group
  for group in "${group_order[@]}"; do
    if [[ -n "${grouped_commits[$group]:-}" ]]; then
      changelog+=$'\n'"#### ${grouped_title[$group]}"$'\n'
      changelog+="${grouped_commits[$group]}"
    fi
  done

  local current_date
  current_date="$(date "+%Y-%m-%d")"
  local file_content
  file_content="$(cat CHANGELOG.md)"
  local content_add="<a name=\"${new_tag}\"></a>"$'\n'
  content_add+="## [${new_tag}](${old_tag}...${new_tag})(${current_date})"$'\n'
  if [[ -f "${new_tag}.txt" ]]; then
    content_add+=$'\n'"$(cat "${new_tag}.txt")"$'\n'
  fi
  content_add+="${changelog}"$'\n'

  printf '%s\n%s' "$content_add" "$file_content" > CHANGELOG.md
  echo "CHANGELOG.md updated"
}

version=""
basetag=""
updatelog=0
do_commit=0
do_tag=0

if [[ $# -eq 0 ]]; then
  show_help
  exit 0
fi

while [[ $# -gt 0 ]]; do
  case "$1" in
    --version|-version|-tag)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: $1 requires a version argument." >&2
        exit 1
      fi
      version="$2"
      shift
      ;;
    --basetag|-basetag)
      if [[ $# -lt 2 ]]; then
        echo "ERROR: $1 requires a tag argument." >&2
        exit 1
      fi
      basetag="$2"
      shift
      ;;
    --updatelog|-updatelog)
      updatelog=1
      ;;
    --commit)
      do_commit=1
      ;;
    --tag)
      do_tag=1
      ;;
    -h|--help)
      show_help
      exit 0
      ;;
    -*)
      echo "ERROR: Unknown option: $1" >&2
      exit 1
      ;;
    *)
      if [[ -z "$version" ]]; then
        version="$1"
      else
        echo "ERROR: Unexpected positional argument: $1" >&2
        exit 1
      fi
      ;;
  esac
  shift
done

if [[ -z "$version" ]]; then
  show_help
  exit 0
fi

if [[ "$do_tag" -eq 1 && "$do_commit" -ne 1 ]]; then
  echo "ERROR: --tag requires --commit." >&2
  exit 1
fi

if ! [[ -f VERSION && -f weasel.sln ]]; then
  echo "ERROR: Run update/bump-version.sh from the Hare repository root (requires VERSION and weasel.sln)." >&2
  exit 1
fi

if [[ ( "$updatelog" -eq 1 || "$do_commit" -eq 1 || "$do_tag" -eq 1 ) && ! -d .git ]]; then
  echo "ERROR: --updatelog, --commit, and --tag require a Git repository." >&2
  exit 1
fi

mapfile -t version_lines < <(tr -d '\r' < VERSION | sed '/^$/d')
if [[ "${#version_lines[@]}" -ne 1 ]]; then
  echo "ERROR: VERSION must contain exactly one non-empty line." >&2
  exit 1
fi

if ! parse_semver3 "${version_lines[0]}"; then
  echo "ERROR: Invalid current VERSION value: '${version_lines[0]}'." >&2
  exit 1
fi
old_maj="$PARSED_MAJ"
old_min="$PARSED_MIN"
old_pat="$PARSED_PAT"
old_str="$PARSED_STR"

if ! parse_semver3 "$version"; then
  echo "ERROR: Invalid target version '$version'. Expected X.Y.Z with numeric parts 0..65535 and no leading zeros." >&2
  exit 1
fi
new_maj="$PARSED_MAJ"
new_min="$PARSED_MIN"
new_pat="$PARSED_PAT"
new_str="$PARSED_STR"

if [[ -z "$basetag" ]]; then
  basetag="$old_str"
else
  if ! parse_semver3 "$basetag"; then
    echo "ERROR: Invalid --basetag value '$basetag'." >&2
    exit 1
  fi
  basetag="$PARSED_STR"
fi

cmp="$(compare_semver3 "$new_maj" "$new_min" "$new_pat" "$old_maj" "$old_min" "$old_pat")"
if [[ "$cmp" -eq 0 ]]; then
  echo "ERROR: Target version $new_str is the same as current VERSION $old_str." >&2
  exit 1
elif [[ "$cmp" -lt 0 ]]; then
  echo "ERROR: Target version $new_str is older than current VERSION $old_str." >&2
  exit 1
fi

echo "Bumping VERSION from $old_str to $new_str ..."

VERSION_MODIFIED=0
CHANGELOG_MODIFIED=0
ORIG_VERSION_CONTENT="$(cat VERSION)"
ORIG_CHANGELOG_CONTENT=""
modified_files=()

fail_and_restore() {
  echo "ERROR: bump-version.sh failed: $1" >&2
  echo "Restoring only files modified by this run (leaving unrelated working-tree changes untouched)." >&2
  restore_modified_files
  exit 1
}

if ! printf '%s\n' "$new_str" > VERSION; then
  fail_and_restore "failed to write VERSION"
fi
VERSION_MODIFIED=1
modified_files+=("VERSION")
echo "VERSION updated to $new_str"

if [[ "$updatelog" -eq 1 ]]; then
  ORIG_CHANGELOG_CONTENT="$(cat CHANGELOG.md)" || fail_and_restore "failed to read CHANGELOG.md"
  CHANGELOG_MODIFIED=1
  update_changelog "$new_str" "$basetag" || fail_and_restore "failed to update CHANGELOG.md"
  modified_files+=("CHANGELOG.md")
fi

if [[ "$do_commit" -eq 1 ]]; then
  release_message="chore(release): $new_str"
  git add -- "${modified_files[@]}" || fail_and_restore "git add failed"
  git commit --message "$release_message" || fail_and_restore "git commit failed"
  if [[ "$do_tag" -eq 1 ]]; then
    git tag --annotate "$new_str" --message "$release_message" || fail_and_restore "git tag failed"
  fi
else
  echo "No git commit or tag created. Pass --commit (and optionally --tag) to perform release git actions."
fi
