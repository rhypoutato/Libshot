#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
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
static const char* kSetShotTimingSym =
    "_Z24PlayerData_SetShotTimingP10PLAYERDATA15SIG_SHOT_TIMING";
static const char* kSetShotContestedSym =
    "_Z27PlayerData_SetShotContestedP10PLAYERDATA18SIG_SHOT_CONTESTED";
static const char* kSetShotReleaseSym =
    "_Z25PlayerData_SetShotReleaseP10PLAYERDATA16SIG_SHOT_RELEASE";

using ShotReleased_t     = void (*)(const void* actor, float shotPct, float distCm, int timing, uint32_t crc);
using SetShotTiming_t    = void (*)(void* playerData, int timingEnum);
using SetShotContested_t = void (*)(void* playerData, int contestEnum);
using SetShotRelease_t   = void (*)(void* playerData, int releaseEnum);

static ShotReleased_t     g_origShotReleased     = nullptr;
static SetShotTiming_t    g_origSetShotTiming    = nullptr;
static SetShotContested_t g_origSetShotContested = nullptr;
static SetShotRelease_t   g_origSetShotRelease   = nullptr;

// Toggle true if you ever want to see raw diagnostic counters on screen
static constexpr bool kShowDebugText = false;

static bool g_imguiInitialized = false;

// Latest real game enums captured from PlayerData_SetShot* hooks
static volatile int    g_lastTimingEnum   = -1;
static volatile int    g_lastContestEnum  = -1;
static volatile int    g_lastReleaseEnum  = -1;
static volatile double g_lastTimingTime   = -10.0;
static volatile double g_lastContestTime  = -10.0;

// Pending shot data written by game thread, consumed safely on render thread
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
        default: labelOut = "EXCELLENT";      tierOut = 0; break;
    }
}

// Coverage labels (4-tier):
//   Green  (0): WIDE OPEN, OPEN
//   Yellow (1): CONTESTED
//   Red    (2): HEAVILY CONTESTED
static void MapCoverageFromEnum(int contestEnum, const char*& labelOut, int& tierOut) {
    switch (contestEnum) {
        case 0:  labelOut = "WIDE OPEN";         tierOut = 0; break;
        case 1:  labelOut = "OPEN";              tierOut = 0; break;
        case 2:  labelOut = "CONTESTED";         tierOut = 1; break;
        case 3:  labelOut = "HEAVILY CONTESTED"; tierOut = 2; break;
        default: labelOut = "WIDE OPEN";         tierOut = 0; break;
    }
}

// Distance-compensated fallback using the game's grade table slope when no contest enum fired
// (so a wide-open half-court heave isn't falsely labeled heavily contested).
static void MapCoverageFromShotPctAndDist(float shotPct, float distCm, const char*& labelOut, int& tierOut) {
    float distFt = distCm / 30.48f;
    // Normalize relative to distance: expected wide-open probability drops as distance rises
    float openRef = 0.55f - (distFt - 10.0f) * 0.011f;
    if (openRef < 0.16f) openRef = 0.16f;
    if (openRef > 0.60f) openRef = 0.60f;
    float ratio = (openRef > 0.01f) ? (shotPct / openRef) : 1.0f;

    if (ratio >= 0.85f) {
        labelOut = "WIDE OPEN";
        tierOut  = 0;
    } else if (ratio >= 0.65f) {
        labelOut = "OPEN";
        tierOut  = 0;
    } else if (ratio >= 0.42f) {
        labelOut = "CONTESTED";
        tierOut  = 1;
    } else {
        labelOut = "HEAVILY CONTESTED";
        tierOut  = 2;
    }
}

static void FormatDistanceFeetInches(float distCm, char* buf, size_t bufSize) {
    if (distCm < 0.0f) distCm = 0.0f;
    int totalInches = static_cast<int>(distCm / 2.54f + 0.5f);
    int feet        = totalInches / 12;
    int inches      = totalInches % 12;
    std::snprintf(buf, bufSize, "%d'%d\"", feet, inches);
}

static void hooked_SetShotTiming(void* playerData, int timingEnum) {
    g_lastTimingEnum = timingEnum;
    LOGI("SetShotTiming: %d", timingEnum);
    if (g_origSetShotTiming) g_origSetShotTiming(playerData, timingEnum);
}

static void hooked_SetShotContested(void* playerData, int contestEnum) {
    g_lastContestEnum = contestEnum;
    LOGI("SetShotContested: %d", contestEnum);
    if (g_origSetShotContested) g_origSetShotContested(playerData, contestEnum);
}

static void hooked_SetShotRelease(void* playerData, int releaseEnum) {
    g_lastReleaseEnum = releaseEnum;
    LOGI("SetShotRelease: %d", releaseEnum);
    if (g_origSetShotRelease) g_origSetShotRelease(playerData, releaseEnum);
}

