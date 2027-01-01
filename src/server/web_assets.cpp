// 由 Server/wwwroot 生成：旧 Web 管理面板（index.html / style.css / app.js）
// 原样嵌入服务端 exe，解压即用；改前端时同步改 Server/wwwroot 后重新生成本文件。
#include "web_assets.h"

namespace usbcopy::server::web {

const char kIndexHtml[] = R"USBCWEB(<!DOCTYPE html>
<html lang="zh-CN">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <!-- 内容安全策略：脚本只允许同源文件，降低前端注入（XSS）被利用的风险 -->
    <meta http-equiv="Content-Security-Policy"
          content="default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data: blob:; connect-src 'self'; object-src 'none'; base-uri 'none'">
    <title>U盘文件复制器 - 管理面板</title>
    <link rel="stylesheet" href="css/style.css">
</head>
<body>
    <div class="app">
        <!-- 顶部导航 -->
        <header class="topbar">
            <div class="topbar-left">
                <h1>USB文件管理面板</h1>
            </div>
            <div class="topbar-right">
                <span id="connStatus" class="status-dot" title="连接状态">⚪</span>
                <span id="connText">未连接</span>
                <button id="connBtn" class="btn btn-sm">连接</button>
                <button id="tokenBtn" class="btn btn-sm btn-outline">设置令牌</button>
            </div>
        </header>

        <!-- 标签页导航 -->
        <nav class="tabs">
            <button class="tab active" data-tab="browse">文件浏览</button>
            <button class="tab" data-tab="upload">上传文件</button>
            <button class="tab" data-tab="search">文件搜索</button>
            <button class="tab" data-tab="trash">回收站</button>
            <button class="tab" data-tab="stats">存储统计</button>
        </nav>

        <!-- ===== 文件浏览 ===== -->
        <section id="tab-browse" class="tab-content active">
            <div class="toolbar">
                <div class="breadcrumb" id="breadcrumb">
                    <span class="crumb" data-path="">📁 根目录</span>
                </div>
                <div class="toolbar-actions">
                    <button id="zipDownloadBtn" class="btn btn-sm" title="勾选文件后打包下载">打包下载</button>
                    <button id="refreshBtn" class="btn btn-sm">刷新</button>
                    <label class="toggle-label">
                        <input type="checkbox" id="recursiveToggle"> 递归
                    </label>
                </div>
            </div>
            <div class="table-wrap">
                <table id="fileTable">
                    <thead>
                        <tr>
                            <th style="width:36px"><input type="checkbox" id="checkAll" title="全选"></th>
                            <th>名称</th>
                            <th style="width:100px">大小</th>
                            <th style="width:160px">修改时间</th>
                            <th style="width:140px">操作</th>
                        </tr>
                    </thead>
                    <tbody id="fileTableBody">
                        <tr><td colspan="5" class="empty-msg">加载中...</td></tr>
                    </tbody>
                </table>
            </div>
            <div id="browsePager" class="pager"></div>
        </section>

        <!-- ===== 上传文件 ===== -->
        <section id="tab-upload" class="tab-content">
            <div class="card">
                <h2>文件上传</h2>
                <div class="form-row">
                    <label>目标路径 (如: USB1/文档.docx)</label>
                    <input type="text" id="uploadPath" placeholder="输入远程相对路径">
                </div>
                <div class="form-row">
                    <label>选择文件</label>
                    <div class="drop-zone" id="dropZone">
                        <p>拖拽文件到此处或点击选择</p>
                        <input type="file" id="uploadFileInput" hidden>
                        <p id="dropFileInfo" class="file-info"></p>
                    </div>
                </div>
                <div class="form-row">
                    <button id="uploadBtn" class="btn btn-primary" disabled>上传文件</button>
                    <span id="uploadProgress" class="progress-text"></span>
                </div>
            </div>
            <div class="card">
                <h2>分块上传 (大文件)</h2>
                <div class="form-row">
                    <label>目标路径</label>
                    <input type="text" id="chunkPath" placeholder="输入远程相对路径">
                </div>
                <div class="form-row">
                    <label>选择文件</label>
                    <input type="file" id="chunkFileInput">
                </div>
                <div class="form-row inline">
                    <label>分块大小 (MB)</label>
                    <input type="number" id="chunkSizeMB" value="2" min="0.5" step="0.5" style="width:120px">
                    <button id="chunkUploadBtn" class="btn btn-primary" disabled>开始分块上传</button>
                </div>
                <div id="chunkProgress" class="progress-text"></div>
            </div>
        </section>

        <!-- ===== 搜索 ===== -->
        <section id="tab-search" class="tab-content">
            <div class="card">
                <h2>文件搜索</h2>
                <div class="search-bar">
                    <input type="text" id="searchKeyword" placeholder="文件名关键词..." class="search-input">
                    <input type="text" id="searchExt" placeholder="扩展名 (如 .txt)" class="search-ext">
                    <input type="date" id="searchStart" title="起始日期">
                    <input type="date" id="searchEnd" title="截止日期">
                    <button id="searchBtn" class="btn btn-primary">搜索</button>
                </div>
            </div>
            <div id="searchResults" class="table-wrap" style="display:none">
                <table>
                    <thead>
                        <tr>
                            <th>文件名</th>
                            <th>路径</th>
                            <th style="width:100px">大小</th>
                            <th style="width:160px">修改时间</th>
                            <th style="width:140px">操作</th>
                        </tr>
                    </thead>
                    <tbody id="searchTableBody"></tbody>
                </table>
            </div>
            <div id="searchPager" class="pager"></div>
        </section>

