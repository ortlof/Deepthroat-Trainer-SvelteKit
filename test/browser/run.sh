#!/bin/sh
# Local browser checks for the web UI (macOS only, uses system WKWebView; not in CI).
#
# Serves the built interface from a mock trainer device at loopback, drives it
# in a real headless WebKit view at phone and desktop sizes and checks the
# Trainer, Game and Setup pages. Needs the interface dependencies installed and
# Xcode command line tools (swiftc).
#
#   test/browser/run.sh
#
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$ROOT"

if ! command -v swiftc >/dev/null 2>&1; then
	echo "swiftc is required for the local browser tests (macOS command line tools)" >&2
	exit 2
fi

(cd interface && npm run build >/dev/null)

TMP=$(mktemp -d "${TMPDIR:-/tmp}/dtt-browser-test.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/swift" "$TMP/clang"
SWIFT_MODULECACHE_PATH="$TMP/swift" CLANG_MODULE_CACHE_PATH="$TMP/clang" \
	swiftc -O test/browser/browser-driver.swift -o "$TMP/browser-driver"
node test/browser/run.mjs "$TMP/browser-driver"
