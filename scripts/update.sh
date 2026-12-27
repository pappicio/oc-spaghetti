#!/bin/sh
set -eu
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
. "$PLUGIN_DIR/scripts/common.sh"
oc_check
sh "$PLUGIN_DIR/scripts/oc-side.sh" only oc-tunneled-spaghetti "OC Spaghetti" 8793 --update
[ ! -e "$OTHER_DIR" ] ||
    echo "[OC Spaghetti] WARNING: $OTHER_NAME is installed too. Keep only one: oc-plugin remove $OTHER_ID"
# Other side (SoC / SBC), mDNS, API Server and Mode Monitor: asks, and installs only what is missing. Never fatal.
sh "$PLUGIN_DIR/scripts/oc-peer.sh" soc --update || true
oc_setup
exit 0
