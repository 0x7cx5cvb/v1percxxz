#!/system/bin/sh
# Default ON — nothing to configure. Remove any off-switch left from older versions.
FLAG=/data/local/tmp/codm_skin_unlock.enabled
[ -f "$FLAG" ] && rm -f "$FLAG"
