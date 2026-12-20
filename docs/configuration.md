# 配置（echo-win32）

配置文件 `%LOCALAPPDATA%\Echo\config.json`（`ECHO_CONFIG_DIR` 覆盖整个数据根），与 Rust + Rune 版同字段。首次运行自动生成默认配置（不覆盖已有文件）。示例见 `config.example.json`。

## 当前已实现的解析字段

| 字段 | 默认 | 说明 |
| --- | --- | --- |
| `asr.endpoint` | 百炼实时端点 | `ws://`/`wss://`；拒绝含用户名密码的 URL |
| `asr.apiKey` / `apiKeyEnv` | 空 / `DASHSCOPE_API_KEY` | 非空内联值优先，其次环境变量 |
| `asr.vadThreshold` / `vadSilenceMs` | 0.2 / 800 | 写入 `session.update.turn_detection` |
| `llm.enabled` | true | 关闭后仅输出 ASR 原文，英文直译不可用 |
| `llm.baseUrl` / `model` | `https://ollama.com/v1` / `deepseek-v4.1-flash` | OpenAI 兼容 `/chat/completions` |
| `llm.headers` | User-Agent、x-opencode-session 模板 | `{version}`、`{sessionId}` 替换 |
| `llm.apiKey` / `apiKeyEnv` | 空 / `OLLAMA_API_KEY` | 同 Key 规则 |
| `llm.disableThinking` / `reasoningEffort` | true / `none` | 厂商字段映射见 protocol-notes |
| `llm.temperature` / `timeoutSeconds` | 0.1 / 120 | 请求体与 WinHTTP 超时 |
| `llm.minCharsToPolish` | 4 | 短于该值的原文跳过中文整理 |
| `llm.sendActiveWindowContext` | true | false 时不发送应用名/标题 |
| `hotkey` / `translateHotkey` | `e` + `win,alt` / `win,shift` | 配置解析与事务化重注册已实现（失败回滚旧键并提示冲突） |
| `historyLimit` / `keepAudioRecordings` | 1000 / 1000 | 已解析；配额清理逻辑尚未实现 |
| `pasteRestoreDelayMs` | 300（最小 80） | 剪贴板恢复延迟 |
| `clipboardRestoreMode` | strict | strict/best_effort/off 已解析；仅 strict 分支用于降级判定 |
| `fallbackToRawOnPolishError` | true | 中文整理失败回退原文 |
| `interactionSounds` | false | 已解析；提示音播放尚未实现 |
| `muteBackgroundAudio` | true | 录音静音外放与 journal 恢复 |

- 配置错误（JSON 语法、字段类型等）→ 整份配置无效，`doctor` 退出 1，GUI 显示错误并不启动会话。
- 默认热键与 `config.example.json`、Rust 版 v1.2.1 一致：`Win+Alt+E` / `Win+Shift+E`（代码 `Config::hotkey` 默认值）。原 `win32-global-hotkeys` 规格中的 `Ctrl+Alt` 系已同步修正为 `Win+Alt` 系。
- 热重载：托盘菜单“重新加载配置与热键”（空闲时可用）会重读 `config.json` 并按事务重新注册热键；配置错误不应用、保留旧有效配置并提示；会话中拒绝重载。没有文件监视自动重载。

## 词表 `vocab.txt`

UTF-8 文本；忽略空行与 `#`、`//` 注释；`错词 -> 正确词`（支持 `=>`、`→`）；按小写去重保序；映射右侧词并入术语。术语注入 ASR `corpus.text`（≤4000 字）与 LLM system 词表段。每次开始会话重新读取；不可读按空词表继续。

## 调试环境变量

`ECHO_CONFIG_DIR`（数据根）、`ECHO_APP_LOG`（保留）、`ECHO_APP_COPY_ONLY=1`、`ECHO_APP_AUDIO=synthetic`、`ECHO_APP_STDIN=1`、`ECHO_APP_QUIT_AFTER_SECS=<n>`、`ECHO_APP_MUTEX`（覆盖 `Local\EchoWin32` 单实例互斥体名，仅测试隔离用）。
