#include "hotkeys.h"

namespace usbcopy::app {
namespace {

constexpr int kVkU = 0x55;
constexpr int kVkS = 0x53;
constexpr int kVkB = 0x42;
constexpr int kVkEscape = 0x1B;

constexpr unsigned long long kEscWindowMs = 3000;   // C#：3 秒内 5 次
constexpr int kEscThreshold = 5;

bool IsLetterKey(int vk) {
    return vk == kVkU || vk == kVkS || vk == kVkB;
}

} // namespace

unsigned long long HotkeyNowMs() {
    return static_cast<unsigned long long>(GetTickCount64());
}

HotkeyCommand HotkeySequence::Feed(int virtualKey, unsigned long long nowMs) {
    // ---- ESC：3 秒内连按 5 次 ----
    if (virtualKey == kVkEscape) {
        if (escCount_ == 0) {
            escFirstMs_ = nowMs;
        }
        ++escCount_;
        if (escCount_ >= kEscThreshold && (nowMs - escFirstMs_) <= kEscWindowMs) {
            escCount_ = 0;   // 触发后清零，避免第 6 次又触发
            return HotkeyCommand::Exit;
        }
        if ((nowMs - escFirstMs_) > kEscWindowMs) {
            escCount_ = 0;   // 超窗重新计数（与 C# 一致：不回退成 1）
        }
        return HotkeyCommand::None;
    }

    // 任何非 ESC 键都会打断 ESC 计数（C# 的 else 分支）
    escCount_ = 0;

    // ---- U → S → B：只关心这三个键，其它键不污染窗口 ----
    if (!IsLetterKey(virtualKey)) {
        return HotkeyCommand::None;
    }
    tail_[0] = tail_[1];
    tail_[1] = tail_[2];
    tail_[2] = virtualKey;
    if (tailCount_ < 3) {
        ++tailCount_;
    }
    if (tailCount_ == 3 && tail_[0] == kVkU && tail_[1] == kVkS && tail_[2] == kVkB) {
        tailCount_ = 0;   // 触发后清空，避免 U,S,B,B 里再凑出一次
        tail_[0] = tail_[1] = tail_[2] = 0;
        return HotkeyCommand::ShowWindow;
    }
    return HotkeyCommand::None;
}

void HotkeySequence::Reset() {
    tail_[0] = tail_[1] = tail_[2] = 0;
    tailCount_ = 0;
    escCount_ = 0;
    escFirstMs_ = 0;
}

GlobalHotkeys* GlobalHotkeys::active_ = nullptr;

GlobalHotkeys::~GlobalHotkeys() {
    Stop();
}

bool GlobalHotkeys::Start(HWND target, UINT showMessage, UINT exitMessage) {
    Stop();
    if (target == nullptr) {
        return false;
    }
    target_ = target;
    showMessage_ = showMessage;
    exitMessage_ = exitMessage;
    sequence_.Reset();

    // WH_KEYBOARD_LL：hMod 传 nullptr 或本模块句柄都可以（系统在安装进程内回调）
    hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &GlobalHotkeys::HookProc,
                              GetModuleHandleW(nullptr), 0);
    if (hook_ == nullptr) {
        return false;
    }
    active_ = this;   // 钩子回调只认这一个实例
    return true;
}

void GlobalHotkeys::Stop() {
    if (active_ == this) {
        active_ = nullptr;
    }
    if (hook_ != nullptr) {
        UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
    }
}

LRESULT CALLBACK GlobalHotkeys::HookProc(int code, WPARAM wParam, LPARAM lParam) {
    GlobalHotkeys* self = GlobalHotkeys::active_;
    if (code >= 0 && self != nullptr && wParam == WM_KEYDOWN) {
        const auto* info = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        if (info != nullptr) {
            const HotkeyCommand command = self->sequence_.Feed(static_cast<int>(info->vkCode),
                                                               HotkeyNowMs());
            if (command == HotkeyCommand::ShowWindow) {
                PostMessageW(self->target_, self->showMessage_, 0, 0);
            } else if (command == HotkeyCommand::Exit) {
                PostMessageW(self->target_, self->exitMessage_, 0, 0);
            }
        }
    }
    // 必须透传：热键只是旁听，不能吞掉用户的按键
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

} // namespace usbcopy::app
