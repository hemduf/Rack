#!/bin/sh
# Applies the local GLFW and oui-blendish patches required by the VST3 adapter.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
for spec in \
	"dep/glfw adapters/vst3/patches/glfw-plugin-safe.patch" \
	"dep/oui-blendish adapters/vst3/patches/blendish-textfield-icon-padding.patch"
do
	set -- $spec
	dir="$ROOT/$1"
	patch="$ROOT/$2"
	if git -C "$dir" apply --reverse --check "$patch" >/dev/null 2>&1; then
		echo "$1 already patched"
	else
		git -C "$dir" apply "$patch"
		echo "$1 patched"
	fi
done
