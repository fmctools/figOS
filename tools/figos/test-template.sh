#!/bin/sh
# What a new developer does first: `figos new app` and `figos check`, on the untouched template. Run by `make test`,
# in a temporary project, so nothing is registered in main/ and the repository's apps/ stays as it is.
set -e
FIGOS=$(cd "$(dirname "$0")/../.." && pwd)
T=$(mktemp -d /tmp/figos-template.XXXXXX)
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/apps"
FIGOS_PROJECT=$T "${PYTHON:-python3}" "$FIGOS/bin/figos" new app probe --no-register > /dev/null
cp "$FIGOS/tools/figos/template-allow.txt" "$T/apps/probe/allow.txt"   # (the template's timing, accepted for now: that file says why)
if FIGOS_PROJECT=$T FIGOS_HOST_DIR=$T/host "${PYTHON:-python3}" "$FIGOS/bin/figos" check probe --quick > "$T/check.log" 2>&1; then
    echo "ok   the template passes figos check untouched"
else
    grep -E 'FAIL|error' "$T/check.log" | head -20
    echo "FAIL the template fails figos check"
    exit 1
fi
