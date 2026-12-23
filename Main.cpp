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

// Exact mangled symbol name from libnba2k20_clean_opt.so
static const char* kShotReleasedSym =
    "_Z29JumpshotFeedback_ShotReleasedPK8AI_ACTORff23MVS_SHOT_RELEASE_TIMING10string_crc";

using ShotReleased_t = void (*)(const void* actor, float shotPct, float distCm, int timing, uint32_t crc);
static ShotReleased_t g_origShotReleased = nullptr;

static bool g_imguiInitialized = false;
static bool g_startupPreviewShown = false;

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

// Maps MVS_SHOT_RELEASE_TIMING (1..5) to label + border tier (0=green, 1=amber, 2=red).
// Note: check logcat ("shot: ...") on your first test shot if ordering differs in your APK.
static void MapTiming(int timing, const char*& labelOut, int& tierOut) {
    switch (timing) {
        case 1:  labelOut = "VERY EARLY";     tierOut = 2; break;
        case 2:  labelOut = "SLIGHTLY EARLY"; tierOut = 1; break;
        case 3:  labelOut = "EXCELLENT";      tierOut = 0; break;
        case 4:  labelOut = "SLIGHTLY LATE";  tierOut = 1; break;
        case 5:  labelOut = "VERY LATE";      tierOut = 2; break;
        case 6:  labelOut = "LATE";           tierOut = 2; break;
        default: labelOut = "RELEASE";        tierOut = 1; break;
    }
}

// Estimates coverage label + border tier from shot make probability (s0) & distance (cm).
// Derived from game constants: norm_add = -182.88 cm (-6 ft), norm_div = 487.68 cm (16 ft).
static void MapCoverage(float shotPct, const char*& labelOut, int& tierOut) {
    if (shotPct >= 0.55f) {
        labelOut = "WIDE OPEN";
        tierOut  = 0;
    } else if (shotPct >= 0.40f) {
        labelOut = "OPEN";
        tierOut  = 0;
    } else if (shotPct >= 0.28f) {
        labelOut = "CONTESTED";
        tierOut  = 1;
    } else {
        labelOut = "SMOTHERED";
        tierOut  = 2;
    }
}

// Converts game world distance (centimeters) into basketball feet'inches" (e.g. 26'2").
static void FormatDistanceFeetInches(float distCm, char* buf, size_t bufSize) {
    if (distCm < 0.0f) distCm = 0.0f;
    int totalInches = static_cast<int>(distCm / 2.54f + 0.5f);
    int feet        = totalInches / 12;
    int inches      = totalInches % 12;
    std::snprintf(buf, bufSize, "%d'%d\"", feet, inches);
}

// Hooked JumpshotFeedback_ShotReleased (called by game via PLT/GOT on shot release)
static void hooked_JumpshotFeedback_ShotReleased(
    const void* actor, float shotPct, float distCm, int timing, uint32_t crc
) {
    // Only queue real shots (game skips timing == 0)
    if (timing != 0) {
        const char* timingLabel   = nullptr;
        const char* coverageLabel = nullptr;
        int timingTier   = 1;
        int coverageTier = 0;

        MapTiming(timing, timingLabel, timingTier);
        MapCoverage(shotPct, coverageLabel, coverageTier);

        char distBuf[24];
        FormatDistanceFeetInches(distCm, distBuf, sizeof(distBuf));

        LOGI("shot: timing=%d (%s) pct=%.3f (%s) dist=%.1fcm (%s) crc=0x%08x",
             timing, timingLabel, shotPct, coverageLabel, distCm, distBuf, crc);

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

    // Load embedded ChakraPetch-Bold.ttf directly from memory (no external file needed)
    ImFontConfig fontCfg;
    fontCfg.FontDataOwnedByAtlas = false; // static const array must not be freed by ImGui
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
        LOGI("Loaded embedded ChakraPetch-Bold font");
    } else {
        io.Fonts->AddFontDefault();
        LOGI("Fallback to default ImGui font");
    }

    ImGui::StyleColorsDark();
    ImGui_ImplOpenGL3_Init("#version 300 es");

    g_imguiInitialized = true;
    LOGI("ImGui initialized (%dx%d)", width, height);
}

// Replaces the game's eglSwapBuffers. Our own import is never patched, so the call at the end is the real one.
static EGLBoolean hooked_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    EGLint w = 0, h = 0;
    eglQuerySurface(dpy, surface, EGL_WIDTH, &w);
    eglQuerySurface(dpy, surface, EGL_HEIGHT, &h);

    if (w > 0 && h > 0) {
        if (!g_imguiInitialized) InitImGui(w, h);

        ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(w), static_cast<float>(h));
        ImGui_ImplOpenGL3_NewFrame();
        ImGui::NewFrame();

        // One-time startup preview (no longer repeats every 6s)
        if (!g_startupPreviewShown) {
            g_startupPreviewShown = true;
            ShotFeedback_Show1x3("EXCELLENT", "WIDE OPEN", "26'2\"", 0, 0);
        }

        // Consume any live shot captured by hooked_JumpshotFeedback_ShotReleased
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
        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }

    return eglSwapBuffers(dpy, surface);
}

// Helper to patch one GOT/PLT slot safely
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

// Point eglSwapBuffers and JumpshotFeedback_ShotReleased imports of app libraries at our hooks.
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
            if (PatchGotSlot(slot, reinterpret_cast<void*>(&hooked_eglSwapBuffers), nullptr, page)) {
                LOGI("hooked eglSwapBuffers in %s", info->dlpi_name);
            }
        } else if (std::strcmp(name, kShotReleasedSym) == 0) {
            if (PatchGotSlot(slot,
                             reinterpret_cast<void*>(&hooked_JumpshotFeedback_ShotReleased),
                             reinterpret_cast<void**>(&g_origShotReleased),
                             page)) {
                LOGI("hooked JumpshotFeedback_ShotReleased in %s", info->dlpi_name);
            }
        }
    }
    return 0;
}

// The game's libraries may load after ours, so keep scanning for two minutes.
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