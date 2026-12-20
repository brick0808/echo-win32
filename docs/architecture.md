# 架构（echo-win32）

## 分层

- `src/core/`：纯逻辑（`echo_core` 静态库）。`config.cpp` 配置/词表/路径；`prompt.cpp` Prompt 与长稿分段；`protocol.cpp` SSE/ASR 负载/转写累积/LLM 请求体；`storage.cpp` 历史 JSONL 合并/锁/WAV；`session.cpp` 会话状态机；`util.cpp` 工具/SHA-256/字素簇/脱敏。除 `util.cpp`/`config.cpp`/`storage.cpp` 使用 Win32/CNG 外其余为可移植 C++。
- `src/platform/`：WinHTTP（同步请求与 WebSocket）、WinHTTP SSE 流、WASAPI 采集、端点静音与 journal、剪贴板 STA 操作、前台目标/完整性检查、`SendInput`、自启、目录/日志、stdout 控制台输出。所有 Win32/COM 调用集中于此。
- `src/ui/`：`CapsuleWindow` 分层窗口（Direct2D + DirectWrite + WIC + `UpdateLayeredWindow`）与托盘图标绘制。
- `src/app/main.cpp`：`wWinMain` 组合根、hidden host window、托盘/菜单、`RegisterHotKey`、`SessionController`（`run_controller` 线程）、录音循环、LLM 输出与安全投递。
- `src/cli/main.cpp`：`echo-win32-cli.exe` 控制台命令，链接同一 `echo_core`/`echo_platform`。

## 线程

- **UI 线程**：消息循环 + 托盘/菜单/热键 + 胶囊渲染（仅可见时 16ms `WM_TIMER`）。通过 `WM_APP_UI` 拉取最新 `CapsuleModel` 快照重绘；不阻塞网络/磁盘。
- **Controller 线程**：`App::run_controller`，接收命令队列；当前会话在 `start_session`/`record_loop`/`finish_session` 中同步推进（控制器线程本身执行整个会话流程；UI 通过原子状态与快照观察）。
- **Audio 线程**（真实麦克风）：WASAPI 事件驱动采集，20ms 回调写有界队列；合成源用独立线程产生 440Hz 正弦 PCM（自动化用）。
- **ASR 线程**（每会话）：`AsrSession::sender`（合并 3,200B 分片、320ms 尾静音、`session.finish`）与 `receiver`（JSON 事件 → `TranscriptAccumulator`），通过互斥/条件变量等待 `session.updated`/`session.finished`，最长 6 秒收尾。
- **LLM 调用**：`llm_call` 通过 WinHTTP 流式读取 SSE；`finish_session` 对长稿（≥`chunkPolishThresholdChars`）按 `split_transcript` 分段后启动最多 `maxConcurrentChunks` 个工作线程并发调用 `llm_call` 并以 `join_chunk_outputs` 合并；短稿在控制器线程内单次调用。`run_retry`（重新润色/临时翻译）也在控制器线程同步执行。
- **配置重载/热键事务**：UI 线程处理 `ID_RELOAD_CONFIG` → `reload_config_and_hotkeys`（仅 `state==0`）：读取配置、`apply_hotkeys_transaction` 注销旧键并注册新键，失败回滚旧键并提示。
- 输出副作用：延迟恢复的剪贴板恢复与 Toast 自动隐藏使用 detached 线程。

## 命令与状态

`Command { Start, StartEn, Stop, Cancel, Shutdown }` 由 UI 线程入队（`App::enqueue`），控制器处理 Start/Shutdown；录音中 `record_loop` 自己从命令队列读取 Stop/Cancel/Shutdown；`cancel_flag` 原子也用于中断 LLM 流。

胶囊模型 `CapsuleModel`：`recording/polishing/translate/error/muted/show_cancel/wide/message/elapsed_ms/wave`；UI 只读快照（`muted` 目前仅保留字段，不再绘制文字——与 Rust 版一致，静音状态在托盘菜单勾选与 journal 中体现）。`wave[48]` 是滚动波形幅度历史（`wave[0]` 最旧在左缘、末尾最新在右缘）：core `WaveformMeter`（20 ms RMS→dBFS，-48..-8 dBFS 映射 0..1，attack 0.55 / release 0.14，中心加权 envelope 下限 0.12）取中心柱 `linear`，经 `WaveformTrace::push`（×2.4 后开平方 + 0.5 显示平滑，全列左移一格、新采样入右端）进入历史；UI 用 `y = cy − amp·13·sin(elapsed_ms/1000·8 + i·0.8)` 连成 48 点圆角折线（2 DIP 描边）+ 淡基线 + 最新点圆点，相位随时间推进形成由右向左流动的心电仪式轨迹。

## 与 Rust + Rune 版的对应

- 同一 `%LOCALAPPDATA%\Echo\` 目录与 `config.json`/`vocab.txt`/`history/entries.jsonl`/`recordings/pending/*.wav`/`state/mute-journal.json`/`logs/echo-YYYYMMDD.log` 文件格式。
- Prompt 资产逐字节复制自 `echo-win/crates/echo-core/prompts/`，单测用 SHA-256 锁定与 manifest 一致；中文整理的 system/user Prompt 规则与词表注入段对齐。
- 本次未改造 `echo-win/`；`openspec/changes/win32-native-echo/` 记录范围与验收目标。
