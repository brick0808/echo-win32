# 平台实现说明（echo-win32）

- **隐藏宿主窗口**：`WS_POPUP | WS_EX_TOOLWINDOW`，不 `ShowWindow`；接收托盘回调、`WM_HOTKEY`、`TaskbarCreated`。
- **托盘**：`Shell_NotifyIconW`（`NOTIFYICON_VERSION_4`）、`NIF_SHOWTIP`、`TaskbarCreated` 重建；动态 `CreatePopupMenu` + `TrackPopupMenuEx`；不弹模态窗口。
- **热键**：`RegisterHotKey` + `MOD_NOREPEAT`；主/译默认 `Win+Alt+E`、`Win+Shift+E`（与 Rust 版 v1.2.1 及 `config.example.json` 对齐）；会话期尝试 `VK_ESCAPE`（被占用则仅记日志）。托盘菜单“重新加载配置与热键”在空闲时事务化重新注册：解析失败/被占用则注销本轮新键并回滚旧键并提示；会话中拒绝重载。主译互换走同一事务。没有自动文件监视热重载。
- **胶囊窗口**：`WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST`，`CreateWindowExW`；`WM_MOUSEACTIVATE → MA_NOACTIVATE`；`WM_NCHITTEST` 仅取消按钮 `HTCLIENT`，其余 `HTTRANSPARENT`；`SetWindowPos(SWP_NOACTIVATE | SWP_SHOWWINDOW)`；全程无 `SetForegroundWindow`。
- **渲染**：`ID2D1Factory` + `CreateWicBitmapRenderTarget`（`GUID_WICPixelFormat32bppPBGRA`）→ `IDWriteFactory` 排版中文/等宽计时 → `IWICBitmap::CopyPixels` 到 DIB → `UpdateLayeredWindow(ULW_ALPHA, AC_SRC_OVER, AC_SRC_ALPHA)`；`D2D1_RENDER_TARGET_TYPE_SOFTWARE`，灰度文字抗锯齿，无 GPU 设备。隐藏时释放 D2D/DWrite/WIC 工厂、RT、位图与 DIB，仅保留窗口句柄。
- **DPI/多屏**：清单声明 Per-Monitor V2；显示时 `GetCursorPos → MonitorFromPoint → GetMonitorInfoW().rcWork` + `GetDpiForMonitor`，按 DPI 缩放 540×100 DIP；未处理显示中 `WM_DPICHANGED` 动态重定位。
- **WASAPI**：`IMMDeviceEnumerator(eCapture, eConsole)` + `IAudioClient` 共享模式、`EVENTCALLBACK | AUTOCONVERTPCM | SRC_DEFAULT_QUALITY`、输出 16 kHz/1ch/16-bit PCM（若无自动转换则初始化失败并报错）。事件驱动循环读 `IAudioCaptureClient`；`AUDCLNT_E_DEVICE_INVALIDATED`/`SERVICE_NOT_RUNNING` 置错误并停止。
- **静音**：`IAudioEndpointVolume`；先 `state/mute-journal.json`（`version/endpoint_id/original_muted/changed_at/pid`）再 `SetMute(TRUE)`；仅处理原本未静音的端点；恢复读取当前状态并写回；启动时 `recover_endpoint_mute_on_startup`。
- **剪贴板**：在调用线程（当前未专用 STA 线程）`OpenClipboard` 重试 8×15ms，分类复制 `CF_UNICODETEXT/CF_TEXT/CF_OEMTEXT/CF_LOCALE/CF_DIB/CF_DIBV5/CF_HDROP` 与自定义 HGLOBAL 格式、`CF_BITMAP` 转 DIB；排除 OLE/owner-display/GDI 句柄类；临时写入附加三排除格式；普通复制不加；恢复前 `GetClipboardSequenceNumber` 校验；敏感快照 `SecureZeroMemory` 尚未显式调用（依赖析构）。
- **前台/目标**：`ForegroundWatcher` 使用 `SetWinEventHook(EVENT_SYSTEM_FOREGROUND, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS)` + 消息循环记录最近非自身/非 shell 窗口；`target_from_hwnd` 记录 HWND、PID、进程创建时间、焦点子窗口、应用名、标题；`same_target` 比较 HWND+PID+创建时间。`deliver_output` 已做两段复核：写剪贴板前一次、等待修饰键松开后发送 `SendInput` 前再一次（不一致或提权则只复制并提示）。
- **UIPI**：`OpenProcessToken(TokenElevation)`；自身未提权且目标已提权 → 仅复制；无法打开进程按提权保守处理。未做完整性 RID 细粒度比较。
- **SendInput**：`wait_modifiers_released(500ms)` 检查 Ctrl/Alt/Shift/Win；四事件 Ctrl↓ V↓ V↑ Ctrl↑；失败补发 V↑/Ctrl↑ 并降级；发送前第二次复核已做。
- **剪贴板清零**：`secure_clear_clipboard_snapshot` 用 `SecureZeroMemory` 清零所有格式缓冲并清空列表；`deliver_output` 以 RAII guard 在返回时清零本地快照。
- **恢复与连续听写**：`deliver_output` 写入临时文本→复核→`SendInput`→同步 `Sleep(pasteRestoreDelayMs)`→序列号仍匹配则恢复→清快照→Toast。因粘贴后同步等待并恢复，连续两次听写按顺序串行（第二次快照在第一次恢复之后）。`clipboardRestoreMode=off` 不读写快照；`best_effort` 在快照不完整时仍尝试粘贴并 best-effort 恢复；`strict` 不完整则只复制。
- **提示音**：`interactionSounds=true` 时用 `PlaySoundW` 系统别名（开始/停止/取消）异步播放；开始音在开始采集后、停止/取消音在恢复外放静音后。默认关闭。
- **自启**：`HKCU\Software\Microsoft\Windows\CurrentVersion\Run` 的 `EchoWin32` 值（引号包裹 exe 全路径）。
- **WinHTTP**：`WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY` 失败回退 `DEFAULT_PROXY`；`WINHTTP_OPTION_REDIRECT_POLICY_NEVER`；TLS 1.2/1.3；超时 15s（连接/发送/接收）。未实现标准代理环境变量解析（HTTPS_PROXY/NO_PROXY）。
- **文件**：历史锁用 `LockFileEx` 独占锁；写同目录临时文件 + `MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH)`；未实现 `GetFinalPathNameByHandleW` 规范化/重解析点拒绝/清理配额。
