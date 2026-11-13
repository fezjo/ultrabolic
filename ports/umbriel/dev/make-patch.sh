#!/usr/bin/env bash
# Regenerate the Umbriel port patch from the working tree.
#
# The clone at UMBRIEL_DIR is expected to contain the port's working-tree
# changes on top of upstream. Only tracked source paths under src/, meson.build,
# and examples/ are included; build products and unrelated root files are not.
#
#   make-patch.sh [output.patch]
#
# Default output: ports/umbriel/0001-ultrabolic-layout-mode.patch

set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$here/../../.." && pwd)

UMBRIEL_DIR=${UMBRIEL_DIR:-$root/../umbriel}
out=$(realpath --canonicalize-missing -- "${1:-$here/../0001-ultrabolic-layout-mode.patch}")

cd -- "$UMBRIEL_DIR"

# Intent-to-add makes new source files appear in git diff without committing.
mapfile -t untracked < <(git ls-files --others --exclude-standard -- src examples)
if ((${#untracked[@]} > 0)); then
  git add -N -- "${untracked[@]}"
fi

git diff --binary --src-prefix=a/ --dst-prefix=b/ HEAD -- src examples meson.build >"$out"

# Leave the index as we found it: drop only the temporary intent-to-add
# entries. The first-slice patch's staged files stay staged.
if ((${#untracked[@]} > 0)); then
  git reset --quiet -- "${untracked[@]}"
fi

printf 'wrote %s (%s lines)\n' "$out" "$(wc -l <"$out")"
