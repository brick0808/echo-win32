# 协议说明（echo-win32）

## ASR（WinHTTP WebSocket，DashScope 实时）

- `WinHttpWebSocket::connect`：URL 校验（ws/wss、拒绝凭据）、请求头 `Authorization: Bearer <key>`、`OpenAI-Beta: realtime=v1`、`WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET`、`WinHttpWebSocketCompleteUpgrade`；禁用重定向、TLS1.2+。
- `build_asr_session_update`：`modalities:["text"]`、`input_audio_format:"pcm"`、`sample_rate:16000`、`turn_detection.server_vad`（threshold/silence_duration_ms）、词表非空时 `input_audio_transcription.corpus.text`；不含 `model`/`language`。
- 发送：每 100ms（3,200 B）`input_audio_buffer.append`（base64 PCM16LE）；收尾追加 320ms（10,240 B）零字节 PCM 后发 `session.finish`。
- 接收：`TranscriptAccumulator::apply_event_json` 处理 `conversation.item.input_audio_transcription.text/.delta/.completed`、未知事件忽略、非法 JSON/缺类型/字段类型错误记协议告警；`session.finished` 收尾；`conversation.item.input_audio_transcription.failed`/`error` 记告警。
- 注意：当前发送器在收到 `session.updated` 或发送后 500ms 之前只通过条件变量等待（`ready` 在 receiver 收到 updated 时置位），实现为等待 500ms 超时上限后开始发送；`session.created` 提前 250ms 发 update 的细节未单独实现（直接发 update）。
- 断线重连：发送失败或接收端发现断线（`epoch` 变化判定）会 `try_reconnect()`——关闭旧 WS、按 300/600/900 ms 退避重连最多 3 次、重发 `session.update` 后继续；`finishing` 阶段不重连。e2e 用 `--drop-once-after-append 10` 验证重连（`asr_sessions=2`）后仍完成转写。局限：已发出但服务端未确认的分片不重发（当前只重发仍在队列里的分片），所以断开瞬间可能有少量文本丢失；队列溢出按 320,000B 上限丢最旧分片并计入 `dropped_bytes` 告警。收尾 6s 截止用 `cv.wait_until` 6000ms。

## LLM（WinHTTP SSE）

- `validate_llm_base_url`：仅 http/https、拒绝用户名密码、query、fragment；请求 `{base}/chat/completions`。
- `build_llm_request_body`：`model`、`messages`(system/user)、`temperature`、`stream:true`；Ollama/本地→`reasoning_effort`；DashScope→`enable_thinking`；DeepSeek→`thinking:{type:disabled}` + `reasoning_effort`；不发送 `max_tokens`。
- SSE：`SseLineBuffer` 增量按 LF 分行（去尾随 CR）；`parse_sse_line` 只处理 `data:`；`delta.content`（或 `message.content`）累积；忽略 `reasoning_content`；`[DONE]` 结束；`error`/非允许 `finish_reason` 抛错；`extract_non_sse_content` 处理非流式回退。
- 错误摘要经 `sanitize_diagnostic` 脱敏（Bearer、`sk-`、apiKey/token/password 赋值、URL 凭证/查询串、`<transcript>` 后内容）。
- 长稿分段已接入 `finish_session`：≥`chunkPolishThresholdChars` 时 `split_transcript`，最多 `maxConcurrentChunks` 线程并发（`llm_call`），段带 `preceding_context`/接缝，按原索引 `join_chunk_outputs` 合并；任一段失败整次失败并按模式回退。
- 取消：流式读取中取消标志会停止读取并关闭请求；`finish_session`/`run_retry` 在 `llm_call` 返回后检查取消标志，取消结果不写历史成功稿、不复制、不粘贴（原文已存则保留原文与 pending WAV）。长稿并发时取消只停止新分片、已发出的请求等待返回后整次按取消处理。重试/临时翻译的代码路径无独立 e2e 断言（人工验收清单含最近记录操作）。

## 与 Rust 版的差异（诚实清单）

见 `docs/acceptance-win32.md` 的“未实现/未验证”表：重连、唯一事件 ID 细节、会话时间线、历史重试/临时翻译 UI、长稿并发、剪贴板格式矩阵与 UIPI 细节等。
