#pragma once

#include "imgui.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <string>

// ABI-compatible with the original libshot(3).so ShotFeedbackState (128 bytes)
struct ShotFeedbackState {
    char   result[48];  // e.g. "EXCELLENT RELEASE" or "EXCELLENT"
    char   detail[64];  // e.g. "WIDE OPEN  |  26'2\"" or "CONTESTED / MEDIUM  |  26 FT"
    bool   good;        // true = green highlight
    double start;       // ImGui::GetTime() when triggered
};

inline ShotFeedbackState g_shot{};

// Optional extended state for direct 1x3 calls (does not affect g_shot layout)
struct ShotFeedbackExt {
    char timing[32];
    char coverage[32];
    char distance[24];
    int  timingTier;    // 0 = green (excellent/perfect), 1 = yellow (slight), 2 = red (early/late/poor)
    int  coverageTier;  // 0 = green (wide open/open),      1 = yellow (light),  2 = red (heavy/smothered)
    bool useExt;
};

inline ShotFeedbackExt g_shotExt{};

// Original signature kept intact for drop-in compatibility with main.cpp
inline void ShotFeedback_Show(const char* result, const char* detail, bool good) {
    if (result) {
        std::strncpy(g_shot.result, result, sizeof(g_shot.result) - 1);
        g_shot.result[sizeof(g_shot.result) - 1] = '\0';
    } else {
        g_shot.result[0] = '\0';
    }

    if (detail) {
        std::strncpy(g_shot.detail, detail, sizeof(g_shot.detail) - 1);
        g_shot.detail[sizeof(g_shot.detail) - 1] = '\0';
    } else {
        g_shot.detail[0] = '\0';
    }

    g_shot.good      = good;
    g_shot.start     = ImGui::GetTime();
    g_shotExt.useExt = false;
}

// Optional helper if you want to feed TIMING, COVERAGE, and DISTANCE directly
inline void ShotFeedback_Show1x3(
    const char* timing,
    const char* coverage,
    const char* distance,
    int timingTier   = 0,
    int coverageTier = 0
) {
    std::strncpy(g_shotExt.timing,   timing   ? timing   : "", sizeof(g_shotExt.timing)   - 1);
    std::strncpy(g_shotExt.coverage, coverage ? coverage : "", sizeof(g_shotExt.coverage) - 1);
    std::strncpy(g_shotExt.distance, distance ? distance : "", sizeof(g_shotExt.distance) - 1);
    g_shotExt.timing[sizeof(g_shotExt.timing) - 1]     = '\0';
    g_shotExt.coverage[sizeof(g_shotExt.coverage) - 1] = '\0';
    g_shotExt.distance[sizeof(g_shotExt.distance) - 1] = '\0';
    g_shotExt.timingTier   = timingTier;
    g_shotExt.coverageTier = coverageTier;
    g_shotExt.useExt       = true;

    g_shot.good  = (timingTier == 0);
    g_shot.start = ImGui::GetTime();
}

namespace shot_ui_detail {

inline std::string TrimUpper(const std::string& in) {
    size_t a = 0;
    while (a < in.size() && std::isspace(static_cast<unsigned char>(in[a]))) a++;
    size_t b = in.size();
    while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) b--;
    std::string out = in.substr(a, b - a);
    for (char& ch : out) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return out;
}

inline ImU32 WithAlpha(ImU32 rgb, float alpha) {
    int a = static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
    return (rgb & 0x00FFFFFFu) | (static_cast<ImU32>(a) << 24);
}

inline ImU32 TierBorderColor(int tier, float alpha) {
    // Emerald green / amber / red border palette matching the 1x3 reference
    switch (tier) {
        case 0:  return WithAlpha(IM_COL32(0, 230, 118, 255), alpha);  // #00E676 Emerald Green
        case 1:  return WithAlpha(IM_COL32(250, 215, 60, 255), alpha); // #FAD73C Amber Yellow
        default: return WithAlpha(IM_COL32(235, 64, 64, 255), alpha);  // #EB4040 Crimson Red
    }
}

