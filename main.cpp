#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>

#include "imgui.h"
#include "backends/imgui_impl_opengl3.h"
#include "hud_font_data.h"
#include "shot_feedback.h"

#define LOG_TAG "libshot"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

// Original eglSwapBuffers pointer
using eglSwapBuffers_t = EGLBoolean (*)(EGLDisplay, EGLSurface);
static eglSwapBuffers_t g_origSwapBuffers = nullptr;
static bool g_imguiInitialized = false;
static bool g_demoShown = false;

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

// Exported C hook target (call this from your eglSwapBuffers hook/trampoline,
// or hook eglSwapBuffers directly via Dobby / ShadowHook / Substrate).
extern "C" EGLBoolean hooked_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    if (!g_origSwapBuffers) {
        g_origSwapBuffers = reinterpret_cast<eglSwapBuffers_t>(dlsym(RTLD_NEXT, "eglSwapBuffers"));
    }

    EGLint w = 0, h = 0;
    eglQuerySurface(dpy, surface, EGL_WIDTH, &w);
    eglQuerySurface(dpy, surface, EGL_HEIGHT, &h);

    if (w > 0 && h > 0) {
        if (!g_imguiInitialized) {
            InitImGui(w, h);
        }

        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(w), static_cast<float>(h));

        // Demo preview once on startup so you can verify the 1x3 HUD design immediately.
        // Remove or guard this once you wire up live shot data from your game hook.
        if (!g_demoShown) {
            g_demoShown = true;
            ShotFeedback_Show1x3("EXCELLENT", "WIDE OPEN", "26'2\"", 0, 0);
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui::NewFrame();

        // Draw the 1x3 horizontal shot feedback HUD
        ShotFeedback_Draw();

        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }

    return g_origSwapBuffers ? g_origSwapBuffers(dpy, surface) : EGL_TRUE;
}

// Standard entry point when loaded into the game process.
// Add your ARM64 inline hook (e.g. DobbyHook / ShadowHook) on eglSwapBuffers
// and on the NBA 2K20 shot-release function here to feed live data into
// ShotFeedback_Show1x3(timing, coverage, distance, timingTier, coverageTier).
__attribute__((constructor))
static void libshot_init() {
    LOGI("libshot loaded");
}