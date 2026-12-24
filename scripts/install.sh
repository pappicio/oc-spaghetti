#!/bin/sh
set -eu
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
. "$PLUGIN_DIR/scripts/common.sh"
oc_check
oc_only_one
oc_setup
exit 0
