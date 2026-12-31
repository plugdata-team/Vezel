#!/bin/bash
# Installs a test app on an iPhone or iPad, and runs it there: run-ios.sh <app> [arguments]
# Set VEZEL_IOS_DEVICE to the name or UDID of the device if there's more than one
set -euo pipefail

app="${1%.app/*}"
app="${app%.app}.app"
shift
device="${VEZEL_IOS_DEVICE:-$(xcrun devicectl list devices | awk '/physical/ && /available|connected/ && !/unavailable/' | grep -oE '[0-9A-F]{8}-[0-9A-F]{16}' | head -1 || true)}"
[[ -n "$device" ]] || { echo "No iPhone or iPad found, connect and unlock one"; exit 1; }
id="$(/usr/libexec/PlistBuddy -c "Print :CFBundleIdentifier" "$app/Info.plist")"
output="$(mktemp)"
trap 'rm -f "$output"' EXIT

xcrun devicectl --quiet device install app --device "$device" "$app"
xcrun devicectl device process launch --device "$device" --terminate-existing --console "$id" -- "$@" 2>&1 | tee "$output" || true

# Files that the app saved, next to the app
results="$(dirname "$app")/results"
mkdir -p "$results"
xcrun devicectl --quiet device copy from --device "$device" --domain-type appDataContainer --domain-identifier "$id" --source Documents --destination "$results" || echo "Could not copy the results"

code="$(sed -n 's/^Exit code \([0-9]*\).*/\1/p' "$output" | tail -1)"
[[ -n "$code" ]] || { echo "The app crashed or got closed"; exit 1; }
exit "$code"
