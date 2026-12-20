# 数据目录与恢复（echo-win32）

默认数据根 `%LOCALAPPDATA%\Echo\`（`ECHO_CONFIG_DIR` 覆盖）；目录/文件名与 Rust + Rune 版一致：

| 路径 | 内容 |
| --- | --- |
| `config.json` / `vocab.txt` | 配置与个人词表 |
| `history/entries.jsonl` | 每行一条 JSON；UTF-8 无 BOM、LF；新记录在前 |
| `history/entries.jsonl.lock` | `LockFileEx` 跨进程锁 |
| `recordings/pending/<uuid>.wav` | 未完成/失败/带告警/未迁移的录音（16k mono PCM16） |
| `recordings/<uuid>.wav` | 干净完成并成功迁移的录音 |
| `state/mute-journal.json` | 静音恢复日志（`version/endpoint_id/original_muted/changed_at/pid`） |
| `logs/echo-YYYYMMDD.log` | 日志（5MB 轮转，保留至 `.4` 左右） |

## 历史字段

`id`、`createdAt`（UTC ISO8601）、`durationSeconds`、`activeApp`、`rawText`、`polishedText`、`audioPath`、`asrLatencyMs`、`polishLatencyMs`、`status`（`completed`/`raw_saved`/`polish_failed`/`asr_failed`）、`errorMessage`、`asrWarning`、`audioWarning`、`disableRecentHistory`、`outputMode`（`polish`/`translate_to_english`）、`appName`、`windowTitle`。未知字段与未知 `outputMode` 原样往返保留（存于 `extra`）。

## 提交与并发

- `HistoryStore::upsert` 在独占 `entries.jsonl.lock` 内重读盘面、按 `id` 合并、写同目录临时文件后 `MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH)`。
- 合并保护（`merge_entry`）：未知 `outputMode` 不覆盖；同日/成功稿保护；迟到失败不覆盖；警告合并保留；`disableRecentHistory` 保留。单测覆盖未知字段往返、成功稿保护与 4 线程并发提交（4 条均保留）。
- 已实现：干净完成前写 `recordings/pending/.promoting`（内容为会话 ID）→ 移动 → 提交历史 → 清除标记；启动 `recover_promotions` 依据历史中是否存在指向 `recordings/<sid>.wav` 的干净完成记录决定把 WAV 移到正式目录或退回 pending；`cleanup_recordings` 按 `keepAudioRecordings` 删除最旧且未被任何历史记录的 `audioPath` 引用的正式 WAV。单测覆盖。
- 未实现：按创建时间 1000 条截断、`GetFinalPathNameByHandleW` 规范化/重解析点拒绝/共享冲突重试。

## WAV

`WavWriter`：打开时写 44 字节占位头，增量写 PCM，每约 64KB flush，正常停止回写 RIFF/data 大小；异常退出时文件尾按 `size-44` 修复（`repair_wav_header`），16 kHz/mono/PCM16、32,000 B/s。

## 与 Rust + Rune 版共存

- 两个 exe 使用不同单实例名（原生 `Local\EchoWin32`）；请先退出一个再启动另一个。
- 共用数据目录会同时写同一历史文件；`LockFileEx` 可避免同时写坏，但“两版同时读”可能看到短暂旧值；不建议同时运行。
- 原生版写入的 JSONL/WAV 采用兼容格式，理论上可被旧版读取；**双向实际切换演练未做**（见验收表）。