static void hooked_JumpshotFeedback_ShotReleased(
    const void* actor, float shotPct, float distCm, int timing, uint32_t crc
) {
    const char* timingLabel   = nullptr;
    const char* coverageLabel = nullptr;
    int timingTier   = 0;
    int coverageTier = 0;

    // Prefer non-zero timing from ShotReleased; fallback to PlayerData_SetShotTiming enum
    int effectiveTiming = (timing != 0) ? timing : g_lastTimingEnum;
    if (effectiveTiming > 0) {
        MapTiming(effectiveTiming, timingLabel, timingTier);
    } else if (g_lastReleaseEnum > 0) {
        MapTiming(g_lastReleaseEnum, timingLabel, timingTier);
    } else {
        timingLabel = "RELEASE";
        timingTier  = 0;
    }

    // Prefer PlayerData_SetShotContested enum if captured; otherwise distance-compensated ratio
    if (g_lastContestEnum >= 0) {
        MapCoverageFromEnum(g_lastContestEnum, coverageLabel, coverageTier);
    } else {
        MapCoverageFromShotPctAndDist(shotPct, distCm, coverageLabel, coverageTier);
    }

    char distBuf[24];
    FormatDistanceFeetInches(distCm, distBuf, sizeof(distBuf));

    LOGI("ShotReleased: t=%d (lastT=%d lastR=%d) pct=%.3f dist=%.1fcm (%s) lastC=%d crc=0x%08x",
         timing, g_lastTimingEnum, g_lastReleaseEnum, shotPct, distCm, distBuf, g_lastContestEnum, crc);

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
    EGLint w = 0, h = 0;
    eglQuerySurface(dpy, surface, EGL_WIDTH, &w);
    eglQuerySurface(dpy, surface, EGL_HEIGHT, &h);

    if (w > 0 && h > 0) {
        if (!g_imguiInitialized) InitImGui(w, h);

        ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(w), static_cast<float>(h));
        ImGui_ImplOpenGL3_NewFrame();
        ImGui::NewFrame();

        PendingShot shotCopy{};
        bool showLive = false;
        pthread_mutex_lock(&g_pendingMutex);
        if (g_hasPendingShot) {
            shotCopy = g_pendingShot;
            g_hasPendingShot = false;
            showLive = true;
        }
        pthread_mutex_unlock(&g_pendingMutex);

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

        if (kShowDebugText) {
            ImDrawList* dl = ImGui::GetForegroundDrawList();
            char buf[128];
            std::snprintf(buf, sizeof(buf), "T:%d R:%d C:%d", g_lastTimingEnum, g_lastReleaseEnum, g_lastContestEnum);
            dl->AddText(ImGui::GetFont(), 16.0f, ImVec2(14, 14), IM_COL32(0, 255, 160, 255), buf);
        }

        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }

    return eglSwapBuffers(dpy, surface);
}

static bool PatchGotSlot(void** slot, void* newFn, void** origOut, uintptr_t page) {
    if (*slot == newFn) return false;
    void* start = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(slot) & ~(page - 1));
    if (mprotect(start, page, PROT_READ | PROT_WRITE) != 0) return false;
    if (origOut && *origOut == nullptr) {
        *origOut = *slot;
    }
    __atomic_store_n(slot, newFn, __ATOMIC_SEQ_CST);
    return true;
}

static int PatchLibrary(dl_phdr_info* info, size_t, void* self) {
    const ElfW(Addr) base = info->dlpi_addr;
    if (reinterpret_cast<void*>(base) == self || !info->dlpi_name ||
        std::strncmp(info->dlpi_name, "/data/", 6) != 0) return 0;

    const ElfW(Dyn)* dyn = nullptr;
    for (int i = 0; i < info->dlpi_phnum; ++i)
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC)
            dyn = reinterpret_cast<const ElfW(Dyn)*>(base + info->dlpi_phdr[i].p_vaddr);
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

        if (std::strcmp(name, "eglSwapBuffers") == 0) {
            PatchGotSlot(slot, reinterpret_cast<void*>(&hooked_eglSwapBuffers), nullptr, page);
        } else if (std::strcmp(name, kShotReleasedSym) == 0) {
            PatchGotSlot(slot, reinterpret_cast<void*>(&hooked_JumpshotFeedback_ShotReleased),
                         reinterpret_cast<void**>(&g_origShotReleased), page);
        } else if (std::strcmp(name, kSetShotTimingSym) == 0) {
            PatchGotSlot(slot, reinterpret_cast<void*>(&hooked_SetShotTiming),
                         reinterpret_cast<void**>(&g_origSetShotTiming), page);
        } else if (std::strcmp(name, kSetShotContestedSym) == 0) {
            PatchGotSlot(slot, reinterpret_cast<void*>(&hooked_SetShotContested),
                         reinterpret_cast<void**>(&g_origSetShotContested), page);
        } else if (std::strcmp(name, kSetShotReleaseSym) == 0) {
            PatchGotSlot(slot, reinterpret_cast<void*>(&hooked_SetShotRelease),
                         reinterpret_cast<void**>(&g_origSetShotRelease), page);
        }
    }
    return 0;
}

static void* HookThread(void*) {
    Dl_info me{};
    if (!dladdr(reinterpret_cast<void*>(&HookThread), &me)) return nullptr;
    for (int i = 0; i < 120; ++i) {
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