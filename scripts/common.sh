#!/bin/sh
# Shared by install.sh / uninstall.sh
PYTHON="/usr/data/python-hf/bin/python3"
DATA_DIR="/usr/data/opencreator/oc_spaghetti_data"
PORT=8793
ICON="M12,9A3,3 0 0,0 9,12A3,3 0 0,0 12,15A3,3 0 0,0 15,12A3,3 0 0,0 12,9M12,17A5,5 0 0,1 7,12A5,5 0 0,1 12,7A5,5 0 0,1 17,12A5,5 0 0,1 12,17M12,4.5C7,4.5 2.73,7.61 1,12C2.73,16.39 7,19.5 12,19.5C17,19.5 21.27,16.39 23,12C21.27,7.61 17,4.5 12,4.5Z"

soc_ip() {
    ip -4 route get 1.1.1.1 2>/dev/null | sed -n 's/.* src \([0-9.]*\).*/\1/p' | head -n 1
}

# Creator 5 AI (c5-ai, plugin id sep-ai) does the same job with the same camera: only one can be installed.
OTHER_ID="sep-ai"
OTHER_NAME="Creator 5 AI (c5-ai)"
OTHER_DIR="/usr/data/opencreator/plugins/$OTHER_ID"
OC_PLUGIN="/usr/data/opencreator/plugin-manager/oc-plugin"

# At install: asks to remove it. oc-plugin shows this script's output only at the end, so the question
# goes straight to the terminal. Any answer but yes, or no terminal: OC Spaghetti is not installed.
oc_only_one() {
    [ -e "$OTHER_DIR" ] || return 0

    if ! ( : </dev/tty >/dev/tty ) 2>/dev/null; then
        echo "[OC Spaghetti] ERROR: $OTHER_NAME is installed, and only one spaghetti detector can be."
        echo "[OC Spaghetti] Remove it first: oc-plugin remove $OTHER_ID"
        exit 1
    fi

    {
        echo
        echo "[OC Spaghetti] $OTHER_NAME is already installed."
        echo "Only one spaghetti detector can be installed: they would both watch the camera"
        echo "and both act on the same print."
        printf "Remove %s and go on? Its settings and photos are kept. [y/N]: " "$OTHER_NAME"
    } >/dev/tty
    ANSWER=""
    read -r ANSWER </dev/tty || true
    case "$ANSWER" in
        y|Y|yes|YES|Yes|s|S|si|SI|Si|sì|Sì) ;;
        *)
            echo "[OC Spaghetti] $OTHER_NAME was kept: OC Spaghetti is not installed."
            exit 1 ;;
    esac

    if ! sh "$OC_PLUGIN" remove "$OTHER_ID" --keep-data >/dev/tty 2>&1 || [ -e "$OTHER_DIR" ]; then
        echo "[OC Spaghetti] ERROR: $OTHER_NAME could not be removed: OC Spaghetti is not installed."
        echo "[OC Spaghetti] Try: oc-plugin remove $OTHER_ID"
        exit 1
    fi
    echo "[OC Spaghetti] $OTHER_NAME removed (settings and photos kept)."
}

# What OC Spaghetti needs, checked before anything is changed.
oc_check() {
    [ -d /usr/data/opencreator ] || { echo "[OC Spaghetti] ERROR: this plugin is for the Creator 5"; exit 1; }
    BIN="$PLUGIN_DIR/scripts/oc-spaghetti"
    [ -f "$BIN" ] || { echo "[OC Spaghetti] ERROR: native binary missing: $BIN (run build.sh first)"; exit 1; }
    for f in standard.param standard.bin light.param light.bin; do
        [ -f "$PLUGIN_DIR/models/$f" ] || { echo "[OC Spaghetti] ERROR: missing models/$f"; exit 1; }
    done
}

oc_setup() {
    grep -qw msa /proc/cpuinfo || echo "[OC Spaghetti] WARNING: this CPU does not report MSA, the binary needs it."
    # files keep the modes they have in git: changing them here would leave local changes in the
    # checkout and break "oc-plugin update". The scripts are run with sh, only the binary needs it.
    [ -x "$BIN" ] || chmod 755 "$BIN" 2>/dev/null || true
    mkdir -p "$DATA_DIR/alerts"

    SOC_IP="$(soc_ip)"
    if [ -x "$PYTHON" ] && [ -f "$PLUGIN_DIR/scripts/oc_navi.py" ]; then
        OC_NAVI_HOST="$SOC_IP" "$PYTHON" -I "$PLUGIN_DIR/scripts/oc_navi.py" add "OC Spaghetti" $PORT "/" "$ICON" 94 ||
            echo "[OC Spaghetti] WARNING: Mainsail menu not changed."
    fi
    echo "[OC Spaghetti] Web page: http://${SOC_IP:-<printer IP>}:$PORT/"
    echo "[OC Spaghetti] Tip: start with action \"Alert only\", check the history, then choose pause/cancel."
}