        <!-- ===== 回收站 ===== -->
        <section id="tab-trash" class="tab-content">
            <div class="toolbar">
                <div class="toolbar-actions">
                    <button id="trashRefreshBtn" class="btn btn-sm">刷新</button>
                    <button id="trashClearBtn" class="btn btn-sm btn-danger">清空回收站</button>
                    <span id="trashMsg" class="progress-text"></span>
                </div>
            </div>
            <div class="table-wrap">
                <table>
                    <thead>
                        <tr>
                            <th>文件名</th>
                            <th>原始路径</th>
                            <th style="width:100px">大小</th>
                            <th style="width:160px">删除时间</th>
                            <th style="width:140px">操作</th>
                        </tr>
                    </thead>
                    <tbody id="trashTableBody">
                        <tr><td colspan="5" class="empty-msg">加载中...</td></tr>
                    </tbody>
                </table>
            </div>
        </section>

        <!-- ===== 统计 ===== -->
        <section id="tab-stats" class="tab-content">
            <div class="stats-grid" id="statsGrid">
                <div class="stat-card">
                    <div class="stat-icon">📄</div>
                    <div class="stat-value" id="statFiles">--</div>
                    <div class="stat-label">文件总数</div>
                </div>
                <div class="stat-card">
                    <div class="stat-icon">💾</div>
                    <div class="stat-value" id="statSize">--</div>
                    <div class="stat-label">已用空间</div>
                </div>
                <div class="stat-card">
                    <div class="stat-icon">🟢</div>
                    <div class="stat-value" id="statFree">--</div>
                    <div class="stat-label">可用空间</div>
                </div>
                <div class="stat-card">
                    <div class="stat-icon">📊</div>
                    <div class="stat-value" id="statUsage">--</div>
                    <div class="stat-label">磁盘使用率</div>
                </div>
                <div class="stat-card">
                    <div class="stat-icon">🧩</div>
                    <div class="stat-value" id="statChunks">--</div>
                    <div class="stat-label">未完成分块</div>
                </div>
            </div>
            <div class="card" style="margin-top:20px">
                <h2>维护操作</h2>
                <button id="cleanupBtn" class="btn btn-outline">清理过期分块</button>
                <span id="cleanupMsg" class="progress-text"></span>
            </div>
        </section>
    </div>

    <!-- 预览弹窗 -->
    <div id="previewModal" class="modal" style="display:none">
        <div class="modal-content">
            <div class="modal-header">
                <h3 id="previewTitle">文件预览</h3>
                <button class="modal-close" id="modalClose">&times;</button>
            </div>
            <div class="modal-body">
                <div id="previewInfo" class="preview-info"></div>
                <pre id="previewContent" class="preview-code"></pre>
                <img id="previewImage" class="preview-img" style="display:none">
                <div id="previewBinary" class="preview-binary" style="display:none">
                    <p>此文件类型不支持在线预览</p>
                    <button id="downloadBtn" class="btn btn-primary">下载文件</button>
                </div>
            </div>
        </div>
    </div>

    <script src="js/app.js"></script>
</body>
</html>
)USBCWEB";

const char kStyleCss[] = R"USBCWEB(/* 全局样式 */
*, *::before, *::after { box-sizing: border-box; margin: 0; padding: 0; }

:root {
    --primary: #2563eb;
    --primary-hover: #1d4ed8;
    --success: #16a34a;
    --danger: #dc2626;
    --warning: #f59e0b;
    --bg: #f1f5f9;
    --card-bg: #ffffff;
    --text: #1e293b;
    --text-muted: #64748b;
    --border: #e2e8f0;
    --radius: 10px;
    --shadow: 0 1px 3px rgba(0,0,0,0.08), 0 1px 2px rgba(0,0,0,0.06);
}

body {
    font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', 'Microsoft YaHei', sans-serif;
    background: var(--bg);
    color: var(--text);
    min-height: 100vh;
}

.app { max-width: 1200px; margin: 0 auto; padding: 0 20px; }

/* 顶部栏 */
.topbar {
    display: flex; justify-content: space-between; align-items: center;
    padding: 16px 0; border-bottom: 1px solid var(--border); margin-bottom: 16px;
}
.topbar-left h1 { font-size: 1.4rem; font-weight: 700; color: var(--text); }
.topbar-right { display: flex; align-items: center; gap: 10px; font-size: 14px; }
.status-dot { font-size: 12px; }