inline int InferTimingTier(const std::string& text, bool fallbackGood) {
    if (text.find("EXCELLENT") != std::string::npos ||
        text.find("PERFECT") != std::string::npos ||
        text.find("GOOD") != std::string::npos)
        return 0;
    if (text.find("SLIGHTLY") != std::string::npos ||
        text.find("AVERAGE") != std::string::npos)
        return 1;
    if (text.find("EARLY") != std::string::npos ||
        text.find("LATE") != std::string::npos ||
        text.find("POOR") != std::string::npos)
        return 2;
    return fallbackGood ? 0 : 1;
}

inline int InferCoverageTier(const std::string& text) {
    if (text.find("WIDE OPEN") != std::string::npos || text.find("OPEN") != std::string::npos)
        return 0;
    if (text.find("LIGHT") != std::string::npos || text.find("LOW") != std::string::npos)
        return 1;
    return 2;
}

inline void ParseFromLegacy(std::string& timingOut, std::string& coverageOut, std::string& distanceOut,
                            int& timingTierOut, int& coverageTierOut) {
    std::string rawResult = TrimUpper(g_shot.result);
    const std::string suffix = " RELEASE";
    if (rawResult.size() > suffix.size() &&
        rawResult.compare(rawResult.size() - suffix.size(), suffix.size(), suffix) == 0) {
        rawResult.erase(rawResult.size() - suffix.size());
    }
    timingOut = rawResult.empty() ? "EXCELLENT" : rawResult;

    std::string rawDetail = g_shot.detail;
    size_t pipe = rawDetail.find('|');
    if (pipe != std::string::npos) {
        coverageOut = TrimUpper(rawDetail.substr(0, pipe));
        distanceOut = TrimUpper(rawDetail.substr(pipe + 1));
    } else {
        coverageOut = TrimUpper(rawDetail);
        distanceOut = "--";
    }

    if (coverageOut.empty()) coverageOut = "WIDE OPEN";
    if (distanceOut.empty()) distanceOut = "--";

    timingTierOut   = InferTimingTier(timingOut, g_shot.good);
    coverageTierOut = InferCoverageTier(coverageOut);
}

inline void DrawCenteredText(ImDrawList* dl, ImFont* font, float fontSize,
                             const ImVec2& bMin, const ImVec2& bMax, float yCenter,
                             const char* text, ImU32 color) {
    ImVec2 sz = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text);
    float x = bMin.x + ((bMax.x - bMin.x) - sz.x) * 0.5f;
    float y = yCenter - sz.y * 0.5f;
    float a = ((color >> 24) & 0xFF) / 255.0f;
    dl->AddText(font, fontSize, ImVec2(x + 1.0f, y + 1.0f), WithAlpha(IM_COL32(0, 0, 0, 255), a * 0.7f), text);
    dl->AddText(font, fontSize, ImVec2(x, y), color, text);
}

} // namespace shot_ui_detail

