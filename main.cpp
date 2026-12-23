#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <dlfcn.h>
#include <link.h>
#include <sys/mman.h>
#include <cstdint>
#include <cstring>
#include <pthread.h>
#include <unistd.h>

#include "imgui.h"
#include "backends/imgui_impl_opengl3.h"
#include "hud_font_data.h"
#include "shot_feedback.h"

#define LOG_TAG "libshot"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

static bool g_imguiInitialized = false;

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

        // Demo: repeats every 6 s so you can see it past the loading screens.
        // Must run after NewFrame, because a start time of 0 is treated as "nothing to show".
        if (g_shot.start <= 0.0 || ImGui::GetTime() - g_shot.start > 6.0)
            ShotFeedback_Show1x3("EXCELLENT", "WIDE OPEN", "26'2\"", 0, 0);

        ShotFeedback_Draw();
        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }

    return eglSwapBuffers(dpy, surface);
}

// Point the eglSwapBuffers import of one app library at our function.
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
        if (std::strcmp(name, "eglSwapBuffers") != 0) continue;
        void** slot = reinterpret_cast<void**>(base + plt[i].r_offset);
        void* hook = reinterpret_cast<void*>(&hooked_eglSwapBuffers);
        if (*slot == hook) continue;
        void* start = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(slot) & ~(page - 1));
        if (mprotect(start, page, PROT_READ | PROT_WRITE) != 0) continue;
        __atomic_store_n(slot, hook, __ATOMIC_SEQ_CST);
        LOGI("hooked eglSwapBuffers in %s", info->dlpi_name);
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
