# ============================================================================
#  package_cpp.ps1 —— M6：C++ 版三产物打包（纯 Windows，无第三方）
#
#  产物：dist\UsbCopy-cpp-<ver>.zip
#    Client\         UsbCopy.exe          完整版客户端
#    Client-Local\   UsbCopyLite.exe      单机版客户端（无服务器功能）
#    Server\         UsbCopyServer.exe    服务端（HTTP.sys）
#                    server.json         配置示例（端口 / 根目录 / 令牌）
#                    README.txt          启动说明
#
#  用法：从仓库根执行
#    powershell -ExecutionPolicy Bypass -File tools\package_cpp.ps1
#  先决：已成功跑过 build.ps1 / -Lite / -Server（本脚本会自动构建）
# ============================================================================
param([string]$Version = '1.8.0')

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent   # 仓库根（tools 的上一级）
Set-Location $root
& "$root\build.ps1"        | Out-Null
& "$root\build.ps1" -Lite  | Out-Null
& "$root\build.ps1" -Server| Out-Null

$dist = Join-Path $root 'dist'
$stage = Join-Path $dist "UsbCopy-cpp-$Version"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path "$stage\Client","$stage\Client-Local","$stage\Server" | Out-Null

Copy-Item "$root\out\bin\release\UsbCopy.exe"            "$stage\Client\UsbCopy.exe"
Copy-Item "$root\out\bin\release-lite\UsbCopyLite.exe"   "$stage\Client-Local\UsbCopyLite.exe"
Copy-Item "$root\out\bin\release-server\UsbCopyServer.exe" "$stage\Server\UsbCopyServer.exe"

$serverJson = '{"port":5088,"root":"Storage","tokens":["change-me"]}'
Set-Content "$stage\Server\server.json" -Value $serverJson -Encoding UTF8

$serverReadme = @(
  "UsbCopyServer (C++/Win32, HTTP.sys)",
  "- start: UsbCopyServer.exe  (reads server.json beside exe)",
  "         UsbCopyServer.exe --port 5088 --root Storage --token <token>",
  "- endpoints: /api/health, /api/file/{stats,file,list,download,search,chunk-status,chunk,merge,download-zip,cleanup}",
  "- file index: <root>\fileindex.db (SQLite via Windows built-in winsqlite3.dll; rebuilt on startup)",
  "- web panel: http://localhost:5088/ (full management panel; enter ApiToken once)",
  "- requires admin (HTTP.sys URL prefix); compatible with old .NET server protocol"
) -join "`r`n"
Set-Content "$stage\Server\README.txt" -Value $serverReadme -Encoding UTF8

$zip = Join-Path $dist "UsbCopy-cpp-$Version.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path "$stage\*" -DestinationPath $zip
Write-Host "[OK] $zip"
Get-ChildItem "$stage" -Recurse -File | ForEach-Object { "  {0}  {1:N0} 字节" -f $_.FullName.Substring($stage.Length + 1), $_.Length }
