/*
 * CODM Skin Unlock + Local Visual Force (rank-safe)
 * Offsets from dump.cs (codm_dumper.py) — see ../skin_offsets.md
 *
 * 1) Gates: IsItemOwned / IsWeaponSkinUnlock / mythic Check*Unlock -> forced true
 *    so the armory shows every skin as owned and selectable
 * 2) List: PlayerOwnItemData.Find -> auto AddFromItemId (client list)
 * 3) Visual: WeaponSkinManager.DoChange / Process — is1P + pref id, your model only
 *
 * libil2cpp loads AFTER specialization: hooks install from a background
 * thread that waits for it instead of spinning in postAppSpecialize.
 *
 * This build merges the il2cpp runtime into libunity.so (259MB) — there is
 * no libil2cpp.so on disk. Target selection prefers libil2cpp.so when a
 * split build ships one, else falls back to libunity.so.
 */

#include <jni.h>
#include <android/log.h>
#include <unistd.h>
#include <dlfcn.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <link.h>
#include <stdint.h>
#include <fcntl.h>
#include <pthread.h>
#include "zygisk.hpp"

#define LOG_TAG "CODMSkin"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// ===== dump.cs offsets (RVA == file offset in this dump) =====

// ownership / unlock gates — hook returns true unconditionally
constexpr uintptr_t OFF_IS_ITEM_OWNED          = 0xAF6A128; // CollectionDataHelper.IsItemOwned
constexpr uintptr_t OFF_IS_COLLECTION_UNLOCKED = 0xAF6D2B0; // CollectionDataHelper.IsCollectionUnlocked
constexpr uintptr_t OFF_IS_WEAPON_SKIN_UNLOCK  = 0x982A17C; // WeaponPromotionInfo.IsWeaponSkinUnlock
constexpr uintptr_t OFF_IS_CAMO_UNLOCKED       = 0xAAB6CFC; // IsSkinCamoConceptUnlocked
constexpr uintptr_t OFF_CAN_CHANGE_SKIN        = 0x6F00718; // WeaponSkinHelper.CanChangeSkin
constexpr uintptr_t OFF_SKIN_VALID_BP          = 0x5A4C3A0; // LoadoutHelper.IsSkinValidForBlueprintWeaponId
constexpr uintptr_t OFF_MYTHIC_ATTACH_UNLOCK   = 0xAD5AF78; // RedGunHelper.CheckAttchMythicSkinUnLock
constexpr uintptr_t OFF_MYTHIC_SHOW_UNLOCK     = 0xAD5B314; // RedGunHelper.CheckMythicShowTypeUnlock
constexpr uintptr_t OFF_MYTHIC_ARMOR_UNLOCK    = 0xAD64CA0; // RedGunHelper.CheckMythicArmorUnlock
constexpr uintptr_t OFF_MYTHIC_SIGHT_UNLOCK    = 0xAD651F4; // RedGunHelper.CheckMythicSightUnlock
constexpr uintptr_t OFF_HAS_MYTHIC_ARMOR       = 0xAD652D4; // RedGunHelper.CheckHasMythicArmor
constexpr uintptr_t OFF_HAS_MYTHIC_SIGHT       = 0xAD6564C; // RedGunHelper.CheckHasMythicSight

// ownership list
constexpr uintptr_t OFF_ADD_FROM_ITEM_ID = 0xACB5CEC; // PlayerOwnItemData.AddFromItemId
constexpr uintptr_t OFF_FIND             = 0xACB6318; // PlayerOwnItemData.Find

// visual force
constexpr uintptr_t OFF_DO_CHANGE        = 0x6EFF9F0; // WeaponSkinManager.DoChange
constexpr uintptr_t OFF_PROCESS          = 0x6F09D38; // WeaponSkinManager.Process
constexpr uintptr_t OFF_HELPER_DO_CHANGE = 0x6F00250; // WeaponSkinHelper.DoChange (static, fallback)

