#pragma once

// 内嵌的 Web 管理面板静态资源（来自 Server/wwwroot，原样嵌入，不依赖磁盘文件）
namespace usbcopy::server::web {

extern const char kIndexHtml[];
extern const char kStyleCss[];
extern const char kAppJs[];

} // namespace usbcopy::server::web
