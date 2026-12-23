# libshot 1×3 Shot Feedback Starter Project

This starter project builds a clean `arm64-v8a/libshot.so` overlay featuring the **1×3 horizontal shot feedback HUD**:

- **TIMING** (`EXCELLENT`, `SLIGHTLY LATE`, `LATE`, etc.) — bright green / amber / red border
- **COVERAGE** (`WIDE OPEN`, `OPEN`, `% CONTESTED`) — bright green / amber / red border
- **DISTANCE** (`26'2"`) — subtle purple/gray border

## How to build `libshot.so` (free, works on your phone!)

1. **Create a GitHub repo**
   - Sign in at [github.com](https://github.com), tap **New repository**, name it `libshot`, and create it.
2. **Upload these files**
   - Upload `main.cpp`, `shot_feedback.h`, `CMakeLists.txt`, and `.github/workflows/build.yml` (keep the `.github/workflows/` folder path intact!).
   - *Tip:* Dear ImGui is downloaded automatically by GitHub during the build—you don't need to upload it manually.
3. **Run the build**
   - Go to the **Actions** tab → select **Build libshot.so (arm64-v8a)** → tap **Run workflow** (or just wait after uploading).
   - Once it shows a green checkmark, open the run and download **`libshot-arm64-v8a`** to get your compiled `libshot.so`.
4. **Custom font (optional)**
   - Download any bold condensed `.ttf` font (like **Rajdhani Bold**, **Barlow Condensed Bold**, or **Oswald Bold**).
   - Rename it to `hud_font.ttf` and put it in your phone's **`Download`** folder (`/sdcard/Download/hud_font.ttf`).
   - `main.cpp` automatically loads it if found (and falls back to the default font if missing).

## Important note before installing in NBA 2K20

This starter builds the **visual overlay** and shows a one-time demo preview (`EXCELLENT | WIDE OPEN | 26'2"`). To make it react to **live shots** inside NBA 2K20, you need to wire two things into `main.cpp`:
1. An ARM64 inline hook (e.g. **ShadowHook** or **Dobby**) pointing `eglSwapBuffers` to `hooked_eglSwapBuffers`.
2. Your NBA 2K20 APK version's shot-release hook/offsets calling `ShotFeedback_Show1x3(timing, coverage, distance, timingTier, coverageTier)`.