static const char* FLAG_PATH = "/data/local/tmp/codm_skin_unlock.enabled"; // optional off-switch
static const char* PREF_PATH = "/data/local/tmp/codm_skin_pref_id"; // optional forced skin id
// breadcrumb path is per-process: zygote (root) writes to /data/local/tmp before
// specialize; the game process (app uid) can't, so preAppSpecialize redirects
// g_stage_path to the game's own external files dir (app-writable, adb-readable).
static char g_stage_path[256] = "/data/local/tmp/codm_skin_stage.txt";

static uintptr_t g_il2cpp = 0;
static bool g_enabled = false;
static bool g_target = false; // set in preAppSpecialize, read after specialize
static uint32_t g_pref_skin = 0; // 0 = don't override id, only keep ownership path

static uint8_t tramp_find[64]  __attribute__((aligned(16)));
static uint8_t tramp_do[64]    __attribute__((aligned(16)));
static uint8_t tramp_proc[64]  __attribute__((aligned(16)));
static uint8_t tramp_hdo[64]   __attribute__((aligned(16)));
static uint8_t tramp_gate[16][64] __attribute__((aligned(16)));

using Find_fn      = void* (*)(void*, uint32_t);
using Add_fn       = void  (*)(void*, uint32_t);
// DoChange(uint skinID, ulong objID, ManagedAsset*, bool is1P, int changeType, bool IsUIMesh, bool isCleanCamo, bool isCamoMaterial, List*, List*)
using DoChange_fn  = void  (*)(void*, uint32_t, uint64_t, void*, bool, int, bool, bool, bool, void*, void*);
// Process(uint skinID, ulong objID, ManagedAsset*, bool is1P, int changeType, bool IsUIMesh, bool isCleanCamo, List*, List*)
using Process_fn   = void  (*)(void*, uint32_t, uint64_t, void*, bool, int, bool, bool, void*, void*);
// WeaponSkinHelper.DoChange is static: no this-pointer
using HDoChange_fn = void (*)(uint32_t, uint64_t, void*, bool, int, bool, bool, bool, void*, void*);

static Find_fn      orig_Find      = nullptr;
static Add_fn       orig_Add       = nullptr;
static DoChange_fn  orig_DoChange  = nullptr;
static Process_fn   orig_Process   = nullptr;
static HDoChange_fn orig_HDoChange = nullptr;

static inline uintptr_t page_start(uintptr_t a) {
    return a & ~(uintptr_t)(getpagesize() - 1);
}
static bool set_prot(uintptr_t addr, size_t len, int prot) {
    uintptr_t start = page_start(addr);
    size_t sz = (addr - start) + len;
    sz = (sz + getpagesize() - 1) & ~(getpagesize() - 1);
    return mprotect((void*)start, sz, PROT_READ | PROT_WRITE | PROT_EXEC) == 0;
}

// Default ON: no flag file needed. Flag only exists as an off-switch —
// write '0' to FLAG_PATH to disable, delete it (or write '1') to re-enable.
static bool flag_on() {
    int fd = open(FLAG_PATH, O_RDONLY);
    if (fd < 0) return true;
    char c = 0;
    read(fd, &c, 1);
    close(fd);
    return c != '0';
}

static uint32_t load_pref() {
    int fd = open(PREF_PATH, O_RDONLY);
    if (fd < 0) return 0;
    char buf[32] = {};
    int n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    return (uint32_t)strtoul(buf, nullptr, 0);
}

// every Is*/Check* gate lands here: unknown arg list, never calls original,
// always answers true. ARM64: return value in w0, nothing else touched.
static bool hooked_true(...) {
    return true;
}

static void* hooked_Find(void* thiz, uint32_t itemId) {
    if (!thiz) return nullptr;
    void* ret = orig_Find ? orig_Find(thiz, itemId) : nullptr;
    if (ret || !g_enabled) return ret;
    if (orig_Add) {
        orig_Add(thiz, itemId);
        ret = orig_Find ? orig_Find(thiz, itemId) : nullptr;
    }
    return ret;
}

