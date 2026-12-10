#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
  echo "Usage: $0 <version> <previous-tag>" >&2
  exit 2
fi

version=$1
previous_tag=$2
template_file=".github/workflows/changelog-template"

if [[ ! "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
  echo "Expected version in X.Y.Z format, got: $version" >&2
  exit 1
fi

if [[ -z "$previous_tag" ]] || ! git rev-parse --verify --quiet "${previous_tag}^{commit}" >/dev/null; then
  echo "Cannot resolve previous release tag: '$previous_tag'" >&2
  exit 1
fi

abi_value() {
  git show "$1:$2" | sed -nE "s/^set\\($3 ([0-9]+)\\).*/\\1/p"
}

template_edits=(-e "s/X\\.YY\\.Z/${version}/g")
compare_abi() {
  local name=$1 file=$2 var=$3 previous current status="unchanged at"
  previous=$(abi_value "$previous_tag" "$file" "$var")
  current=$(abi_value HEAD "$file" "$var")
  if [[ ! "$previous" =~ ^[0-9]+$ || ! "$current" =~ ^[0-9]+$ ]]; then
    echo "Expected one numeric $var in $file at $previous_tag and HEAD" >&2
    exit 1
  fi
  if [[ "$previous" != "$current" ]]; then
    status="bumped to"
  fi
  template_edits+=(-e "s/^(      - $name ABI )(unchanged at|bumped to) <version>$/\\1$status $current/")
}

compare_abi miral src/miral/CMakeLists.txt MIRAL_ABI
compare_abi mircommon src/common/CMakeLists.txt MIRCOMMON_ABI
compare_abi mircore src/core/CMakeLists.txt MIRCORE_ABI
compare_abi miroil src/miroil/CMakeLists.txt MIROIL_ABI
compare_abi mirplatform src/CMakeLists.txt MIRPLATFORM_ABI
compare_abi mirserver src/server/CMakeLists.txt MIRSERVER_ABI
compare_abi mirwayland src/wayland/CMakeLists.txt MIRWAYLAND_ABI
compare_abi mirplatformgraphics src/platforms/CMakeLists.txt MIR_SERVER_GRAPHICS_PLATFORM_ABI
compare_abi mirinputplatform src/platforms/CMakeLists.txt MIR_SERVER_INPUT_PLATFORM_ABI

template=$(sed -E "${template_edits[@]}" "$template_file")
if [[ "$template" == *"<version>"* ]]; then
  echo "Unresolved <version> placeholder in rendered changelog template" >&2
  exit 1
fi

printf '%s\n' "$template"
