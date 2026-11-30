# CODM Skin Unlock — dump.cs offsets

Client ownership + **local 1P visual force** (your model only).
Structure from codezynn/codm-cheat, offsets re-derived from your `dump.cs`.

## Rank
- You can see the skin on **your** character in-match if you pass a skin id.
- Other players and server still see your real loadout.

## MT Manager
1. Flash module → Zygisk ON → reboot. **Done — unlock is on by default, no config.**
2. Optional OFF: `sh /data/adb/deactivate_skin_unlock.sh` (writes `/data/local/tmp/codm_skin_unlock.enabled` = `0`)
3. Optional forced visual id (your model only): `sh /data/adb/activate_skin_unlock.sh <skinId>`

## Offsets (dump.cs, RVA == file offset, base 0x744D899000 for VA)

| Hook | Class | RVA |
|---|---|---|
| Find | PlayerOwnItemData | `0xACB6318` |
| AddFromItemId | PlayerOwnItemData | `0xACB5CEC` |
| DoChange | WeaponSkinManager | `0x6EFF9F0` |
| Process | WeaponSkinManager | `0x6F09D38` |
| DoChange (fallback) | WeaponSkinHelper (static) | `0x6F00250` |

Full catalog: `../skin_offsets.md` (RedGunHelper mythic RVAs, 14 proto Write/Read pairs, config classes).

## Build
```
ndk-build NDK_PROJECT_PATH=$PWD APP_BUILD_SCRIPT=$PWD/zygisk/Android.mk \
  NDK_APPLICATION_MK=$PWD/zygisk/Application.mk NDK_LIBS_OUT=$PWD/libs NDK_OUT=$PWD/obj
```
or push and let GitHub Actions run it (`.github/workflows/build.yml`).

Zip layout: `zygisk/arm64-v8a.so` + `module.prop` + `META-INF/`.

## Black screen / boot issue
The module writes a breadcrumb trail to `/storage/emulated/0/Android/data/<pkg>/files/codm_skin_stage.txt`
(the game's own files dir, app-writable and adb-readable). The old path
`/data/local/tmp/codm_skin_stage.txt` is no longer used because the game
uid cannot write there after specialize.
If the device black-screens at the logo: remove the module, boot, then read that
file — the last line names the stage that died (`lib-loaded`, `pre-target`,
`post-target`, `waiting-runtime`, `installing-hooks`, `hooks-done`).
`adb logcat -b crash` during the black screen also has it.

Note: this build merges the il2cpp runtime into `libunity.so` (there is no
`libil2cpp.so` on disk). Target selection prefers `libil2cpp.so` when a split
build ships one, else falls back to `libunity.so`. Some peeked RVAs landed
mid-function in `libunity.so`; the `looks_like_entry` guard skips those
instead of patching.

## Gotchas
- Signatures on DoChange/Process are assumed from the 1.6.57 reference — dump strips parameter lists.
  If the game crashes on skin change, the arg count drifted: re-dump without dedupe and check.
- Dump strips field offsets; equipping on the server still goes through the real proto messages
  (CSInventoryChgWeaponSkin etc. — see skin_offsets.md §7).