// Local visual force: if is1P and we have a preferred id, swap skinID
static void hooked_DoChange(void* thiz, uint32_t skinID, uint64_t objID, void* root,
                            bool is1P, int changeType, bool IsUIMesh, bool isCleanCamo,
                            bool isCamoMaterial, void* rejectList, void* ultList) {
    if (g_enabled && is1P && g_pref_skin != 0)
        skinID = g_pref_skin;
    if (orig_DoChange)
        orig_DoChange(thiz, skinID, objID, root, is1P, changeType, IsUIMesh,
                      isCleanCamo, isCamoMaterial, rejectList, ultList);
}

static void hooked_Process(void* thiz, uint32_t skinID, uint64_t objID, void* root,
                           bool is1P, int changeType, bool IsUIMesh, bool isCleanCamo,
                           void* rejectList, void* ultList) {
    if (g_enabled && is1P && g_pref_skin != 0)
        skinID = g_pref_skin;
    if (orig_Process)
        orig_Process(thiz, skinID, objID, root, is1P, changeType, IsUIMesh,
                     isCleanCamo, rejectList, ultList);
}

static void hooked_HDoChange(uint32_t skinID, uint64_t objID, void* root,
                             bool is1P, int changeType, bool IsUIMesh, bool isCleanCamo,
                             bool isCamoMaterial, void* rejectList, void* ultList) {
    if (g_enabled && is1P && g_pref_skin != 0)
        skinID = g_pref_skin;
    if (orig_HDoChange)
        orig_HDoChange(skinID, objID, root, is1P, changeType, IsUIMesh,
                       isCleanCamo, isCamoMaterial, rejectList, ultList);
}

static bool hook_arm64(uintptr_t target, void* replace, void** original, uint8_t* tramp) {
    if (!target || !replace) return false;
    if (!set_prot(target, 16, PROT_READ | PROT_WRITE | PROT_EXEC)) return false;
    memcpy(tramp, (void*)target, 16);
    uint32_t* p = (uint32_t*)target;
    p[0] = 0x58000050u; // LDR X16, #8
    p[1] = 0xD61F0200u; // BR X16
    *(uint64_t*)(p + 2) = (uint64_t)replace;
    set_prot(target, 16, PROT_READ | PROT_EXEC);
    uint32_t* t = (uint32_t*)(tramp + 16);
    t[0] = 0x58000050u;
    t[1] = 0xD61F0200u;
    *(uint64_t*)(t + 2) = (uint64_t)(target + 16);
    set_prot((uintptr_t)tramp, 64, PROT_READ | PROT_WRITE | PROT_EXEC);
    if (original) *original = (void*)tramp;
    return true;
}

// heuristic: a real function entry starts with a prologue (PACIASP, STP
// X29/X30, SUB SP, MOV X29). Mid-function RVAs from a stale peek fail this
// and are skipped instead of corrupting live code.
static bool looks_like_entry(uintptr_t addr) {
    if (!addr) return false;
    uint32_t* p = (uint32_t*)addr;
    uint32_t w0 = p[0];
    // Broad ARM64 prologue family check: STP (0xA8/0xA9), MOV X29 (0x91),
    // SUB SP (0xD1), PACI (0xD5), LDR/STR pairs (0xF8/F9). Mid-function
    // RVAs that are arithmetic (ADD/AND/ORR/etc.) or branches fail this.
    uint8_t hi = (w0 >> 24) & 0xFF;
    if (hi == 0xA8 || hi == 0xA9) return true;   // STP (pre/post-index or offset)
    if (hi == 0x91) return true;                  // ADD/MOV (incl. MOV X29, SP)
    if (hi == 0xD1) return true;                  // SUB
    if (hi == 0xD5) return true;                  // PACI / system
    if (hi == 0xF8 || hi == 0xF9) return true;   // LDR/STR (pair)
    if (hi == 0x52 || hi == 0x53) return true;   // MOV (wide immediate)
    return false;
}

