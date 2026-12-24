#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <type_traits>
#include <sys/mman.h>
#include <unistd.h>

#include "imgui.h"
#include "backends/imgui_impl_opengl3.h"
#include "hud_font_data.h"
#include "shot_feedback.h"

#define LOG_TAG "libshot"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

// Exact mangled symbol names from libnba2k20_clean_opt.so
static const char* kShotReleasedSym =
    "_Z29JumpshotFeedback_ShotReleasedPK8AI_ACTORff23MVS_SHOT_RELEASE_TIMING10string_crc";
static const char* kGetShotTimingSym =
    "_Z24MVS_GetShotReleaseTimingPK12AI_NBA_ACTOR";
static const char* kIsCtrlLocalSym =
    "_Z26Lockstep_IsControllerLocali";
static const char* kContestingDefenderSym =
    "_Z25MVS_GetContestingDefenderPK12AI_NBA_ACTORf5angle";
static const char* kScoringAnimTypeSym =
    "_Z22MVS_GetScoringAnimTypePK12AI_NBA_ACTOR";
static const char* kIsLayupAnimSym = "_Z19MVS_IsLayupAnimType21MVS_SCORING_ANIM_TYPE";
static const char* kIsDunkAnimSym  = "_Z18MVS_IsDunkAnimType21MVS_SCORING_ANIM_TYPE";
static const char* kFreeThrowReleaseSym = "_Z23FreeThrow_HandleRelease5_bool";
static const char* kShotIndicatorSym =
    "_Z35ShotIndicator_OnShotCommandReleasedP9AI_PLAYER23MVS_SHOT_RELEASE_TIMINGf";
static const char* kFreeThrowIsAiSym = "_Z22FreeThrow_IsAiShootingv";

using FreeThrowRelease_t = void (*)(int forced);
using ShotIndicator_t    = void (*)(void* player, int timing, float error);
using FreeThrowIsAi_t    = int  (*)();
using ShotReleased_t     = void (*)(const void* actor, float shotPct, float distCm, int timing, uint32_t crc);
using GetShotTiming_t    = int  (*)(const void* actor);
using IsCtrlLocal_t      = int  (*)(int controllerId);
// Nearest opponent within maxDistCm inside +/-halfAngle (0x10000 = 360 deg), or null.
using ContestingDefender_t = const void* (*)(const void* actor, float maxDistCm, int halfAngle);
using ScoringAnimType_t    = int  (*)(const void* actor);
using IsAnimType_t         = bool (*)(int animType);

static ShotReleased_t     g_origShotReleased     = nullptr;
static GetShotTiming_t    g_fnGetShotTiming      = nullptr;
static IsCtrlLocal_t      g_fnIsCtrlLocal        = nullptr;
static ContestingDefender_t g_fnContestingDefender = nullptr;
static ScoringAnimType_t    g_fnScoringAnimType    = nullptr;
static IsAnimType_t         g_fnIsLayupAnim        = nullptr;
static IsAnimType_t         g_fnIsDunkAnim         = nullptr;

static FreeThrowRelease_t g_origFreeThrowRelease = nullptr;
static ShotIndicator_t    g_origShotIndicator    = nullptr;
static FreeThrowIsAi_t    g_fnFreeThrowIsAi      = nullptr;
static bool g_inFreeThrowRelease = false;

static bool g_imguiInitialized = false;
static bool g_swapHooked = false;

struct PendingShot {
    char timing[32];
    char coverage[32];
    char distance[24];
    int  timingTier;
    int  coverageTier;
};

static pthread_mutex_t g_pendingMutex = PTHREAD_MUTEX_INITIALIZER;
static bool g_hasPendingShot = false;
static PendingShot g_pendingShot{};

// Timing colors:
//   Green  (0): EXCELLENT
//   Yellow (1): SLIGHTLY EARLY, SLIGHTLY LATE, EARLY, LATE
//   Red    (2): VERY EARLY, VERY LATE
static void MapTiming(int timing, const char*& labelOut, int& tierOut) {
    switch (timing) {
        case 1:  labelOut = "VERY EARLY";     tierOut = 2; break;
        case 2:  labelOut = "SLIGHTLY EARLY"; tierOut = 1; break;
        case 3:  labelOut = "EXCELLENT";      tierOut = 0; break;
        case 4:  labelOut = "SLIGHTLY LATE";  tierOut = 1; break;
        case 5:  labelOut = "VERY LATE";      tierOut = 2; break;
        case 6:  labelOut = "LATE";           tierOut = 1; break;
        default: labelOut = "RELEASE";        tierOut = 0; break;
    }
}

