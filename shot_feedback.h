#pragma once

#include "imgui.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

// ABI-compatible with the original libshot(3).so ShotFeedbackState (128 bytes)
struct ShotFeedbackState {
    char   result[48];
    char   detail[64];
    bool   good;
    double start;
};

inline ShotFeedbackState g_shot{};

struct ShotFeedbackExt {
    char timing[32];
    char coverage[32];
    char distance[24];
    int  timingTier;    // 0 = green, 1 = yellow, 2 = red
    int  coverageTier;  // 0 = green, 1 = yellow, 2 = red
    bool useExt;
};

inline ShotFeedbackExt g_shotExt{};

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

inline float EaseOutCubic(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    float u = 1.0f - t;
    return 1.0f - u * u * u;
}

inline float EaseInCubic(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * t;
}

inline ImU32 WithAlpha(ImU32 rgb, float alpha) {
    int a = static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
    return (rgb & 0x00FFFFFFu) | (static_cast<ImU32>(a) << 24);
}

inline ImU32 TierBorderColor(int tier, float alpha) {
    switch (tier) {
        case 0:  return WithAlpha(IM_COL32(0, 230, 118, 255), alpha);  // #00E676 Emerald Green
        case 1:  return WithAlpha(IM_COL32(250, 215, 60, 255), alpha); // #FAD73C Amber Yellow
        case 3:  return WithAlpha(IM_COL32(138, 118, 158, 255), alpha); // gray: nothing to grade
        default: return WithAlpha(IM_COL32(235, 64, 64, 255), alpha);  // #EB4040 Crimson Red
    }
}

// Value text: white pulled 35% toward the card's border color.
inline ImU32 Tint(ImU32 c, float alpha) {
    auto mix = [c](int shift) { return (255u * 65 + ((c >> shift) & 0xFFu) * 35) / 100; };
    return WithAlpha(mix(0) | (mix(8) << 8) | (mix(16) << 16), alpha);
}

inline int InferTimingTier(const std::string& text, bool fallbackGood) {
    if (text.find("EXCELLENT") != std::string::npos || text.find("PERFECT") != std::string::npos)
        return 0;
    if (text.find("VERY EARLY") != std::string::npos || text.find("VERY LATE") != std::string::npos)
        return 2;
    if (text.find("EARLY") != std::string::npos || text.find("LATE") != std::string::npos)
        return 1;
    return fallbackGood ? 0 : 1;
}

inline int InferCoverageTier(const std::string& text) {
    if (text.find("OPEN") != std::string::npos) return 0;
    if (text.find("HEAVILY") != std::string::npos || text.find("SMOTHERED") != std::string::npos) return 2;
    return 1;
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
    // Auto-shrink slightly if a long label like "HEAVILY CONTESTED" is wider than the card
    const float maxW = (bMax.x - bMin.x) - 12.0f;
    float useSize = fontSize;
    ImVec2 sz = font->CalcTextSizeA(useSize, FLT_MAX, 0.0f, text);
    if (sz.x > maxW && maxW > 10.0f) {
        useSize *= (maxW / sz.x);
        sz = font->CalcTextSizeA(useSize, FLT_MAX, 0.0f, text);
    }

    float x = bMin.x + ((bMax.x - bMin.x) - sz.x) * 0.5f;
    float y = yCenter - sz.y * 0.5f;
    float a = ((color >> 24) & 0xFF) / 255.0f;
    dl->AddText(font, useSize, ImVec2(x + 1.0f, y + 1.0f), WithAlpha(IM_COL32(0, 0, 0, 255), a * 0.7f), text);
    dl->AddText(font, useSize, ImVec2(x, y), color, text);
}

} // namespace shot_ui_detail

// Timing constants (easy to tweak anytime!)
constexpr double kFadeIn   = 0.18;  // smooth ease-out slide/fade in
constexpr double kHoldTime = 1.80;  // snappy readable duration
constexpr double kFadeOut  = 0.45;  // smooth ease-in lift/fade out
constexpr double kTotal    = kFadeIn + kHoldTime + kFadeOut;

// ImGui time only advances on NewFrame, so it freezes past kTotal while drawing is skipped.
inline bool ShotFeedback_IsVisible() {
    return g_shot.start > 0.0 && ImGui::GetTime() - g_shot.start <= kTotal;
}

