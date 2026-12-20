#pragma once
#include "core/echo_core.h"
#include <windows.h>
#include <array>
#include <functional>

namespace echo {

struct CapsuleModel {
    bool recording = false;
    bool polishing = false;
    bool translate = false;
    bool error = false;
    bool muted = false;
    bool show_cancel = true;
    bool wide = false;
    std::string message;
    double elapsed_ms = 0;
    std::array<float, WaveformTrace::kPoints> wave{}; // 滚动波形幅度历史：wave[0] 最旧（左缘），末尾最新（右缘）
};

class CapsuleWindow {
public:
    CapsuleWindow() = default; ~CapsuleWindow();
    bool create(HINSTANCE instance, std::function<void()> on_cancel);
    void show(const CapsuleModel& model);
    void update(const CapsuleModel& model);
    void hide();
    bool visible() const { return visible_; }
    void destroy();
    void* hwnd() const { return hwnd_; }
    struct Impl;
private:
    Impl* impl_ = nullptr;
    void* hwnd_ = nullptr;
    bool visible_ = false;
};

HICON make_tray_icon(bool alert);

} // namespace echo