// Coverage = how close the nearest defender in front of the shooter is, asked from the game.
// Tune the distances (cm) here if a label feels too strict or too loose.
static void MapCoverage(const void* actor, const char*& labelOut, int& tierOut) {
    if (!g_fnContestingDefender) { labelOut = "--"; tierOut = 3; return; }
    const int front = 0x4000;  // +/-90 deg
    if (g_fnContestingDefender(actor, 100.0f, front))      { labelOut = "HEAVILY CONTESTED"; tierOut = 2; }
    else if (g_fnContestingDefender(actor, 160.0f, front)) { labelOut = "CONTESTED";         tierOut = 1; }
    else if (g_fnContestingDefender(actor, 230.0f, front)) { labelOut = "OPEN";              tierOut = 0; }
    else                                                   { labelOut = "WIDE OPEN";         tierOut = 0; }
}

static void FormatDistanceFeetInches(float distCm, char* buf, size_t bufSize) {
    if (distCm < 0.0f) distCm = 0.0f;
    int totalInches = static_cast<int>(distCm / 2.54f + 0.5f);
    int feet        = totalInches / 12;
    int inches      = totalInches % 12;
    std::snprintf(buf, bufSize, "%d'%d\"", feet, inches);
}

static void PublishShot(const char* timingLabel, const char* coverageLabel, const char* distBuf,
                        int timingTier, int coverageTier) {
    pthread_mutex_lock(&g_pendingMutex);
    std::strncpy(g_pendingShot.timing,   timingLabel,   sizeof(g_pendingShot.timing) - 1);
    std::strncpy(g_pendingShot.coverage, coverageLabel, sizeof(g_pendingShot.coverage) - 1);
    std::strncpy(g_pendingShot.distance, distBuf,       sizeof(g_pendingShot.distance) - 1);
    g_pendingShot.timing[sizeof(g_pendingShot.timing) - 1]     = '\0';
    g_pendingShot.coverage[sizeof(g_pendingShot.coverage) - 1] = '\0';
    g_pendingShot.distance[sizeof(g_pendingShot.distance) - 1] = '\0';
    g_pendingShot.timingTier   = timingTier;
    g_pendingShot.coverageTier = coverageTier;
    g_hasPendingShot = true;
    pthread_mutex_unlock(&g_pendingMutex);
}

// A free throw never reaches JumpshotFeedback_ShotReleased. The game reports its release
// timing to the shot indicator from inside FreeThrow_HandleRelease, so read it there.
static void hooked_FreeThrowRelease(int forced) {
    g_inFreeThrowRelease = true;
    if (g_origFreeThrowRelease) g_origFreeThrowRelease(forced);
    g_inFreeThrowRelease = false;
}

static void hooked_ShotIndicator(void* player, int timing, float error) {
    if (g_inFreeThrowRelease && g_fnFreeThrowIsAi && !g_fnFreeThrowIsAi()) {
        const char* timingLabel = nullptr;
        int timingTier = 0;
        MapTiming(timing, timingLabel, timingTier);
        LOGI("Free throw: timing=%d (%s) error=%.3f", timing, timingLabel, error);
        PublishShot(timingLabel, "FREE THROW", "15'0\"", timingTier, 3);
    }
    if (g_origShotIndicator) g_origShotIndicator(player, timing, error);
}

static bool IsLocalUserActor(const void* actor) {
    if (!actor) return false;
    const uint8_t* ctrlInfo = *reinterpret_cast<const uint8_t* const*>(
        reinterpret_cast<const uint8_t*>(actor) + 0x28
    );
    if (!ctrlInfo) return false;
    const int controllerId = *reinterpret_cast<const int*>(ctrlInfo);
    const int nonLocalFlag = *reinterpret_cast<const int*>(ctrlInfo + 0x8);
    if (controllerId == -1 || nonLocalFlag != 0) return false;
    if (g_fnIsCtrlLocal && !g_fnIsCtrlLocal(controllerId)) return false;
    return true;
}

