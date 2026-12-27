#!/bin/sh
set -eu
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
. "$PLUGIN_DIR/scripts/common.sh"
oc_check
# There is one for the SBC too, and only one of the two is installed
sh "$PLUGIN_DIR/scripts/oc-side.sh" only oc-tunneled-spaghetti "OC Spaghetti" 8793
oc_only_one
# Other side (SoC / SBC), mDNS, API Server and Mode Monitor: asks, and installs only what is missing. Never fatal.
OC_PEER_OUT="$(mktemp 2>/dev/null || echo "/tmp/oc-peer.$$")"; export OC_PEER_OUT      # its answers
OC_PEER_KEEP=1 sh "$PLUGIN_DIR/scripts/oc-peer.sh" soc || true
# Here, or on the SBC? With 256 MB of memory only there
sh "$PLUGIN_DIR/scripts/oc-side.sh" choose oc-tunneled-spaghetti "OC Spaghetti" 8793 || { rm -f "$OC_PEER_OUT"; exit 1; }
rm -f "$OC_PEER_OUT"
oc_setup
exit 0
