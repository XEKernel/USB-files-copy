#pragma once

// ============================================================================
//  RemoteBrowser —— 远程目录浏览窗口（M4 的 UI 收尾，对应 C# RemoteBrowserForm）
//
//  极简 Win32 弹窗：列出远程目录（/api/file/list）、双击进入子目录、「上级」返回、
//  「下载所选」通过 /api/file/download 保存到本地。
//  #ifdef LOCAL_ONLY 版本不编译（服务器相关功能整页移除）。
// ============================================================================

#include <windows.h>

#include <string>

#include "remote_upload.h"

namespace usbcopy::app {

// 打开远程浏览窗口（非模态）。owner 关闭时由系统一并销毁。
void ShowRemoteBrowser(HWND owner, HINSTANCE instance, const remote::Config& config);

} // namespace usbcopy::app