static void hooked_JumpshotFeedback_ShotReleased(
    const void* actor, float shotPct, float distCm, int timing, uint32_t crc
) {
    // Skip opponent / CPU shots (only show feedback for your own controlled player)
    if (!IsLocalUserActor(actor)) {
        if (g_origShotReleased) {
            g_origShotReleased(actor, shotPct, distCm, timing, crc);
        }
        return;
    }

    // Try direct call to MVS_GetShotReleaseTiming(actor) if timing arg is 0
    int liveTiming = timing;
    if (liveTiming == 0 && g_fnGetShotTiming && actor) {
        liveTiming = g_fnGetShotTiming(actor);
    }

    const char* timingLabel   = nullptr;
    const char* coverageLabel = nullptr;
    int timingTier   = 0;
    int coverageTier = 0;

    MapTiming(liveTiming, timingLabel, timingTier);

    // Layups and dunks have no shot meter, so there is no release to grade.
    if (g_fnScoringAnimType && g_fnIsLayupAnim && g_fnIsDunkAnim) {
        const int anim = g_fnScoringAnimType(actor);
        if (g_fnIsLayupAnim(anim) || g_fnIsDunkAnim(anim)) {
            timingLabel = "NONE";
            timingTier  = 3;
        }
    }

    MapCoverage(actor, coverageLabel, coverageTier);

    char distBuf[24];
    FormatDistanceFeetInches(distCm, distBuf, sizeof(distBuf));

    LOGI("Shot: argT=%d liveT=%d (%s) pct=%.3f dist=%.1fcm (%s) cover=%s crc=0x%08x",
         timing, liveTiming, timingLabel, shotPct, distCm, distBuf, coverageLabel, crc);

    PublishShot(timingLabel, coverageLabel, distBuf, timingTier, coverageTier);

    if (g_origShotReleased) {
        g_origShotReleased(actor, shotPct, distCm, timing, crc);
    }
}

static void InitImGui(int width, int height) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));

    ImFontConfig fontCfg;
    fontCfg.FontDataOwnedByAtlas = false;
    fontCfg.OversampleH = 2;
    fontCfg.OversampleV = 2;

    ImFont* hudFont = io.Fonts->AddFontFromMemoryTTF(
        const_cast<unsigned char*>(g_hudFontData),
        static_cast<int>(g_hudFontDataSize),
        28.0f,
        &fontCfg
    );
    if (hudFont) {
        io.FontDefault = hudFont;
    } else {
        io.Fonts->AddFontDefault();
    }

    ImGui::StyleColorsDark();
    ImGui_ImplOpenGL3_Init("#version 300 es");

    g_imguiInitialized = true;
}

static EGLBoolean hooked_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    PendingShot shotCopy{};
    bool showLive = false;
    pthread_mutex_lock(&g_pendingMutex);
    if (g_hasPendingShot) {
        shotCopy = g_pendingShot;
        g_hasPendingShot = false;
        showLive = true;
    }
    pthread_mutex_unlock(&g_pendingMutex);

    // Hidden panel: hand the frame straight back to the game.
    if (!showLive && !(g_imguiInitialized && ShotFeedback_IsVisible()))
        return eglSwapBuffers(dpy, surface);

    EGLint w = 0, h = 0;
    eglQuerySurface(dpy, surface, EGL_WIDTH, &w);
    eglQuerySurface(dpy, surface, EGL_HEIGHT, &h);

    if (w > 0 && h > 0) {
        if (!g_imguiInitialized) InitImGui(w, h);

        ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(w), static_cast<float>(h));
        ImGui_ImplOpenGL3_NewFrame();
        ImGui::NewFrame();

        if (showLive) {
            ShotFeedback_Show1x3(
                shotCopy.timing,
                shotCopy.coverage,
                shotCopy.distance,
                shotCopy.timingTier,
                shotCopy.coverageTier
            );
        }

        ShotFeedback_Draw();

        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }

    return eglSwapBuffers(dpy, surface);
}

static bool PatchGotSlot(void** slot, void* newFn, void** origOut, uintptr_t page, bool readOnly) {
    if (*slot == newFn) return false;
    void* start = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(slot) & ~(page - 1));
    if (mprotect(start, page, PROT_READ | PROT_WRITE) != 0) return false;
    if (origOut && *origOut == nullptr) {
        *origOut = *slot;
    }
    __atomic_store_n(slot, newFn, __ATOMIC_SEQ_CST);
    if (readOnly) mprotect(start, page, PROT_READ);
    return true;
}