// breadcrumb trail: if the device black-screens, this file's last line says
// which stage died. read it after removing the module.
static void stage(const char* s) {
    int fd = open(g_stage_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    char buf[96];
    int n = snprintf(buf, sizeof(buf), "%d %s\n", (int)getpid(), s);
    if (n > 0) write(fd, buf, (size_t)n);
    close(fd);
}

// runs at .so load in every process the module is mapped into — proves
// whether the lib itself survives load before any of our code is called
__attribute__((constructor))
static void on_load() {
    stage("lib-loaded");
}

// exact package roots only — no bare substrings, so a random system
// process can never be mistaken for the game
static bool is_target(const char* n) {
    if (!n) return false;
    return !strncmp(n, "com.activision.callofduty", 25)
        || !strncmp(n, "com.garena.game.codm", 20)
        || !strncmp(n, "com.vng.codmvn", 14)
        || !strncmp(n, "com.tencent.tmgp.cod", 20);
}

// second opinion from the kernel before patching anything
static bool am_i_game() {
    int fd = open("/proc/self/cmdline", O_RDONLY);
    if (fd < 0) return false;
    char buf[128] = {};
    int n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    return is_target(buf);
}

// this build merges the il2cpp runtime into libunity.so (259MB); there is no
// libil2cpp.so on disk. prefer libil2cpp when a split build ships one.
struct LibSearch { uintptr_t il2cpp = 0; uintptr_t unity = 0; };
static int phdr_cb(struct dl_phdr_info* info, size_t, void* data) {
    auto* s = (LibSearch*)data;
    if (!info->dlpi_name) return 0;
    if (!s->il2cpp && strstr(info->dlpi_name, "libil2cpp.so")) {
        s->il2cpp = (uintptr_t)info->dlpi_addr;
        return 1; // preferred target found, stop iterating
    }
    if (!s->unity && strstr(info->dlpi_name, "libunity.so"))
        s->unity = (uintptr_t)info->dlpi_addr;
    return 0;
}
static uintptr_t find_game_lib() {
    LibSearch s{};
    dl_iterate_phdr(phdr_cb, &s);
    return s.il2cpp ? s.il2cpp : s.unity;
}

struct Gate { uintptr_t off; const char* name; };

static const Gate GATES[] = {
    { OFF_IS_ITEM_OWNED,          "IsItemOwned" },
    { OFF_IS_COLLECTION_UNLOCKED, "IsCollectionUnlocked" },
    { OFF_IS_WEAPON_SKIN_UNLOCK,  "IsWeaponSkinUnlock" },
    { OFF_IS_CAMO_UNLOCKED,       "IsSkinCamoConceptUnlocked" },
    { OFF_CAN_CHANGE_SKIN,        "CanChangeSkin" },
    { OFF_SKIN_VALID_BP,          "IsSkinValidForBlueprintWeaponId" },
    { OFF_MYTHIC_ATTACH_UNLOCK,   "CheckAttchMythicSkinUnLock" },
    { OFF_MYTHIC_SHOW_UNLOCK,     "CheckMythicShowTypeUnlock" },
    { OFF_MYTHIC_ARMOR_UNLOCK,    "CheckMythicArmorUnlock" },
    { OFF_MYTHIC_SIGHT_UNLOCK,    "CheckMythicSightUnlock" },
    { OFF_HAS_MYTHIC_ARMOR,       "CheckHasMythicArmor" },
    { OFF_HAS_MYTHIC_SIGHT,       "CheckHasMythicSight" },
};

static void install_hooks() {
    orig_Add = (Add_fn)(g_il2cpp + OFF_ADD_FROM_ITEM_ID);

    if (!looks_like_entry(g_il2cpp + OFF_FIND)) {
        LOGE("Find hook SKIPPED: not a function entry (0x%lx)", (unsigned long)(g_il2cpp + OFF_FIND));
    } else if (hook_arm64(g_il2cpp + OFF_FIND, (void*)hooked_Find, (void**)&orig_Find, tramp_find))
        LOGI("Find hooked");
    else
        LOGE("Find hook FAILED");

    if (!looks_like_entry(g_il2cpp + OFF_DO_CHANGE)) {
        LOGE("DoChange hook SKIPPED: not a function entry (0x%lx)", (unsigned long)(g_il2cpp + OFF_DO_CHANGE));
    } else if (hook_arm64(g_il2cpp + OFF_DO_CHANGE, (void*)hooked_DoChange, (void**)&orig_DoChange, tramp_do))
        LOGI("DoChange hooked (local visual)");
    else if (looks_like_entry(g_il2cpp + OFF_HELPER_DO_CHANGE) &&
             hook_arm64(g_il2cpp + OFF_HELPER_DO_CHANGE, (void*)hooked_HDoChange,
                        (void**)&orig_HDoChange, tramp_hdo))
        LOGI("DoChange hooked via WeaponSkinHelper fallback");
    else
        LOGE("DoChange hook FAILED");

    if (!looks_like_entry(g_il2cpp + OFF_PROCESS)) {
        LOGE("Process hook SKIPPED: not a function entry (0x%lx)", (unsigned long)(g_il2cpp + OFF_PROCESS));
    } else if (hook_arm64(g_il2cpp + OFF_PROCESS, (void*)hooked_Process, (void**)&orig_Process, tramp_proc))
        LOGI("Process hooked (local visual)");

    int ok = 0;
    for (int i = 0; i < (int)(sizeof(GATES) / sizeof(GATES[0])); ++i) {
        if (!looks_like_entry(g_il2cpp + GATES[i].off)) {
            LOGE("gate SKIPPED (not entry): %s (0x%lx)", GATES[i].name,
                 (unsigned long)(g_il2cpp + GATES[i].off));
            continue;
        }
        if (hook_arm64(g_il2cpp + GATES[i].off, (void*)hooked_true, nullptr, tramp_gate[i]))
            ++ok;
        else
            LOGE("gate FAILED: %s", GATES[i].name);
    }
    LOGI("%d/%d unlock gates hooked", ok, (int)(sizeof(GATES) / sizeof(GATES[0])));
}

// libil2cpp is not loaded yet when postAppSpecialize runs — the old 6s spin
// expired before the game ever started and no hook got installed.
static void* installer(void*) {
    stage("waiting-runtime");
    for (int i = 0; i < 600 && !g_il2cpp; ++i) { // up to 90s
        g_il2cpp = find_game_lib();
        if (!g_il2cpp) usleep(150000);
    }
    if (!g_il2cpp) { LOGE("runtime lib not found"); stage("no-runtime"); return nullptr; }
    if (!am_i_game()) { stage("cmdline-mismatch"); return nullptr; }
    LOGI("runtime lib @ %p", (void*)g_il2cpp);
    stage("installing-hooks");
    install_hooks();
    stage("hooks-done");
    return nullptr;
}

using zygisk::Api;
using zygisk::AppSpecializeArgs;

class CodmSkinModule : public zygisk::ModuleBase {
public:
    void onLoad(Api* api, JNIEnv* env) override {
        api_ = api; env_ = env;
    }
    void preAppSpecialize(AppSpecializeArgs* args) override {
        g_target = false;
        const char* name = env_->GetStringUTFChars(args->nice_name, nullptr);
        if (name) {
            g_target = is_target(name);
            env_->ReleaseStringUTFChars(args->nice_name, name);
        }
        // no DLCLOSE: it is a known crash vector in some zygisk implementations
        // during early boot. cost is one idle mapped lib in non-target processes;
        // postAppSpecialize does zero work there.
        if (g_target) {
            LOGI("CODM process detected");
            // switch breadcrumb to the game's own files dir — app-writable,
            // survives the specialize uid drop so postAppSpecialize/installer
            // can keep writing it.
            if (name) snprintf(g_stage_path, sizeof(g_stage_path),
                               "/storage/emulated/0/Android/data/%s/files/codm_skin_stage.txt", name);
            stage("pre-target");
        }
    }
    void postAppSpecialize(const AppSpecializeArgs*) override {
        if (!g_target) return; // non-target: no file I/O, no threads, nothing
        stage("post-target");
        g_enabled = flag_on();
        g_pref_skin = load_pref();
        LOGI("enabled=%d pref_skin=%u", g_enabled ? 1 : 0, g_pref_skin);

        pthread_t t;
        if (pthread_create(&t, nullptr, installer, nullptr) == 0)
            pthread_detach(t);
        else
            LOGE("installer thread failed");
    }
private:
    Api* api_ = nullptr;
    JNIEnv* env_ = nullptr;
};
REGISTER_ZYGISK_MODULE(CodmSkinModule)