// Silky 1x3 horizontal shot feedback HUD:
//   [   TIMING   ] [   COVERAGE   ] [   DISTANCE   ]
//   [ EXCELLENT  ] [  WIDE OPEN   ] [    26'2"     ]
inline void ShotFeedback_Draw() {
    if (g_shot.start <= 0.0) return;

    const double elapsed = ImGui::GetTime() - g_shot.start;
    if (elapsed < 0.0 || elapsed > kTotal) return;

    float alpha   = 1.0f;
    float offsetY = 0.0f;

    ImGuiIO& io    = ImGui::GetIO();
    const float sw = io.DisplaySize.x;
    const float sh = io.DisplaySize.y;
    const float scale = std::clamp(sh / 720.0f, 0.75f, 2.2f);

    if (elapsed < kFadeIn) {
        float e = shot_ui_detail::EaseOutCubic(static_cast<float>(elapsed / kFadeIn));
        alpha   = e;
        offsetY = (1.0f - e) * -14.0f * scale; // glides down gently on appear
    } else if (elapsed > kFadeIn + kHoldTime) {
        float t = static_cast<float>((elapsed - kFadeIn - kHoldTime) / kFadeOut);
        float e = shot_ui_detail::EaseInCubic(t);
        alpha   = 1.0f - e;
        offsetY = e * -10.0f * scale;          // glides up gently as it fades out
    }
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    if (alpha <= 0.01f) return;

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

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font   = ImGui::GetFont();

    const float boxW   = 208.0f * scale;
    const float boxH   = 44.0f * scale;
    const float gap    = 4.0f * scale;
    const float totalW = boxW * 3.0f + gap * 2.0f;

    const float startX = (sw - totalW) * 0.5f;
    const float startY = sh * 0.032f + offsetY;

    const float labelSize = 11.5f * scale;
    const float valueSize = 15.5f * scale;
    const float borderTh  = std::max(1.5f, 2.0f * scale);
    const float rounding  = 2.0f * scale;

    struct Card {
        const char* label;
        const char* value;
        ImU32       border;
    };

    const ImU32 distanceBorder = shot_ui_detail::WithAlpha(IM_COL32(138, 118, 158, 255), alpha);

    const Card cards[3] = {
        { "TIMING",   timing.c_str(),   shot_ui_detail::TierBorderColor(timingTier, alpha) },
        { "COVERAGE", coverage.c_str(), shot_ui_detail::TierBorderColor(coverageTier, alpha) },
        { "DISTANCE", distance.c_str(), distanceBorder },
    };

    const ImU32 bgCol    = shot_ui_detail::WithAlpha(IM_COL32(16, 20, 24, 255), alpha * 0.88f);
    const ImU32 topTint  = shot_ui_detail::WithAlpha(IM_COL32(255, 255, 255, 255), alpha * 0.06f);
    const ImU32 labelCol = shot_ui_detail::WithAlpha(IM_COL32(205, 212, 220, 255), alpha * 0.92f);
    const ImU32 glowCol  = shot_ui_detail::WithAlpha(IM_COL32(0, 0, 0, 255), alpha * 0.45f);

    for (int i = 0; i < 3; ++i) {
        const float x0 = startX + i * (boxW + gap);
        const ImVec2 bMin(x0, startY);
        const ImVec2 bMax(x0 + boxW, startY + boxH);

        // Soft drop shadow
        dl->AddRectFilled(
            ImVec2(bMin.x - 1.5f * scale, bMin.y - 1.0f * scale),
            ImVec2(bMax.x + 1.5f * scale, bMax.y + 2.5f * scale),
            glowCol,
            rounding + 1.0f * scale
        );

        // Dark translucent body + top sheen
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

        shot_ui_detail::DrawCenteredText(dl, font, labelSize, bMin, bMax, bMin.y + boxH * 0.30f, cards[i].label, labelCol);
        shot_ui_detail::DrawCenteredText(dl, font, valueSize, bMin, bMax, bMin.y + boxH * 0.69f, cards[i].value,
                                         shot_ui_detail::Tint(cards[i].border, alpha));
    }
}