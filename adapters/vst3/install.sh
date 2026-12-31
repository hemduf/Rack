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
cleanup() {
	rm -rf "$NEW"
}
trap cleanup EXIT INT TERM

if command -v ditto >/dev/null 2>&1; then
	ditto "$BUNDLE" "$NEW"
else
	cp -R "$BUNDLE" "$NEW"
fi

# Verify the staged bundle before touching the installed copy.
if command -v codesign >/dev/null 2>&1; then
	if ! codesign --verify --deep --strict "$NEW"; then
		echo "Staged bundle failed codesign verification; keeping current installation." >&2
		exit 1
	fi
fi
if [ -f "$BUNDLE/Contents/Resources/libRack.dylib" ] && [ -f "$NEW/Contents/Resources/libRack.dylib" ]; then
	if ! cmp -s "$BUNDLE/Contents/Resources/libRack.dylib" "$NEW/Contents/Resources/libRack.dylib"; then
		echo "Staged libRack.dylib does not match the built bundle." >&2
		exit 1
	fi
fi

if [ -e "$DEST" ]; then
	mv "$DEST" "$OLD"
fi
if ! mv "$NEW" "$DEST"; then
	if [ -e "$OLD" ]; then
		mv "$OLD" "$DEST" || true
	fi
	echo "Could not install $DEST; restored previous bundle." >&2
	exit 1
fi
trap - EXIT INT TERM
rm -rf "$OLD"
echo "Installed $DEST"
