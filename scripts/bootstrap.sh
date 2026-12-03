#!/usr/bin/env sh
# ==================================================================================================
# CoralMedia dependency bootstrap
# ==================================================================================================
# Checks out every repository declared in .gitmodules at the commit the superproject pins.
#
# All of them are declared `update = none`: in the application tree those repositories are already
# built by the parent project, so a recursive `git submodule update` must not download a second copy.
# A standalone CoralMedia checkout is the opposite case -- it has nothing else to build against -- so
# this tool overrides the strategy per submodule (`-c submodule.<name>.update=checkout`) and lets the
# recursive update pull the nested repositories too (Minilog for CoralCore, zlib for libz).
#
# The pinned commit is what gets checked out, not a branch tip: the pins are what the framework was
# built and tested against. Rerunning the tool is safe -- a checkout already at its pin is left alone,
# and local changes inside a submodule are never discarded.
#
# Usage:
#   ./scripts/bootstrap.sh
#   ./scripts/bootstrap.sh --force   # replace a directory that is not a Git checkout (e.g. a copy)
# ==================================================================================================

set -eu

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
GITMODULES="$ROOT_DIR/.gitmodules"
FORCE=0

for arg in "$@"; do
  case "$arg" in
    --force) FORCE=1 ;;
    -h|--help)
      printf '%s\n' "usage: $0 [--force]  (--force replaces a checkout directory that has no .git)"
      exit 0
      ;;
    *)
      printf 'error: unknown argument: %s\n' "$arg" >&2
      exit 2
      ;;
  esac
done

say() { printf '%s\n' "$*"; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }

[ -f "$GITMODULES" ] || die "no .gitmodules in $ROOT_DIR"
command -v git >/dev/null 2>&1 || die "git is required"

cd "$ROOT_DIR"

fetch_submodule() {
  name=$1
  path=$2

  if [ -e "$path" ] && [ ! -e "$path/.git" ]; then
    # A fresh clone leaves an empty directory for every submodule path; there is nothing to keep.
    if [ -d "$path" ] && [ -z "$(ls -A "$path" 2>/dev/null)" ]; then
      rmdir "$path"
    elif [ "$FORCE" -eq 1 ]; then
      say "Replacing $path (it is not a Git checkout)"
      rm -rf "$path"
    else
      die "$path exists but is not a Git checkout; move it away or rerun with --force"
    fi
  fi

  if [ -e "$path/.git" ]; then
    say "Updating $path"
  else
    say "Fetching $path"
  fi

  # `-c` is a git-wide option, not a `submodule` one: it has to precede the subcommand.
  git -c "submodule.$name.update=checkout" \
    submodule update --init --recursive -- "$path"

  # A directory that was populated by copying files can come with a git directory whose index does
  # not match the checkout (`git submodule update` accepts it but leaves every file "deleted"). An
  # explicit --force resets the submodule and its nested ones to the pinned commit; without it the
  # tool only reports the disagreement instead of discarding someone's changes.
  if [ "$FORCE" -eq 1 ]; then
    git -C "$path" reset --hard --quiet
    git -C "$path" clean -xdff --quiet
    git -C "$path" submodule foreach --recursive 'git reset --hard --quiet && git clean -xdff --quiet'
  elif [ -n "$(git -C "$path" status --porcelain)" ]; then
    say "  warning: $path has local changes or a stale index; rerun with --force to reset it"
  fi
}

submodules=$(git config -f "$GITMODULES" --get-regexp '^submodule\..*\.path$') ||
  die "no submodules are declared in $GITMODULES"

printf '%s\n' "$submodules" | while IFS=' ' read -r key path; do
  [ -n "$key" ] || continue

  # key is `submodule.<name>.path`; the name is the URL's key in the same file.
  name=${key#submodule.}
  name=${name%.path}
  fetch_submodule "$name" "$path"
done

say ""
say "Dependencies are ready."
say "  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release"
say "  cmake --build build"
say "  ctest --test-dir build --output-on-failure"