static int PatchLibrary(dl_phdr_info* info, size_t, void* self) {
    const ElfW(Addr) base = info->dlpi_addr;
    if (reinterpret_cast<void*>(base) == self || !info->dlpi_name ||
        std::strncmp(info->dlpi_name, "/data/", 6) != 0) return 0;

    // Resolve MVS_GetShotReleaseTiming once from the game library
    if (!g_fnGetShotTiming || !g_fnIsCtrlLocal || !g_fnContestingDefender || !g_fnFreeThrowIsAi) {
        void* h = dlopen(info->dlpi_name, RTLD_NOLOAD);
        if (h) {
            if (!g_fnGetShotTiming) {
                void* sym = dlsym(h, kGetShotTimingSym);
                if (sym) {
                    g_fnGetShotTiming = reinterpret_cast<GetShotTiming_t>(sym);
                    LOGI("resolved MVS_GetShotReleaseTiming in %s", info->dlpi_name);
                }
            }
            if (!g_fnIsCtrlLocal) {
                void* sym = dlsym(h, kIsCtrlLocalSym);
                if (sym) {
                    g_fnIsCtrlLocal = reinterpret_cast<IsCtrlLocal_t>(sym);
                    LOGI("resolved Lockstep_IsControllerLocal in %s", info->dlpi_name);
                }
            }
            auto resolve = [h](auto& fn, const char* sym) {
                if (!fn) fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(h, sym));
            };
            resolve(g_fnContestingDefender, kContestingDefenderSym);
            resolve(g_fnScoringAnimType, kScoringAnimTypeSym);
            resolve(g_fnIsLayupAnim, kIsLayupAnimSym);
            resolve(g_fnIsDunkAnim, kIsDunkAnimSym);
            resolve(g_fnFreeThrowIsAi, kFreeThrowIsAiSym);
            dlclose(h);
        }
    }

    const ElfW(Dyn)* dyn = nullptr;
    uintptr_t relroStart = 0, relroEnd = 0;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type == PT_DYNAMIC)
            dyn = reinterpret_cast<const ElfW(Dyn)*>(base + ph.p_vaddr);
        if (ph.p_type == PT_GNU_RELRO) {
            relroStart = base + ph.p_vaddr;
            relroEnd = relroStart + ph.p_memsz;
        }
    }
    if (!dyn) return 0;

    const char* strtab = nullptr;
    const ElfW(Sym)* symtab = nullptr;
    const ElfW(Rela)* plt = nullptr;
    size_t pltSize = 0;
    for (; dyn->d_tag != DT_NULL; ++dyn) {
        if (dyn->d_tag == DT_STRTAB)   strtab = reinterpret_cast<const char*>(base + dyn->d_un.d_ptr);
        if (dyn->d_tag == DT_SYMTAB)   symtab = reinterpret_cast<const ElfW(Sym)*>(base + dyn->d_un.d_ptr);
        if (dyn->d_tag == DT_JMPREL)   plt = reinterpret_cast<const ElfW(Rela)*>(base + dyn->d_un.d_ptr);
        if (dyn->d_tag == DT_PLTRELSZ) pltSize = dyn->d_un.d_val;
    }
    if (!strtab || !symtab || !plt) return 0;

    const uintptr_t page = static_cast<uintptr_t>(sysconf(_SC_PAGESIZE));
    for (size_t i = 0; i < pltSize / sizeof(ElfW(Rela)); ++i) {
        const char* name = strtab + symtab[ELF64_R_SYM(plt[i].r_info)].st_name;
        void** slot = reinterpret_cast<void**>(base + plt[i].r_offset);
        const uintptr_t at = reinterpret_cast<uintptr_t>(slot);
        const bool ro = at >= (relroStart & ~(page - 1)) && at < ((relroEnd + page - 1) & ~(page - 1));

        if (std::strcmp(name, "eglSwapBuffers") == 0) {
            PatchGotSlot(slot, reinterpret_cast<void*>(&hooked_eglSwapBuffers), nullptr, page, ro);
            g_swapHooked = true;
        } else if (std::strcmp(name, kShotReleasedSym) == 0) {
            PatchGotSlot(slot, reinterpret_cast<void*>(&hooked_JumpshotFeedback_ShotReleased),
                         reinterpret_cast<void**>(&g_origShotReleased), page, ro);
        } else if (std::strcmp(name, kFreeThrowReleaseSym) == 0) {
            PatchGotSlot(slot, reinterpret_cast<void*>(&hooked_FreeThrowRelease),
                         reinterpret_cast<void**>(&g_origFreeThrowRelease), page, ro);
        } else if (std::strcmp(name, kShotIndicatorSym) == 0) {
            PatchGotSlot(slot, reinterpret_cast<void*>(&hooked_ShotIndicator),
                         reinterpret_cast<void**>(&g_origShotIndicator), page, ro);
        }
    }
    return 0;
}

static bool AllHooked() {
    return g_swapHooked && g_origShotReleased && g_origFreeThrowRelease && g_origShotIndicator &&
           g_fnGetShotTiming && g_fnIsCtrlLocal && g_fnContestingDefender && g_fnScoringAnimType &&
           g_fnIsLayupAnim && g_fnIsDunkAnim && g_fnFreeThrowIsAi;
}

static void* HookThread(void*) {
    Dl_info me{};
    if (!dladdr(reinterpret_cast<void*>(&HookThread), &me)) return nullptr;
    // A few extra passes after success catch libraries that load just behind the game's.
    for (int i = 0, extra = 10; i < 120 && extra > 0; ++i) {
        if (AllHooked()) --extra;
        dl_iterate_phdr(PatchLibrary, me.dli_fbase);
        sleep(1);
    }
    return nullptr;
}

__attribute__((constructor))
static void libshot_init() {
    LOGI("libshot loaded");
    pthread_t t;
    if (pthread_create(&t, nullptr, HookThread, nullptr) == 0) pthread_detach(t);
}