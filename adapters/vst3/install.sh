#!/bin/sh
# Safely install the Rack VST3 bundle into the user's VST3 folder.
# Refuses to replace a bundle that is currently loaded by a host application:
# replacing libRack.dylib under a running DAW can load two libRack images in
# the same process, which crashes on the next editor/browser operation.
set -eu

BUNDLE="${1:-$(dirname "$0")/build/VST3/Release/RackVST3.vst3}"
DEST="${HOME}/Library/Audio/Plug-Ins/VST3/RackVST3.vst3"

if [ ! -d "$BUNDLE" ]; then
	echo "Bundle not found: $BUNDLE" >&2
	exit 1
fi

# Refuse if Ableton Live is running, even if the plugin is not loaded yet.
if pgrep -x Live >/dev/null 2>&1 || pgrep -f '/Applications/Ableton Live' >/dev/null 2>&1; then
	echo "Ableton Live is running. Quit Live completely before installing RackVST3.vst3." >&2
	exit 1
fi

# Refuse if any process currently has the installed libRack mapped.
if [ -e "$DEST/Contents/Resources/libRack.dylib" ] && command -v lsof >/dev/null 2>&1; then
	PIDS="$(lsof -t "$DEST/Contents/Resources/libRack.dylib" 2>/dev/null || true)"
	if [ -n "$PIDS" ]; then
		echo "RackVST3 is currently loaded by process(es): $PIDS" >&2
		echo "Quit the host application before installing RackVST3.vst3." >&2
		exit 1
	fi
fi

mkdir -p "$(dirname "$DEST")"
NEW="${DEST}.new-$$"
OLD="${DEST}.old-$$"
rm -rf "$NEW" "$OLD"
ditto "$BUNDLE" "$NEW"

if [ -e "$DEST" ]; then
	mv "$DEST" "$OLD"
fi
mv "$NEW" "$DEST"
rm -rf "$OLD"

codesign --verify --deep --strict "$DEST"
if [ -f "$BUNDLE/Contents/Resources/libRack.dylib" ] && [ -f "$DEST/Contents/Resources/libRack.dylib" ]; then
	if ! cmp -s "$BUNDLE/Contents/Resources/libRack.dylib" "$DEST/Contents/Resources/libRack.dylib"; then
		echo "Installed libRack.dylib does not match the built bundle" >&2
		exit 1
	fi
fi
echo "Installed $DEST"
