#!/bin/sh
# Shared by install.sh / uninstall.sh
PYTHON="/usr/data/python-hf/bin/python3"
DATA_DIR="/usr/data/opencreator/oc_spaghetti_data"
PORT=8793
ICON="M12,9A3,3 0 0,0 9,12A3,3 0 0,0 12,15A3,3 0 0,0 15,12A3,3 0 0,0 12,9M12,17A5,5 0 0,1 7,12A5,5 0 0,1 12,7A5,5 0 0,1 17,12A5,5 0 0,1 12,17M12,4.5C7,4.5 2.73,7.61 1,12C2.73,16.39 7,19.5 12,19.5C17,19.5 21.27,16.39 23,12C21.27,7.61 17,4.5 12,4.5Z"

soc_ip() {
    ip -4 route get 1.1.1.1 2>/dev/null | sed -n 's/.* src \([0-9.]*\).*/\1/p' | head -n 1
}

oc_setup() {
    [ -d /usr/data/opencreator ] || { echo "[OC Spaghetti] ERROR: this plugin is for the Creator 5"; exit 1; }
    BIN="$PLUGIN_DIR/scripts/oc-spaghetti"
    [ -f "$BIN" ] || { echo "[OC Spaghetti] ERROR: native binary missing: $BIN (run build.sh first)"; exit 1; }
    for f in standard.param standard.bin light.param light.bin; do
        [ -f "$PLUGIN_DIR/models/$f" ] || { echo "[OC Spaghetti] ERROR: missing models/$f"; exit 1; }
    done
    grep -qw msa /proc/cpuinfo || echo "[OC Spaghetti] WARNING: this CPU does not report MSA, the binary needs it."
    chmod 755 "$BIN" "$PLUGIN_DIR"/scripts/*.sh 2>/dev/null || true
    chmod 755 "$PLUGIN_DIR" "$PLUGIN_DIR/web" "$PLUGIN_DIR/models" 2>/dev/null || true
    chmod 644 "$PLUGIN_DIR"/web/* "$PLUGIN_DIR"/models/* 2>/dev/null || true
    mkdir -p "$DATA_DIR/alerts"

    SOC_IP="$(soc_ip)"
    [ -z "$SOC_IP" ] || sed -i "s|\"open_link\": *\"[^\"]*\"|\"open_link\": \"http://$SOC_IP:$PORT/\"|" "$PLUGIN_DIR/opencreator-plugin.json" 2>/dev/null || true
    if [ -x "$PYTHON" ] && [ -f "$PLUGIN_DIR/scripts/oc_navi.py" ]; then
        OC_NAVI_HOST="$SOC_IP" "$PYTHON" -I "$PLUGIN_DIR/scripts/oc_navi.py" add "OC Spaghetti" $PORT "/" "$ICON" 94 ||
            echo "[OC Spaghetti] WARNING: Mainsail menu not changed."
    fi
    echo "[OC Spaghetti] Web page: http://${SOC_IP:-<printer IP>}:$PORT/"
    echo "[OC Spaghetti] Tip: start with action \"Alert only\", check the history, then choose pause/cancel."
}
