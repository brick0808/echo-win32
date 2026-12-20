# 隐私与数据流（echo-win32）

- **网络目标**：只连接用户配置的 ASR 端点与 LLM `baseUrl`；无遥测、无崩溃上报、无更新检查。
- **音频**：默认麦克风 PCM 只发往配置的 ASR；不发送给 LLM。`ECHO_APP_AUDIO=synthetic` 仅自动化用。
- **LLM 内容**：口述原文、系统 Prompt、词表、按配置发送的应用名与窗口标题（≤80 字）；不读屏幕/编辑器正文/剪贴板历史。
- **日志**：经 `sanitize_diagnostic` 脱敏（Bearer、`sk-`、`apiKey/token/password` 赋值、实际 Key 替换、URL 去凭据与查询串、`<transcript>` 后截断）；日志只写状态事件与错误摘要，不写转写正文/标题/剪贴板。
- **剪贴板**：仅在输出阶段读取当前剪贴板用于快照恢复；只在内存，不落盘、不写日志、不发网络。快照与文本在释放时由 `std::vector` 析构——**尚未显式 `SecureZeroMemory`**（记录为待办）。
- **静音**：只改原本未静音的默认输出端点，写 `state/mute-journal.json`，恢复后删除；用户中途改变则尊重。
- **证书/代理**：WinHTTP 使用系统 SChannel 与系统证书库；`WINHTTP_OPTION_REDIRECT_POLICY_NEVER` 禁止跨源重定向；当前未解析 `HTTPS_PROXY` 环境变量（使用 WinHTTP 自动代理）。
- **已知缺口**：`model` / `language` 不发送 ✓；`<transcript>` 之前的上游错误正文若不含上述模式仍可能进入 `llm_error_summary` 的 240 字截断（英文错误文本）。
