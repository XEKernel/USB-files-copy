#pragma once

// ============================================================================
//  settings_bridge —— AppSettings → CopyOptions 的唯一映射（M3 抽出）
//
//  为什么单独成文件：这套映射原来长在 headless.cpp 的匿名命名空间里，只有控制台
//  能用。M3 的 GUI 必须走**同一份**映射，否则「界面里勾的东西」与「--headless
//  跑出来的行为」会分叉——而 §17 的整套比对规格正是建立在两者同源之上的。
//
//  1:1 复刻 C# `Form1.Settings.cs::BuildCopyOptions` 与 `FileCategories`：
//    · 扩展名分组顺序：PPT → Word → Excel → PDF → 图片 → 视频 → 压缩包 → 自定义 → 音频
//    · 分组内逐个追加，最后按**区分大小写**保序去重（C# `.Distinct()`）
//    · `copyAllFiles` 直接短路成 `*.*`，忽略其它勾选
//    · 未勾选「限制目录深度」时 `maxDirectoryDepth = int.MaxValue`（不是 3）
// ============================================================================

#include <string>
#include <vector>

#include "copy_options.h"
#include "settings.h"

namespace usbcopy::app {

// 扩展名分组 → 通配符集合（已去重）
std::vector<std::wstring> BuildSearchPatterns(const settings::AppSettings& appSettings);

// 43 字段 → 25 字段。缺省不动的字段（checkFreeSpace / compareContent）也在此显式赋值，
// 避免将来 CopyOptions 默认值变化后 GUI 与 headless 悄悄分叉。
void ApplyAppSettings(const settings::AppSettings& appSettings, copy::CopyOptions& options);

// 下拉序号 0..3 → 1/2/5/10 MB/s；越界按 2 MB/s（Form1.UIControls.cs 的映射）
int SpeedLimitBytesPerSecond(int speedLimitIndex);

// MB → 字节（带溢出钳制，语义仍是 1:1 的乘法）
long long MegabytesToBytes(long long megabytes);

} // namespace usbcopy::app
