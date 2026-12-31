// How long the last project took to load and to save, by part (File > Render
// settings > Information).  Header only: the embedded MMEffect uses it too.
#pragma once

#include <Windows.h>

#include <cstdio>
#include <string>

namespace mikudancestudio::load_times {

enum Stage { kRest, kModels, kAccessories, kMedia, kScenes, kEffects, kStageCount };

struct Report {
    double stage[kStageCount] = {}; // milliseconds, without the parts inside it
    int count[kStageCount] = {};
    bool valid = false;
    double Total() const {
        double sum = 0;
        for (const double ms : stage)
            sum += ms;
        return sum;
    }
};
inline Report g_load, g_save;
// The effects of a project are loaded with the first frame after it.
inline bool g_effectsPending = false;

class Timer;
inline Timer* g_running = nullptr;

inline double Now() {
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(now.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
}

class Timer {
public:
    // Counts for the report of the timer around it, or for `report`.
    explicit Timer(Stage stage, Report* report = nullptr)
        : outer_(g_running), report_(outer_ != nullptr ? outer_->report_ : report), stage_(stage),
          start_(Now()) {
        g_running = this;
    }
    ~Timer() {
        const double spent = Now() - start_;
        if (report_ != nullptr) {
            report_->stage[stage_] += spent - inside_;
            report_->count[stage_]++;
        }
        if (outer_ != nullptr)
            outer_->inside_ += spent;
        g_running = outer_;
    }
    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;

private:
    Timer* outer_;
    Report* report_;
    Stage stage_;
    double start_, inside_ = 0;
};

inline Report* Restart(Report* report) {
    *report = Report();
    report->valid = true;
    return report;
}

inline std::wstring Text(const Report& report, bool saving, bool english) {
    if (!report.valid)
        return {};
    // PMM の読み込み / PMM の保存
    wchar_t line[160];
    swprintf_s(line, L"%s: %.0f ms\n",
               saving ? (english ? L"Saving the project" : L"PMM \u306E\u4FDD\u5B58")
                      : (english ? L"Loading the project" : L"PMM \u306E\u8AAD\u307F\u8FBC\u307F"),
               report.Total());
    std::wstring text = line;
    // モーションなど、モデル、アクセサリ、音声・背景、追加シーン、エフェクト
    static const wchar_t* const names[kStageCount][2] = {
        {L"\u30E2\u30FC\u30B7\u30E7\u30F3\u306A\u3069", L"motion and the rest"},
        {L"\u30E2\u30C7\u30EB", L"models"},
        {L"\u30A2\u30AF\u30BB\u30B5\u30EA", L"accessories"},
        {L"\u97F3\u58F0\u30FB\u80CC\u666F", L"sound and background"},
        {L"\u8FFD\u52A0\u30B7\u30FC\u30F3", L"further scenes"},
        {L"\u30A8\u30D5\u30A7\u30AF\u30C8", L"effects"}};
    for (int s = 0; s < kStageCount; ++s) {
        if (report.count[s] == 0)
            continue;
        swprintf_s(line, L"  %s: %.0f ms\n", names[s][english ? 1 : 0], report.stage[s]);
        text += line;
    }
    return text;
}

} // namespace mikudancestudio::load_times
