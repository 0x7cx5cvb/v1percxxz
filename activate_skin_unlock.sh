#!/system/bin/sh
# CODM Skin Unlock ON — default state, no config needed.
# Kept only for the optional local visual skin id.
#
# Usage:
#   sh activate_skin_unlock.sh              # ownership force only (same as doing nothing)
#   sh activate_skin_unlock.sh 12345678     # also force this skin id on YOUR model in-match

FLAG="/data/local/tmp/codm_skin_unlock.enabled"
PREF="/data/local/tmp/codm_skin_pref_id"
LOG="/data/local/tmp/codm_skin_unlock.log"
MODID="com.night.codm.skin"
TARGET="/data/adb/activate_skin_unlock.sh"

[ -d /data/adb ] && cp "$0" "$TARGET" 2>/dev/null && chmod 755 "$TARGET" 2>/dev/null
: > "$LOG" 2>/dev/null
log() { echo "$*"; echo "[$(date '+%H:%M:%S')] $*" >> "$LOG" 2>/dev/null; }

log "=== CODM Skin Unlock ON ==="
id | grep -q "uid=0" || { log "[!] not root"; exit 1; }
log "[+] root ok"

# clear off-switch if one was written
[ -f "$FLAG" ] && rm -f "$FLAG" && log "[+] off-switch cleared"
log "[+] enabled (default on)"

if [ -n "$1" ]; then
    echo "$1" > "$PREF"
    chmod 644 "$PREF"
    log "[+] pref skin id = $1"
else
    rm -f "$PREF"
    log "[*] no pref — ownership path only"
fi

PKG=""
for p in com.activision.callofduty.shooter com.garena.game.codm com.vng.codmvn com.tencent.tmgp.cod; do
    pm path "$p" >/dev/null 2>&1 && PKG="$p" && break
done
[ -n "$PKG" ] && { am force-stop "$PKG" 2>/dev/null; log "[+] game stopped — relaunch to apply"; }
log "=== DONE ==="
