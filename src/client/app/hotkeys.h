#pragma once

// ============================================================================
//  hotkeys —— 全局热键（对应 C# Client/Core/KeyboardHook.cs）
//
//  两件事，语义 1:1：
//    · 依次按下 U → S → B（**不要求同时**）→ 把窗口唤回前台
//    · 3 秒内连按 5 次 ESC → 退出程序（C# 的"紧急退出"，不弹确认）
//
//  为什么拆成两层：
//    · `HotkeySequence` 是纯状态机（只吃 vkCode + 时间戳），可以单测；
//    · `GlobalHotkeys` 只管 SetWindowsHookExW 的安装/卸载与消息投递。
//  低级键盘钩子（WH_KEYBOARD_LL）的回调在安装它的线程上执行——本程序有消息泵，
//  所以不需要额外线程，也不像全局钩子那样需要 DLL 注入。
// ============================================================================

#include <windows.h>

namespace usbcopy::app {

enum class HotkeyCommand {
    None,
    ShowWindow,
    Exit,
};

// 序列判定（纯函数式：输入 vkCode + 当前毫秒，输出命令）
class HotkeySequence {
public:
    HotkeyCommand Feed(int virtualKey, unsigned long long nowMs);
    void Reset();

private:
    int tail_[3] = { 0, 0, 0 };   // 最近三次按下的字母键（只看 U/S/B）
    int tailCount_ = 0;
    int escCount_ = 0;
    unsigned long long escFirstMs_ = 0;
};

class GlobalHotkeys {
public:
    GlobalHotkeys() = default;
    ~GlobalHotkeys();

    GlobalHotkeys(const GlobalHotkeys&) = delete;
    GlobalHotkeys& operator=(const GlobalHotkeys&) = delete;

    // showMessage / exitMessage：触发时 PostMessage 到 target 的消息号
    bool Start(HWND target, UINT showMessage, UINT exitMessage);
    void Stop();
    bool started() const { return hook_ != nullptr; }

private:
    static LRESULT CALLBACK HookProc(int code, WPARAM wParam, LPARAM lParam);
    static GlobalHotkeys* active_;   // 同一时刻只有一个实例（本程序是单实例）

    HHOOK hook_ = nullptr;
    HWND target_ = nullptr;
    UINT showMessage_ = 0;
    UINT exitMessage_ = 0;
    HotkeySequence sequence_{};
};

// 允许测试时注入时间源（避免依赖真实时钟）
unsigned long long HotkeyNowMs();

} // namespace usbcopy::app