/* 按钮 */
.btn {
    padding: 8px 18px; border: none; border-radius: var(--radius); cursor: pointer;
    font-size: 14px; font-weight: 500; transition: all 0.15s; background: var(--primary); color: #fff;
}
.btn:hover { background: var(--primary-hover); }
.btn:disabled { opacity: 0.5; cursor: not-allowed; }
.btn-sm { padding: 5px 12px; font-size: 13px; }
.btn-outline { background: transparent; border: 1px solid var(--border); color: var(--text); }
.btn-outline:hover { background: var(--bg); }
.btn-primary { background: var(--primary); color: #fff; }
.btn-danger { background: var(--danger); color: #fff; }
.btn-danger:hover { background: #b91c1c; }

/* 标签页 */
.tabs { display: flex; gap: 4px; margin-bottom: 20px; border-bottom: 2px solid var(--border); }
.tab {
    padding: 10px 24px; border: none; background: none; cursor: pointer;
    font-size: 14px; font-weight: 500; color: var(--text-muted);
    border-bottom: 2px solid transparent; margin-bottom: -2px; transition: all 0.15s;
}
.tab:hover { color: var(--text); }
.tab.active { color: var(--primary); border-bottom-color: var(--primary); }
.tab-content { display: none; }
.tab-content.active { display: block; }

/* 工具栏 */
.toolbar {
    display: flex; justify-content: space-between; align-items: center;
    padding: 12px 16px; background: var(--card-bg); border-radius: var(--radius);
    box-shadow: var(--shadow); margin-bottom: 12px; flex-wrap: wrap; gap: 8px;
}
.breadcrumb { display: flex; align-items: center; gap: 6px; font-size: 14px; flex-wrap: wrap; }
.crumb { color: var(--primary); cursor: pointer; padding: 2px 6px; border-radius: 4px; }
.crumb:hover { background: #e0e7ff; }
.crumb-sep { color: var(--text-muted); }
.toolbar-actions { display: flex; align-items: center; gap: 12px; }
.toggle-label { font-size: 13px; display: flex; align-items: center; gap: 4px; cursor: pointer; }

/* 表格 */
.table-wrap {
    background: var(--card-bg); border-radius: var(--radius);
    box-shadow: var(--shadow); overflow-x: auto;
}
table { width: 100%; border-collapse: collapse; }
th {
    text-align: left; padding: 12px 16px; font-size: 12px; font-weight: 600;
    color: var(--text-muted); text-transform: uppercase; letter-spacing: 0.5px;
    border-bottom: 1px solid var(--border); background: #f8fafc;
}
td { padding: 10px 16px; font-size: 14px; border-bottom: 1px solid var(--border); }
tr:hover td { background: #f8fafc; }
.empty-msg { text-align: center; padding: 40px !important; color: var(--text-muted); }
.dir-link { color: var(--primary); cursor: pointer; font-weight: 500; }
.dir-link:hover { text-decoration: underline; }
.file-icon { margin-right: 6px; }
.size-col { text-align: right; color: var(--text-muted); font-family: 'SF Mono', monospace; }
.time-col { color: var(--text-muted); font-size: 13px; }
.action-col { display: flex; gap: 6px; }

/* 分页 */
.pager {
    display: flex; justify-content: center; align-items: center; gap: 8px;
    margin-top: 12px; font-size: 14px;
}
.pager button { padding: 5px 14px; border-radius: 6px; }
.pager span { color: var(--text-muted); }

/* 卡片 */
.card {
    background: var(--card-bg); border-radius: var(--radius);
    box-shadow: var(--shadow); padding: 24px; margin-bottom: 16px;
}
.card h2 { font-size: 1.1rem; margin-bottom: 16px; border-left: 3px solid var(--primary); padding-left: 10px; }
.form-row { margin-bottom: 14px; }
.form-row label { display: block; font-size: 13px; font-weight: 500; margin-bottom: 4px; color: var(--text-muted); }
.form-row input[type="text"], .form-row input[type="number"] {
    width: 100%; padding: 9px 12px; border: 1px solid var(--border); border-radius: 8px;
    font-size: 14px; transition: border-color 0.15s;
}
.form-row input:focus { outline: none; border-color: var(--primary); box-shadow: 0 0 0 3px rgba(37,99,235,0.1); }
.form-row.inline { display: flex; align-items: center; gap: 12px; flex-wrap: wrap; }
.form-row.inline label { margin-bottom: 0; }

/* 拖拽区 */
.drop-zone {
    border: 2px dashed var(--border); border-radius: var(--radius);
    padding: 40px; text-align: center; cursor: pointer; transition: all 0.2s;
    color: var(--text-muted);
}
.drop-zone:hover, .drop-zone.drag-over { border-color: var(--primary); background: #eff6ff; }
.file-info { margin-top: 8px; color: var(--primary); font-weight: 500; }
.progress-text { margin-left: 12px; font-size: 13px; color: var(--primary); }

/* 搜索 */
.search-bar {
    display: flex; gap: 10px; flex-wrap: wrap; align-items: center;
}
.search-input { flex: 2; min-width: 200px; }
.search-ext { flex: 1; min-width: 120px; }
.search-bar input {
    padding: 9px 12px; border: 1px solid var(--border); border-radius: 8px; font-size: 14px;
}
.search-bar input:focus { outline: none; border-color: var(--primary); }

/* 统计卡片 */
.stats-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(200px, 1fr)); gap: 16px; }
.stat-card {
    background: var(--card-bg); border-radius: var(--radius); box-shadow: var(--shadow);
    padding: 24px; text-align: center;
}
.stat-icon { font-size: 2rem; margin-bottom: 8px; }
.stat-value { font-size: 1.6rem; font-weight: 700; color: var(--text); }
.stat-label { font-size: 13px; color: var(--text-muted); margin-top: 4px; }

/* 弹窗 */
.modal {
    position: fixed; top: 0; left: 0; width: 100%; height: 100%;
    background: rgba(0,0,0,0.5); display: flex; align-items: center; justify-content: center;
    z-index: 1000;
}
.modal-content {
    background: var(--card-bg); border-radius: var(--radius); width: 90%; max-width: 800px;
    max-height: 85vh; overflow-y: auto; box-shadow: 0 20px 60px rgba(0,0,0,0.3);
}
.modal-header {
    display: flex; justify-content: space-between; align-items: center;
    padding: 16px 24px; border-bottom: 1px solid var(--border);
}
.modal-header h3 { font-size: 1.1rem; }
.modal-close {
    background: none; border: none; font-size: 1.5rem; cursor: pointer;
    color: var(--text-muted); padding: 0 4px;
}
.modal-close:hover { color: var(--text); }
.modal-body { padding: 24px; }
.preview-info { margin-bottom: 16px; font-size: 13px; color: var(--text-muted); }
.preview-info span { margin-right: 16px; }
.preview-code {
    background: #1e293b; color: #e2e8f0; padding: 16px; border-radius: 8px;
    font-size: 13px; line-height: 1.6; overflow-x: auto; max-height: 500px; overflow-y: auto;
    white-space: pre-wrap; word-break: break-all;
}
.preview-img { max-width: 100%; border-radius: 8px; }
.preview-binary { text-align: center; padding: 40px; }

/* 响应式 */
@media (max-width: 768px) {
    .topbar { flex-direction: column; gap: 10px; text-align: center; }
    .tabs { overflow-x: auto; }
    .search-bar { flex-direction: column; }
    .form-row.inline { flex-direction: column; align-items: stretch; }
    .toolbar { flex-direction: column; align-items: stretch; }
}
)USBCWEB";

const char kAppJs[] = R"USBCWEB(// U盘文件复制器 - Web管理面板
const API_BASE = window.location.origin + '/api/file';
const HEALTH_URL = window.location.origin + '/api/health';

// ============ 令牌管理 ============
function getToken() {
    let token = localStorage.getItem('api_token');
    if (!token) {
        token = prompt('请输入API令牌 (Bearer Token)');
        if (token) localStorage.setItem('api_token', token);
        else throw new Error('缺少令牌');
    }
    return token;
}

function setToken() {
    const token = prompt('请输入API令牌', localStorage.getItem('api_token') || '');
    if (token !== null) {
        localStorage.setItem('api_token', token);
        testConnection();
    }
}

// ============ API 请求 ============
async function apiRequest(url, options = {}) {
    const token = getToken();
    const headers = {
        'Authorization': `Bearer ${token}`,
        ...options.headers
    };
    const resp = await fetch(url, { ...options, headers });
    if (resp.status === 401) {
        localStorage.removeItem('api_token');
        alert('认证失败，请重新输入令牌');
        throw new Error('Unauthorized');
    }
    if (!resp.ok) {
        const text = await resp.text();
        throw new Error(`HTTP ${resp.status}: ${text}`);
    }
    return resp;
}

// ============ 连接状态 ============
async function testConnection() {
    const dot = document.getElementById('connStatus');
    const text = document.getElementById('connText');
    try {
        const resp = await fetch(HEALTH_URL);
        if (!resp.ok) throw new Error('健康检查失败');
    } catch (e) {
        dot.textContent = '🔴'; text.textContent = '未连接';
        return false;
    }

    // 健康检查端点免认证，令牌无效时也会成功；必须再验证一次受保护接口
    const token = localStorage.getItem('api_token');
    if (!token) {
        dot.textContent = '🟡'; text.textContent = '未设置令牌';
        return false;
    }

    try {
        const probe = await fetch(`${API_BASE}/stats`, { headers: { 'Authorization': `Bearer ${token}` } });
        if (probe.ok) {
            dot.textContent = '🟢'; text.textContent = '已连接';
            dot.style.color = 'var(--success)';
            return true;
        }
        dot.textContent = '🟡';
        text.textContent = probe.status === 401 ? '令牌无效' : `异常 ${probe.status}`;
        return false;
    } catch (e) {
        dot.textContent = '🔴'; text.textContent = '未连接';
        return false;
    }
}

// ============ 标签页切换 ============
document.querySelectorAll('.tab').forEach(tab => {
    tab.addEventListener('click', () => {
        document.querySelectorAll('.tab').forEach(t => t.classList.remove('active'));
        document.querySelectorAll('.tab-content').forEach(c => c.classList.remove('active'));
        tab.classList.add('active');
        document.getElementById('tab-' + tab.dataset.tab).classList.add('active');
        // 切换到对应标签时加载数据
        if (tab.dataset.tab === 'browse') loadFileList();
        else if (tab.dataset.tab === 'stats') loadStats();
        else if (tab.dataset.tab === 'trash') loadTrash();
    });
});

// ============ 文件浏览 ============
let currentPath = '';
let currentPage = 1;

async function loadFileList(path, page) {
    if (path !== undefined) currentPath = path || '';
    if (page !== undefined) currentPage = page || 1;

    const recursive = document.getElementById('recursiveToggle').checked;
    try {
        const url = `${API_BASE}/list?path=${encodeURIComponent(currentPath)}&recursive=${recursive}&page=${currentPage}&pageSize=50`;
        const resp = await apiRequest(url);
        const data = await resp.json();
        renderFileTable(data);
        renderBreadcrumb();
    } catch (e) {
        document.getElementById('fileTableBody').innerHTML =
            `<tr><td colspan="5" class="empty-msg">加载失败: ${e.message}</td></tr>`;
    }
}

function renderBreadcrumb() {
    const bc = document.getElementById('breadcrumb');
    const parts = currentPath ? currentPath.split('/').filter(p => p) : [];
    let html = '<span class="crumb" data-path="">📁 根目录</span>';
    let buildPath = '';
    parts.forEach((part, i) => {
        buildPath += (i ? '/' : '') + part;
        // 文本与属性都要转义：目录名可能包含引号或尖括号（存储型 XSS 入口）
        html += `<span class="crumb-sep">/</span><span class="crumb" data-path="${escapeAttr(buildPath)}">${escHtml(part)}</span>`;
    });
    bc.innerHTML = html;
    bc.querySelectorAll('.crumb').forEach(el => {
        el.addEventListener('click', () => loadFileList(el.dataset.path, 1));
    });
}

/**
 * 服务端以 UTC（ISO 8601 带 Z）下发时间，统一按本地时区展示。
 * 旧版本服务端返回无时区标记的字符串，new Date() 会按本地时间解析，此处保持兼容。
 */
function fmtTime(value) {
    if (!value) return '';
    const d = new Date(value);
    if (isNaN(d.getTime())) return value;
    return d.toLocaleString('zh-CN', { hour12: false });
}

function formatSize(bytes) {
    if (bytes === 0) return '-';
    if (bytes < 1024) return bytes + ' B';
    if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + ' KB';
    if (bytes < 1024 * 1024 * 1024) return (bytes / (1024 * 1024)).toFixed(1) + ' MB';
    return (bytes / (1024 * 1024 * 1024)).toFixed(2) + ' GB';
}

function renderFileTable(data) {
    const tbody = document.getElementById('fileTableBody');
    if (!data.items || data.items.length === 0) {
        tbody.innerHTML = '<tr><td colspan="5" class="empty-msg">目录为空</td></tr>';
        document.getElementById('browsePager').innerHTML = '';
        return;
    }

    // 分别列出目录和文件
    const dirs = data.items.filter(f => f.isDirectory);
    const files = data.items.filter(f => !f.isDirectory);
    const sorted = [...dirs, ...files];

    tbody.innerHTML = sorted.map(f => {
        const icon = f.isDirectory ? '📁' : getFileIcon(f.name);
        if (f.isDirectory) {
            const cleanPath = f.path.endsWith('/') ? f.path.slice(0, -1) : f.path;
            return `<tr>
                <td></td>
                <td><span class="dir-link" data-path="${escapeAttr(cleanPath)}">${icon} ${escHtml(f.name)}/</span></td>
                <td class="size-col">-</td>
                <td class="time-col">${fmtTime(f.lastWriteTimeUtc)}</td>
                <td></td>
            </tr>`;
        }
        return `<tr>
            <td><input type="checkbox" class="file-check" data-path="${escapeAttr(f.path)}"></td>
            <td>${icon} ${escHtml(f.name)}</td>
            <td class="size-col">${formatSize(f.sizeBytes)}</td>
            <td class="time-col">${fmtTime(f.lastWriteTimeUtc)}</td>
            <td class="action-col">
                <button class="btn btn-sm btn-outline preview-btn" data-path="${escapeAttr(f.path)}">预览</button>
                <button class="btn btn-sm btn-outline download-btn" data-path="${escapeAttr(f.path)}">下载</button>
                <button class="btn btn-sm btn-danger delete-btn" data-path="${escapeAttr(f.path)}" data-name="${escapeAttr(f.name)}">删除</button>
            </td>
        </tr>`;
    }).join('');

    // 目录点击事件
    tbody.querySelectorAll('.dir-link').forEach(el => {
        el.addEventListener('click', () => loadFileList(el.dataset.path, 1));
    });
    // 操作按钮事件
    tbody.querySelectorAll('.preview-btn').forEach(el => {
        el.addEventListener('click', () => previewFile(el.dataset.path));
    });
    tbody.querySelectorAll('.download-btn').forEach(el => {
        el.addEventListener('click', () => downloadFile(el.dataset.path));
    });
    tbody.querySelectorAll('.delete-btn').forEach(el => {
        el.addEventListener('click', () => deleteFile(el.dataset.path, el.dataset.name));
    });

    // 分页
    renderPager('browsePager', data.total, data.page, data.pageSize, (p) => loadFileList(currentPath, p));
}

function renderPager(id, total, page, pageSize, callback) {
    const totalPages = Math.max(1, Math.ceil(total / pageSize));
    if (totalPages <= 1) { document.getElementById(id).innerHTML = ''; return; }
    let html = `<span>共 ${total} 项</span>`;
    if (page > 1) html += `<button class="btn btn-sm btn-outline" data-page="${page-1}">上一页</button>`;
    html += `<span>${page} / ${totalPages}</span>`;
    if (page < totalPages) html += `<button class="btn btn-sm btn-outline" data-page="${page+1}">下一页</button>`;
    document.getElementById(id).innerHTML = html;
    document.getElementById(id).querySelectorAll('button').forEach(b => {
        b.addEventListener('click', () => callback(parseInt(b.dataset.page)));
    });
}

function getFileIcon(name) {
    const ext = (name || '').split('.').pop().toLowerCase();
    const map = {
        jpg: '🖼️', jpeg: '🖼️', png: '🖼️', gif: '🖼️', bmp: '🖼️', svg: '🖼️', webp: '🖼️',
        mp4: '🎬', avi: '🎬', mkv: '🎬', mov: '🎬', wmv: '🎬',
        mp3: '🎵', wav: '🎵', flac: '🎵', aac: '🎵',
        pdf: '📕', doc: '📘', docx: '📘', xls: '📗', xlsx: '📗', ppt: '📙', pptx: '📙',
        zip: '📦', rar: '📦', '7z': '📦', tar: '📦', gz: '📦',
        txt: '📄', md: '📄', log: '📄', csv: '📄', json: '📄', xml: '📄',
        html: '🌐', htm: '🌐', css: '🎨', js: '📜', ts: '📜',
        exe: '⚙️', dll: '⚙️', msi: '⚙️',
    };
    return map[ext] || '📄';
}

function escHtml(str) {
    const div = document.createElement('div');
    div.textContent = str == null ? '' : str;
    return div.innerHTML;
}

/**
 * 属性值转义。注意 escHtml 走 textContent→innerHTML，不会转义引号，
 * 直接把它的结果放进 attr="..." 会被 " 闭合属性后注入事件处理器（存储型 XSS）。
 */
function escapeAttr(str) {
    return String(str == null ? '' : str)
        .replace(/&/g, '&amp;')
        .replace(/</g, '&lt;')
        .replace(/>/g, '&gt;')
        .replace(/"/g, '&quot;')
        .replace(/'/g, '&#39;');
}

// ============ 预览/下载/删除 ============
let previewObjectUrl = null;

function releasePreviewObjectUrl() {
    if (previewObjectUrl) {
        URL.revokeObjectURL(previewObjectUrl);
        previewObjectUrl = null;
    }
}

async function previewFile(path) {
    const modal = document.getElementById('previewModal');
    const title = document.getElementById('previewTitle');
    const info = document.getElementById('previewInfo');
    const code = document.getElementById('previewContent');
    const img = document.getElementById('previewImage');
    const binary = document.getElementById('previewBinary');

    title.textContent = path;
    releasePreviewObjectUrl();
    img.removeAttribute('src');
    code.style.display = 'none';
    img.style.display = 'none';
    binary.style.display = 'none';
    modal.style.display = 'flex';

    const ext = (path.split('.').pop() || '').toLowerCase();
    const textExts = ['txt', 'md', 'log', 'csv', 'json', 'xml', 'html', 'htm', 'css', 'js', 'ts', 'py', 'cs', 'java', 'cpp', 'c', 'h', 'yaml', 'yml', 'ini', 'cfg', 'conf', 'sh', 'bat', 'ps1', 'sql'];
    const imgExts = ['jpg', 'jpeg', 'png', 'gif', 'bmp', 'svg', 'webp', 'ico'];

    try {
        const url = `${API_BASE}/download?path=${encodeURIComponent(path)}`;
        const token = getToken();
        const resp = await fetch(url, { headers: { 'Authorization': `Bearer ${token}` } });
        if (!resp.ok) throw new Error(`下载失败 (HTTP ${resp.status})`);

        const contentLength = resp.headers.get('Content-Length') || '?';
        info.innerHTML = `<span>大小: ${formatSize(parseInt(contentLength) || 0)}</span>`;

        if (imgExts.includes(ext)) {
            const blob = await resp.blob();
            previewObjectUrl = URL.createObjectURL(blob);
            img.src = previewObjectUrl;
            img.style.display = 'block';
        } else if (textExts.includes(ext) && (parseInt(contentLength) || 0) < 1024 * 1024) {
            const text = await resp.text();
            code.textContent = text;
            code.style.display = 'block';
        } else {
            binary.style.display = 'block';
            document.getElementById('downloadBtn').onclick = () => downloadFile(path);
        }
    } catch (e) {
        info.innerHTML = `<span style="color:red">错误: ${escHtml(e.message)}</span>`;
    }
}

function downloadFile(path) {
    const token = getToken();
    const url = `${API_BASE}/download?path=${encodeURIComponent(path)}`;
    // 通过 fetch 方式带 token 下载
    fetch(url, { headers: { 'Authorization': `Bearer ${token}` } })
        .then(r => {
            if (!r.ok) throw new Error(`HTTP ${r.status}`);
            return r.blob();
        })
        .then(blob => {
            const objUrl = URL.createObjectURL(blob);
            const a = document.createElement('a');
            a.href = objUrl;
            a.download = path.split('/').pop();
            a.style.display = 'none';
            document.body.appendChild(a);
            a.click();
            document.body.removeChild(a);
            URL.revokeObjectURL(objUrl);
        })
        .catch(e => alert('下载失败: ' + e.message));
}

async function deleteFile(path, name) {
    if (!confirm(`确定删除 "${name}" 吗？此操作不可撤销！`)) return;
    try {
        const url = `${API_BASE}/file?path=${encodeURIComponent(path)}`;
        await apiRequest(url, { method: 'DELETE' });
        alert('删除成功');
        loadFileList();
    } catch (e) {
        alert('删除失败: ' + e.message);
    }
}

// 弹窗关闭
document.getElementById('modalClose').addEventListener('click', () => {
    document.getElementById('previewModal').style.display = 'none';
    releasePreviewObjectUrl();
});
document.getElementById('previewModal').addEventListener('click', (e) => {
    if (e.target.id === 'previewModal') {
        e.target.style.display = 'none';
        releasePreviewObjectUrl();
    }
});

// ============ 文件上传 ============
const dropZone = document.getElementById('dropZone');
const uploadFileInput = document.getElementById('uploadFileInput');
const uploadPath = document.getElementById('uploadPath');
let selectedUploadFile = null;

dropZone.addEventListener('click', () => uploadFileInput.click());
uploadFileInput.addEventListener('change', (e) => {
    selectedUploadFile = e.target.files[0];
    if (selectedUploadFile) {
        document.getElementById('dropFileInfo').textContent =
            `${selectedUploadFile.name} (${formatSize(selectedUploadFile.size)})`;
        document.getElementById('uploadBtn').disabled = false;
    }
});

dropZone.addEventListener('dragover', (e) => { e.preventDefault(); dropZone.classList.add('drag-over'); });
dropZone.addEventListener('dragleave', () => dropZone.classList.remove('drag-over'));
dropZone.addEventListener('drop', (e) => {
    e.preventDefault();
    dropZone.classList.remove('drag-over');
    selectedUploadFile = e.dataTransfer.files[0];
    if (selectedUploadFile) {
        document.getElementById('dropFileInfo').textContent =
            `${selectedUploadFile.name} (${formatSize(selectedUploadFile.size)})`;
        document.getElementById('uploadBtn').disabled = false;
        if (!uploadPath.value) uploadPath.value = selectedUploadFile.name;
    }
});

document.getElementById('uploadBtn').addEventListener('click', async () => {
    const path = uploadPath.value.trim();
    if (!path) { alert('请输入目标路径'); return; }
    if (!selectedUploadFile) { alert('请选择文件'); return; }

    const btn = document.getElementById('uploadBtn');
    const prog = document.getElementById('uploadProgress');
    btn.disabled = true;
    prog.textContent = '上传中...';
    try {
        const url = `${API_BASE}/file?path=${encodeURIComponent(path)}`;
        await apiRequest(url, { method: 'PUT', body: selectedUploadFile });
        prog.textContent = '上传成功！';
        alert('上传成功');
        uploadPath.value = '';
        selectedUploadFile = null;
        uploadFileInput.value = '';
        document.getElementById('dropFileInfo').textContent = '';
    } catch (e) {
        prog.textContent = `上传失败: ${e.message}`;
    } finally {
        btn.disabled = !selectedUploadFile;
    }
});

// ============ 分块上传 ============
document.getElementById('chunkFileInput').addEventListener('change', (e) => {
    document.getElementById('chunkUploadBtn').disabled = !e.target.files.length;
});

document.getElementById('chunkUploadBtn').addEventListener('click', async () => {
    const path = document.getElementById('chunkPath').value.trim();
    const file = document.getElementById('chunkFileInput').files[0];
    const chunkSizeMB = parseFloat(document.getElementById('chunkSizeMB').value);
    if (!path) { alert('请输入目标路径'); return; }
    if (!file) { alert('请选择文件'); return; }
    if (!isFinite(chunkSizeMB) || chunkSizeMB <= 0) { alert('分块大小必须是大于 0 的数字'); return; }

    const btn = document.getElementById('chunkUploadBtn');
    const prog = document.getElementById('chunkProgress');
    btn.disabled = true;
    prog.textContent = '准备中...';

    try {
        const chunkSize = chunkSizeMB * 1024 * 1024;
        const totalChunks = Math.ceil(file.size / chunkSize);

        // 查询已上传分块
        let uploaded = new Set();
        try {
            const resp = await apiRequest(`${API_BASE}/chunk-status?path=${encodeURIComponent(path)}`);
            uploaded = new Set(await resp.json());
        } catch (e) { /* 忽略，按全量上传处理 */ }

        for (let i = 0; i < totalChunks; i++) {
            if (uploaded.has(i)) {
                prog.textContent = `分块 ${i + 1}/${totalChunks} 已存在，跳过...`;
                continue;
            }
            const start = i * chunkSize;
            const end = Math.min(start + chunkSize, file.size);
            const chunk = file.slice(start, end);
            const chunkUrl = `${API_BASE}/chunk?path=${encodeURIComponent(path)}&index=${i}&total=${totalChunks}`;
            await apiRequest(chunkUrl, {
                method: 'PUT',
                body: chunk,
                headers: { 'Content-Type': 'application/octet-stream' }
            });
            prog.textContent = `上传分块 ${i + 1}/${totalChunks} 完成`;
        }

        prog.textContent = '正在合并文件...';
        const mergeUrl = `${API_BASE}/merge?path=${encodeURIComponent(path)}&total=${totalChunks}`;
        await apiRequest(mergeUrl, { method: 'POST' });
        prog.textContent = '分块上传完成！';
        alert('分块上传并合并成功');
    } catch (e) {
        prog.textContent = `分块上传失败: ${e.message}`;
    } finally {
        // 原实现失败时会跳过按钮恢复，导致按钮永久禁用
        btn.disabled = false;
    }
});

// ============ 文件搜索 ============
let searchPage = 1;
let lastSearchParams = null;

document.getElementById('searchBtn').addEventListener('click', () => doSearch(1));

document.getElementById('searchKeyword').addEventListener('keydown', (e) => {
    if (e.key === 'Enter') doSearch(1);
});

async function doSearch(page) {
    const keyword = document.getElementById('searchKeyword').value.trim();
    const extension = document.getElementById('searchExt').value.trim();
    const startDate = document.getElementById('searchStart').value;
    const endDate = document.getElementById('searchEnd').value;

    lastSearchParams = { keyword, extension, startDate, endDate };
    searchPage = page;

    try {
        const params = new URLSearchParams({ keyword, extension, recursive: 'true', page, pageSize: '50' });
        if (startDate) params.set('startDate', startDate);
        if (endDate) params.set('endDate', endDate);

        const url = `${API_BASE}/search?${params.toString()}`;
        const resp = await apiRequest(url);
        const data = await resp.json();

        document.getElementById('searchResults').style.display = data.items && data.items.length ? '' : 'none';
        const tbody = document.getElementById('searchTableBody');
        tbody.innerHTML = (data.items || []).map(f => `
            <tr>
                <td>${getFileIcon(f.name)} ${escHtml(f.name)}</td>
                <td style="font-size:12px;color:var(--text-muted)">${escHtml(f.path)}</td>
                <td style="text-align:right">${formatSize(f.sizeBytes)}</td>
                <td style="font-size:13px;color:var(--text-muted)">${fmtTime(f.lastWriteTimeUtc)}</td>
                <td class="action-col">
                    <button class="btn btn-sm btn-outline preview-btn" data-path="${escapeAttr(f.path)}">预览</button>
                    <button class="btn btn-sm btn-outline download-btn" data-path="${escapeAttr(f.path)}">下载</button>
                </td>
            </tr>
        `).join('') || '<tr><td colspan="5" class="empty-msg">未找到匹配文件</td></tr>';

        tbody.querySelectorAll('.preview-btn').forEach(el => {
            el.addEventListener('click', () => previewFile(el.dataset.path));
        });
        tbody.querySelectorAll('.download-btn').forEach(el => {
            el.addEventListener('click', () => downloadFile(el.dataset.path));
        });

        renderPager('searchPager', data.total, data.page, data.pageSize, doSearch);
    } catch (e) {
        document.getElementById('searchTableBody').innerHTML =
            `<tr><td colspan="5" class="empty-msg">搜索失败: ${e.message}</td></tr>`;
        document.getElementById('searchResults').style.display = '';
    }
}

// ============ 存储统计 ============
async function loadStats() {
    try {
        const resp = await apiRequest(`${API_BASE}/stats`);
        const data = await resp.json();
        document.getElementById('statFiles').textContent = (data.totalFiles || 0).toLocaleString();
        document.getElementById('statSize').textContent =
            data.totalSizeMB ? data.totalSizeMB + ' MB' : formatSize(data.totalSizeBytes || 0);
        document.getElementById('statFree').textContent =
            data.availableDiskMB ? data.availableDiskMB + ' MB' : '-';
        const totalDiskMB = data.totalDiskMB || 0;
        const usedDiskMB = totalDiskMB - (data.availableDiskMB || 0);
        const pct = totalDiskMB > 0 ? ((usedDiskMB / totalDiskMB) * 100).toFixed(1) : 0;
        document.getElementById('statUsage').textContent = pct + '%';
        document.getElementById('statChunks').textContent = (data.pendingChunks || 0).toLocaleString();
    } catch (e) {
        console.error('获取统计失败:', e);
    }
}

document.getElementById('cleanupBtn').addEventListener('click', async () => {
    const msg = document.getElementById('cleanupMsg');
    msg.textContent = '清理中...';
    try {
        const resp = await apiRequest(`${API_BASE}/cleanup?hoursOld=24`, { method: 'POST' });
        const data = await resp.json();
        msg.textContent = `清理完成，移除了 ${data.cleanedChunks || 0} 个过期分块`;
    } catch (e) {
        msg.textContent = `清理失败: ${e.message}`;
    }
});

// ============ 批量打包下载 ============
async function downloadZip() {
    const checked = [...document.querySelectorAll('.file-check:checked')].map(el => el.dataset.path);
    if (checked.length === 0) {
        alert('请先勾选要打包下载的文件');
        return;
    }
    try {
        const resp = await apiRequest(`${API_BASE}/download-zip`, {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ paths: checked })
        });
        const blob = await resp.blob();
        const a = document.createElement('a');
        a.href = URL.createObjectURL(blob);
        a.download = `批量下载_${new Date().toISOString().slice(0, 19).replace(/[:T]/g, '')}.zip`;
        a.click();
        URL.revokeObjectURL(a.href);
    } catch (e) {
        alert('打包下载失败: ' + e.message);
    }
}

// ============ 回收站 ============
async function loadTrash() {
    const tbody = document.getElementById('trashTableBody');
    tbody.innerHTML = '<tr><td colspan="5" class="empty-msg">加载中...</td></tr>';
    try {
        const resp = await apiRequest(`${API_BASE}/trash`);
        const data = await resp.json();
        renderTrashTable(data.items || []);
    } catch (e) {
        tbody.innerHTML = `<tr><td colspan="5" class="empty-msg">加载失败: ${e.message}</td></tr>`;
    }
}

function renderTrashTable(items) {
    const tbody = document.getElementById('trashTableBody');
    if (!items.length) {
        tbody.innerHTML = '<tr><td colspan="5" class="empty-msg">回收站为空</td></tr>';
        return;
    }
    tbody.innerHTML = items.map(f => {
        const original = f.path.replace(/^\.trash\//, '');
        return `<tr>
            <td>${getFileIcon(f.name)} ${escHtml(f.name)}</td>
            <td style="font-size:12px;color:var(--text-muted)">${escHtml(original)}</td>
            <td class="size-col">${formatSize(f.sizeBytes)}</td>
            <td class="time-col">${fmtTime(f.lastWriteTimeUtc)}</td>
            <td class="action-col">
                <button class="btn btn-sm btn-outline restore-btn" data-path="${escapeAttr(f.path)}">恢复</button>
                <button class="btn btn-sm btn-danger trash-del-btn" data-path="${escapeAttr(f.path)}">彻底删除</button>
            </td>
        </tr>`;
    }).join('');

    tbody.querySelectorAll('.restore-btn').forEach(el => {
        el.addEventListener('click', () => restoreFile(el.dataset.path));
    });
    tbody.querySelectorAll('.trash-del-btn').forEach(el => {
        el.addEventListener('click', () => permanentlyDelete(el.dataset.path));
    });
}

async function restoreFile(trashPath) {
    if (!confirm('恢复该文件到原位置？')) return;
    try {
        const resp = await apiRequest(`${API_BASE}/restore?path=${encodeURIComponent(trashPath)}`, { method: 'POST' });
        const data = await resp.json();
        document.getElementById('trashMsg').textContent = data.message || '已恢复';
        loadTrash();
    } catch (e) {
        alert('恢复失败: ' + e.message);
    }
}

async function permanentlyDelete(trashPath) {
    if (!confirm('彻底删除后不可恢复，确定？')) return;
    try {
        await apiRequest(`${API_BASE}/file?path=${encodeURIComponent(trashPath)}`, { method: 'DELETE' });
        loadTrash();
    } catch (e) {
        alert('删除失败: ' + e.message);
    }
}

async function clearTrash() {
    if (!confirm('确定清空回收站？此操作不可恢复！')) return;
    try {
        const resp = await apiRequest(`${API_BASE}/trash-clear`, { method: 'POST' });
        const data = await resp.json();
        document.getElementById('trashMsg').textContent = `已清理 ${data.clearedFiles || 0} 个文件`;
        loadTrash();
    } catch (e) {
        alert('清空失败: ' + e.message);
    }
}

// ============ 初始化 ============
document.getElementById('connBtn').addEventListener('click', testConnection);
document.getElementById('tokenBtn').addEventListener('click', setToken);
document.getElementById('refreshBtn').addEventListener('click', () => loadFileList());
document.getElementById('recursiveToggle').addEventListener('change', () => loadFileList());
document.getElementById('zipDownloadBtn').addEventListener('click', downloadZip);
document.getElementById('checkAll').addEventListener('change', (e) => {
    document.querySelectorAll('.file-check').forEach(cb => cb.checked = e.target.checked);
});
document.getElementById('trashRefreshBtn').addEventListener('click', loadTrash);
document.getElementById('trashClearBtn').addEventListener('click', clearTrash);

// 初始加载
(async () => {
    const ok = await testConnection();
    if (ok) { loadFileList(); loadStats(); }
})();
)USBCWEB";

} // namespace usbcopy::server::web
