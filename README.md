# Echo for Windows（原生 Win32 版 / `echo-win32`）

[![License: MITNC-1.0](https://img.shields.io/badge/License-MITNC--1.0-red.svg)](LICENSE)

**Echo for Windows** 是一个常驻系统托盘的中文语音听写工具：按热键开始/停止录音，实时语音识别（ASR）转写，再由兼容 OpenAI 接口的 LLM 整理成通顺中文或直接输出英文译文；结果在条件允许时自动粘贴到原输入窗口，并在粘贴后恢复原剪贴板内容。录音期间，在鼠标所在显示器底部显示一个不抢焦点的胶囊浮层：随音量由右向左滚动的波形、模式标识、计时与取消按钮。

本目录 `echo-win32/` 是**原生 Win32 实现**：C++20 + Win32 + Direct2D（软件渲染）+ DirectWrite + WIC + WASAPI + WinHTTP。单文件绿色运行：`echo-win32.exe` 约 1.1 MiB，静态 CRT（`/MT`），仅依赖系统 DLL；不依赖 .NET、WebView2、VC++ Redistributable 或其他运行时，也不使用 GPU 设备。

- 版本：**1.2.1**
- 状态：**已通过人工最终验收（2026-12-20）**；未签名，不提供安装器或自动更新。

实测资源（Release，Windows 11）：exe 约 1.1 MiB；启动隐藏工作集 13.4 MB；录音并显示胶囊 25.0 MB；隐藏后空闲 21.2 MB（私有字节约 4.2 MB，其余为共享系统 DLL 页）；GPU 计数 0/0；冷启动约 0.1 s。隐藏后工作集较 ≤20 MiB 的规划目标高约 1.2 MB，已确认接受。详见 `docs/resource-evidence.md`。

## 功能特性

- **托盘与菜单**：`Shell_NotifyIconW` 图标 + 动态菜单：开始听写（中文整理）、开始英文直译、结束并整理/翻译、取消、默认输出为英文（仅本次运行、仅内存）、最近记录（最多 20 条，每条子菜单：复制偏好文本 / 复制原文 / 重新润色 / 临时翻译为英文 / 定位 WAV）、重新加载配置与热键、录音时静音外放、开机自动启动、打开配置 / 词表 / 数据目录、麦克风隐私设置、版本、退出；监听 `TaskbarCreated` 在 Explorer 重启后重建图标。
- **全局热键**：`RegisterHotKey` + `MOD_NOREPEAT`，默认 `Win+Alt+E` 中文整理、`Win+Shift+E` 英文直译；会话期临时注册 Esc 取消（被占用则忽略）。“重新加载配置与热键”在空闲时重读 `config.json` 并事务化重注册（失败保留旧键并提示）。
- **胶囊浮层**：`WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST` + `UpdateLayeredWindow`；Direct2D 软件渲染到 WIC PBGRA 位图、DirectWrite 排版；仅取消按钮命中，其余区域 `HTTRANSPARENT` 穿透，`WM_MOUSEACTIVATE` 返回 `MA_NOACTIVATE` 不抢焦点；按鼠标所在屏幕工作区底部居中并随 Per-Monitor V2 DPI 缩放。
  - 录音态：红点 + 48 点滚动心电仪式波形（按实时音量渲染）；英文直译态带 `EN` 徽标；
  - 波形：`WaveformMeter` 每 20 ms 做 RMS → dBFS（-48..-8 dBFS 映射 0..1，attack 0.55 / release 0.14）→ 幅度历史 `WaveformTrace`；最新采样在最右端，逐格向左滚动，相位随时间推进形成由右向左流动的心电仪式轨迹，静音时回到中线；
  - 整理/直译阶段显示“正在整理…/正在直译…”与计时；提示/错误以居中文本显示，2.6 秒后自动收起。
- **会话管线**：就绪检查 → WASAPI 共享采集（16 kHz / mono / PCM16）或合成源 → WAV 增量写入 `recordings/pending/` → WinHTTP WebSocket 实时 ASR（断线按 300/600/900 ms 退避重连、重发 `session.update`）→ 原文先落盘历史 → WinHTTP SSE LLM 整理/直译（≥1800 字自动分段、最多 3 路并发、按原索引合并；短句同应用注入最近 2 条历史；可取消）→ 安全输出 → 干净完成写 `.promoting` 标记迁移 `recordings/`。
- **剪贴板与安全输出**：粘贴前备份剪贴板（文本及 HTML/RTF/DIB/HDROP 等常见格式，带 Win+V / 云同步排除格式）；写剪贴板后与 `SendInput` 前两次复核前台目标与 UIPI 完整性；目标为管理员窗口或已切换时只复制并提示；等待修饰键释放（≤500 ms）再发送干净的 Ctrl+V；粘贴后按 `pasteRestoreDelayMs` 恢复原剪贴板（`clipboardRestoreMode`: `strict` / `best_effort` / `off`）；快照缓冲 `SecureZeroMemory` 清零。
- **麦克风与静音**：`muteBackgroundAudio` 先写 `state/mute-journal.json` 再静音默认外放端点；停止/取消/失败时恢复（尊重用户中途手动改静音）；启动时恢复上次未清理的静音；`interactionSounds` 可开启开始/停止/取消系统提示音（默认关闭）；麦克风不可用时提示并提供 `ms-settings:privacy-microphone` 入口。
- **数据与恢复**：历史 `history/entries.jsonl`（原子替换 + 跨进程 `LockFileEx`）；启动时恢复未完成迁移（`.promoting` 标记，依据历史对齐 pending/正式目录）；`keepAudioRecordings` 配额清理最旧且未被历史引用的 WAV。
- **CLI**：`echo-win32-cli.exe doctor | history | polish [--translate] [--app <名称>] <文本> | replay [--fast] [--no-polish | --translate] [--verbose] [--save-history | --no-history] <wav|pcm> | help`，与 GUI 共用核心库，退出码 0/1/2；默认只读/隔离语义见 `docs/README-cli.md`。

## 目录结构

```text
echo-win32/
├─ CMakeLists.txt / CMakePresets.json / config.example.json
├─ src/
│  ├─ core/      纯逻辑：config、vocab、prompt/chunk、SSE/ASR 状态机、LLM 请求、history/WAV、session 状态机、波形计量、脱敏
│  ├─ platform/  WinHTTP/WebSocket、WASAPI、静音恢复、剪贴板、前台目标、UIPI、SendInput、自启
│  ├─ ui/        胶囊分层窗口、Direct2D 软件渲染 + DirectWrite、命中测试、托盘图标
│  ├─ app/       wWinMain、托盘/热键/菜单、会话控制器、端到端管线
│  └─ cli/       echo-win32-cli（doctor / history / polish / replay）
├─ third_party/  yyjson、utf8proc、doctest（源码 vendor + 许可证）
├─ assets/prompts/  Echo v1.2.1 Prompt 资产（含 manifest 与 SHA-256 校验）
├─ tests/        test_main.cpp（doctest 单测）、fake_services.py、e2e_smoke.py、e2e_matrix.py、cli_matrix.py、capture_capsule.py、long_session.py
├─ scripts/      build.ps1、measure-resources.ps1、package-release.ps1、smoke.ps1、gen_icon.py
├─ packaging/    echo.rc、echo.manifest、echo.ico
├─ .github/workflows/ci.yml
├─ dist/         echo-win32-1.2.1-win-x64.zip（及 .sha256）
└─ docs/         架构 / 构建 / 协议 / 平台 / 配置 / 数据与隐私 / CLI / 验收 / 资源证据 / 发布评审
```

## 构建

需要 Visual Studio Build Tools 2022（MSVC v143）+ Windows SDK 10.0.26100（使用 Build Tools 自带的 CMake 与 Visual Studio 生成器即可，无需额外安装或 vcpkg）。

```powershell
cd echo-win32
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build.ps1 -Config Release -Test
# 或直接：
$cmake = '<BuildTools>\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
& $cmake -S . -B build -G 'Visual Studio 17 2022' -A x64
& $cmake --build build --config Release
.\build\Release\echo_win32_tests.exe
```

产物：`build\Release\echo-win32.exe`（约 1.1 MiB，静态 CRT，仅依赖系统 DLL）、`build\Release\echo-win32-cli.exe`、`build\Release\echo_win32_tests.exe`。详细说明见 `docs/build.md`。

## 快速开始

1. 运行 `echo-win32.exe`：驻留系统托盘（Win11 可能位于托盘溢出区；右键菜单可用）。首次启动在数据目录生成 `config.json` 与 `vocab.txt`，并显示托盘引导提示。
2. 提供 Key：通过环境变量 `DASHSCOPE_API_KEY`（阿里云百炼实时 ASR）与 `OLLAMA_API_KEY`（默认 LLM 端点；可改为任意 OpenAI 兼容端点与模型），或编辑数据目录中的 `config.json`（字段说明见 `docs/configuration.md`，示例见 `config.example.json`）。
3. 按 `Win+Alt+E` 开始中文听写，再按一次停止并整理；按 `Win+Shift+E` 开始/停止英文直译。Esc 或点击胶囊取消按钮可取消当前会话。
4. 若首次录音提示麦克风不可用，请允许桌面应用访问麦克风（托盘菜单“麦克风隐私设置”可直达系统设置）。
5. 最近记录子菜单可对历史条目复制偏好文本/复制原文/重新润色/临时翻译/定位 WAV；托盘“退出”优雅停止当前采集并释放热键与托盘图标。

## 配置与数据

- 默认数据目录：`%LOCALAPPDATA%\Echo\`；环境变量 `ECHO_CONFIG_DIR` 可覆盖。
- 文件：`config.json`、`vocab.txt`、`history/entries.jsonl`、`recordings/*.wav`、`recordings/pending/*.wav`、`state/mute-journal.json`、`logs/echo-YYYYMMDD.log`。
- 默认热键：`Win+Alt+E`（中文整理）、`Win+Shift+E`（英文直译）；修改 `config.json` 后从托盘菜单“重新加载配置与热键”生效（会话中拒绝重载，配置非法则不应用并提示）。
- 词表：`vocab.txt` 中“错误写法 => 正确写法”用于 Prompt 与热词；修改后下一次会话生效。
- 诊断环境变量：`ECHO_APP_AUDIO=synthetic`（合成 16 kHz 音频源，无需麦克风）、`ECHO_APP_COPY_ONLY=1`（不发送 Ctrl+V，只复制）、`ECHO_APP_STDIN=1`（stdin 接收 start/start-en/stop/cancel/status/quit）、`ECHO_APP_QUIT_AFTER_SECS=<n>`、`ECHO_APP_MUTEX`（覆盖单实例互斥体名，测试时与运行中实例隔离）、`ECHO_APP_LOG`（保留，当前日志固定写入数据目录 `logs/`）。

## 测试与证据

- 单测（doctest，20 cases / 155 assertions）：`.\build\Release\echo_win32_tests.exe`（或 `ctest --test-dir build -C Release`）。
- 本地假服务端到端（无需网络/真实 Key）：`python tests\e2e_matrix.py`（18 项：中文整理、英文直译、LLM 失败回退、录音取消、长稿并发合并、长稿中段失败整次回退、ASR 断线重连、LLM 关闭仅原文、历史/WAV 归位等）；`python tests\cli_matrix.py`（8 项：`polish`/`--translate`/`replay` 与隔离语义）；`python tests\e2e_smoke.py`。
- 视觉回归：`python tests\capture_capsule.py [--mute] [--mode start-en] [--toast]` 抓取胶囊截图到 `docs/evidence/`（纯白背景隔离，仅输出胶囊本体 + 白边，不含桌面内容；需要 Pillow、tkinter 与交互桌面）。
- 稳定性与资源：`python tests\long_session.py --seconds 180`（合成音频长会话采样）、`scripts\measure-resources.ps1`（工作集/私有字节/GPU/冷启动）。
- 打包与冒烟：`scripts\package-release.ps1` → `dist\echo-win32-1.2.1-win-x64.zip`（含 exe×2、README、LICENSE、第三方声明、用户文档、`SHA256SUMS.txt`；旁车 `.sha256`）；`scripts\smoke.ps1` 校验解压包 `--version` / `doctor` / `history`。
- CI：`.github/workflows/ci.yml`（构建、ctest、e2e 矩阵、CLI 矩阵、打包、冒烟、依赖白名单）；已在 GitHub Actions（`windows-2022`）实际运行全绿。

完整验收记录（截图、资源复测、跨版本数据读取、日志脱敏抽查等）见 `docs/acceptance-win32.md` 与 `docs/evidence/`。

## 已知限制

- 未签名；仅提供绿色 zip，无安装器与自动更新。
- 隐藏后空闲 Working Set 约 21.2 MB，略高于 ≤20 MiB 的规划目标（产品已确认接受；私有字节约 4.2 MB，其余为共享系统 DLL 页）。
- ASR 断线重连仅重发仍在本地队列中的分片，不重发“已发出但服务端未确认”的分片；320,000 B 出站队列溢出时丢弃最旧分片并给出转写可能不完整的告警。
- 配置热重载由托盘菜单“重新加载配置与热键”手动触发，不自动监视 `config.json` 文件变化。
- 自动粘贴仅在目标窗口未变、非管理员窗口、剪贴板完整备份（`strict` 模式）等条件满足时执行，否则降级为复制并提示；剪贴板读写未使用独立 STA 线程/看门狗，`strict` 模式下无法完整备份的剪贴板不会自动粘贴。
- 英文直译失败时不回退中文原文（原文保留在历史与 pending WAV，可稍后重试/临时翻译）；中文整理失败按 `fallbackToRawOnPolishError` 决定回退原文或保留原文待重试。
- `ECHO_APP_LOG` 目前为预留变量；日志固定写入数据目录 `logs/`（单文件 5 MB × 5 轮转，字段脱敏）。
- 剪贴板恢复在部分 UWP/管理员窗口或特殊剪贴板格式下可能不完整；此类目标会按 UIPI/完整性检查降级为只复制。

## 延伸文档

- `docs/build.md` 构建与测试命令
- `docs/architecture.md` 模块、线程与所有权
- `docs/protocol-notes.md` ASR/LLM 协议、重连与分段
- `docs/platform-notes.md` Win32/WASAPI/剪贴板/UIPI/波形实现说明
- `docs/configuration.md` 配置字段与热重载
- `docs/data-and-privacy.md` 数据目录、历史/WAV 与恢复
- `docs/privacy.md` 数据流与隐私边界
- `docs/README-cli.md` CLI 用法
- `docs/acceptance-win32.md` 验收记录与证据
- `docs/resource-evidence.md` 资源预算实测
- `docs/m0-report.md` M0 原型与预算门禁记录
- `docs/release-review.md` 发布评审与剩余项
- `docs/manual-acceptance-checklist.md` 人工验收清单（已通过）

## 许可

本项目原创部分采用 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)（source-available，非 OSI 开源许可），Copyright (c) 2026 Echo Windows contributors。第三方组件（yyjson、utf8proc、doctest）仍适用其原有许可证，详见 `THIRD_PARTY_NOTICES.md` 与 `third_party/*/LICENSE*`。

## 原版

产品概念与交互源自 macOS 原版 Echo（[robbin/echo](https://github.com/robbin/echo)，MIT）。`echo-win32/` 是在沿用原版 Prompt 资产、数据文件格式与使用习惯的前提下独立完成的原生 Win32 重写。本实现不是 Echo 官方 Windows 版。