// Drop-in replacement rendering the sleek 1x3 horizontal top-center strip:
//   [   TIMING   ] [   COVERAGE   ] [   DISTANCE   ]
//   [ EXCELLENT  ] [  WIDE OPEN   ] [    26'2"     ]
inline void ShotFeedback_Draw() {
    if (g_shot.start <= 0.0) return;

    const double elapsed  = ImGui::GetTime() - g_shot.start;
    const double holdTime = 2.6;
    const double fadeIn   = 0.12;
    const double fadeOut  = 0.35;
    const double total    = fadeIn + holdTime + fadeOut;

    if (elapsed < 0.0 || elapsed > total) return;

    float alpha = 1.0f;
    if (elapsed < fadeIn) {
        alpha = static_cast<float>(elapsed / fadeIn);
    } else if (elapsed > fadeIn + holdTime) {
        alpha = static_cast<float>(1.0 - (elapsed - fadeIn - holdTime) / fadeOut);
    }
    alpha = std::clamp(alpha, 0.0f, 1.0f);

    std::string timing, coverage, distance;
    int timingTier = 0, coverageTier = 0;

    if (g_shotExt.useExt) {
        timing       = g_shotExt.timing;
        coverage     = g_shotExt.coverage;
        distance     = g_shotExt.distance;
        timingTier   = g_shotExt.timingTier;
        coverageTier = g_shotExt.coverageTier;
    } else {
        shot_ui_detail::ParseFromLegacy(timing, coverage, distance, timingTier, coverageTier);
    }

    ImGuiIO& io    = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font   = ImGui::GetFont();

    const float sw    = io.DisplaySize.x;
    const float sh    = io.DisplaySize.y;
    const float scale = std::clamp(sh / 720.0f, 0.75f, 2.2f);

    const float boxW   = 170.0f * scale;
    const float boxH   = 44.0f * scale;
    const float gap    = 6.0f * scale;
    const float totalW = boxW * 3.0f + gap * 2.0f;

    const float startX = (sw - totalW) * 0.5f;
    const float startY = sh * 0.032f;

    const float labelSize = 11.5f * scale;
    const float valueSize = 15.5f * scale;
    const float borderTh  = std::max(1.5f, 2.0f * scale);
    const float rounding  = 2.0f * scale;

    struct Card {
        const char* label;
        const char* value;
        ImU32       border;
    };

    const ImU32 distanceBorder = shot_ui_detail::WithAlpha(IM_COL32(138, 118, 158, 255), alpha); // muted purple/gray

    const Card cards[3] = {
        { "TIMING",   timing.c_str(),   shot_ui_detail::TierBorderColor(timingTier, alpha) },
        { "COVERAGE", coverage.c_str(), shot_ui_detail::TierBorderColor(coverageTier, alpha) },
        { "DISTANCE", distance.c_str(), distanceBorder },
    };

    const ImU32 bgCol    = shot_ui_detail::WithAlpha(IM_COL32(16, 20, 24, 255), alpha * 0.88f);
    const ImU32 topTint  = shot_ui_detail::WithAlpha(IM_COL32(255, 255, 255, 255), alpha * 0.06f);
    const ImU32 labelCol = shot_ui_detail::WithAlpha(IM_COL32(205, 212, 220, 255), alpha * 0.92f);
    const ImU32 valueCol = shot_ui_detail::WithAlpha(IM_COL32(255, 255, 255, 255), alpha);
    const ImU32 glowCol  = shot_ui_detail::WithAlpha(IM_COL32(0, 0, 0, 255), alpha * 0.45f);

    for (int i = 0; i < 3; ++i) {
        const float x0 = startX + i * (boxW + gap);
        const ImVec2 bMin(x0, startY);
        const ImVec2 bMax(x0 + boxW, startY + boxH);

        // Subtle drop shadow
        dl->AddRectFilled(
            ImVec2(bMin.x - 1.5f * scale, bMin.y - 1.0f * scale),
            ImVec2(bMax.x + 1.5f * scale, bMax.y + 2.5f * scale),
            glowCol,
            rounding + 1.0f * scale
        );

        // Dark translucent body + subtle top sheen
        dl->AddRectFilled(bMin, bMax, bgCol, rounding);
        dl->AddRectFilled(bMin, ImVec2(bMax.x, bMin.y + boxH * 0.42f), topTint, rounding);

        // Crisp colored border
        dl->AddRect(bMin, bMax, cards[i].border, rounding, 0, borderTh);

        // Outer soft glow
        ImU32 softGlow = (cards[i].border & 0x00FFFFFFu) | (static_cast<ImU32>(alpha * 55.0f) << 24);
        dl->AddRect(
            ImVec2(bMin.x - 1.0f * scale, bMin.y - 1.0f * scale),
            ImVec2(bMax.x + 1.0f * scale, bMax.y + 1.0f * scale),
            softGlow,
            rounding + 1.0f * scale,
            0,
            1.2f * scale
        );

        // Centered header label & value
        shot_ui_detail::DrawCenteredText(dl, font, labelSize, bMin, bMax, bMin.y + boxH * 0.30f, cards[i].label, labelCol);
        shot_ui_detail::DrawCenteredText(dl, font, valueSize, bMin, bMax, bMin.y + boxH * 0.69f, cards[i].value, valueCol);
    }
}
