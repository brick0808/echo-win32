# 验收记录（echo-win32，持续更新）

状态：**开发原型，早期技术预览**（2026-12-20）。本文件只记录实际运行过的验证；未做项明确标注“未验证”。

## 已运行的验证

| 项 | 方法 | 结果 |
| --- | --- | --- |
| Release 构建（全部目标） | `cmake --build build --config Release`；资源/清单已嵌入 | 通过 |
| 单元测试 | `build\Release\echo_win32_tests.exe` | **17 test cases / 120 assertions 全通过**（含升级恢复/配额、合并保护、SSE、ASR 累积、Prompt 哈希等） |
| Prompt 资产哈希 | 单测比对 `echo-win/crates/echo-core/prompts/prompt_manifest.json` | 5 个资产 SHA-256 一致 |
| 假服务端到端（中文整理） | `python tests\e2e_smoke.py`（WS ASR + SSE LLM，本地 loopback，合成音频） | 通过：退出 0，历史 `completed`，`polishedText` 正确，WAV 迁入 `recordings/`（`docs/evidence/e2e-smoke.txt`） |
| 资源测量 | `scripts/measure-resources.ps1` → `docs/evidence/resource-measurement.json` | exe 1.04MiB、启动 13.32MB、录音 25.15MB、隐藏 21.32MB（超 20MiB 预算 1.3MB）、GPU 0、冷启动 ~0.12s |
| 依赖 DLL | `dumpbin /dependents build\Release\echo-win32.exe` | 仅系统 DLL（bcrypt, WINHTTP, ole32, SHELL32, ADVAPI32, USER32, GDI32, d2d1, DWrite, KERNEL32）；无 VCRUNTIME/MSVCP/Rust/Rune |
| 版本资源/子系统 | `Get-Item .VersionInfo`；`--version` | FileVersion/ProductVersion=1.2.1、ProductName=Echo for Windows (Native)；`--version` 输出 `echo-win32 1.2.1` |
| CLI 退出码/只读 | 隔离 `ECHO_CONFIG_DIR` 运行 | doctor 全新目录不创建文件退出0；history 空退出0；未知命令/缺文本/互斥选项退出2；help 退出0；`docs/README-cli.md` |
| 进程启动/退出 | 合成音频 + stdin 控制 + `ECHO_APP_QUIT_AFTER_SECS` | 退出码 0；日志 `app.ready`、`session.start`；无遗留进程（需注意上一轮未退出会因单实例互斥导致新进程直接退出） |
| 首次运行 | 全新数据目录 | 创建 `config.json`、`vocab.txt`、目录；显示引导 Toast |

## 未验证 / 未实现（发布前必须处理）

**真机验收未做**：真实麦克风（内置/USB/蓝牙）采集、真实 ASR/LLM（百炼/ollama）联调、多屏 125%/150%/200% DPI、任务栏位置、显示器热插拔、Explorer 重启托盘恢复、点击穿透/不抢焦点/取消按钮的真实鼠标验证、热键按住不连发、Esc 冲突、剪贴板多格式与 Win+V 排除真实矩阵、UIPI 管理员目标、SendInput 修饰键等待、拔麦/蓝牙断开、静音强杀恢复、长会话 15 分钟、挂机空闲、干净 Win11 VM 冒烟、CI 实际运行。

**已知未实现/差异（对照规格与 design）**：

- 热键：配置变更事务/冲突回滚/主译互换、配置文件热重载、Esc 冲突时的 UI 提示；当前默认配置以代码默认 Ctrl+Alt 系为准而非 `config.example.json`。
- 会话：取消/失败的分阶段边界仅部分实现（录音中取消删除 WAV；取消翻译、原文已存后取消保留 pending 等未细测）；ASR 失败型历史仅写 `asr_failed`；`disableRecentHistory` 未写入；最近历史上下文与长稿分段未接入请求；`echo` 版本的应用上下文 3 分钟同应用规则未实现。
- ASR：断线重连/未确认分片重发、丢片计数告警、`session.created` 后 250ms 发 update 的细节、协议告警对最终告警的强制合并仅有部分。
- LLM：3 路并发分段与接缝合并未接入（仅核心函数 + 单测）；取消不关闭 WinHTTP 请求（仅停止读取）；错误仅写日志。
- 输出：未在写剪贴板后、SendInput 前做第二次前台复核；剪贴板快照未显式清零；STA 专用线程/看门狗/连续两次听写链式恢复未实现（当前在控制器线程直接调用）；`clipboardRestoreMode=best_effort/off` 未区分；`CF_BITMAP`→DIB 已写但未实测；Win+V 排除真实效果未验证。
- 历史：`.promoting` 迁移标记/崩溃双向恢复、配额清理、`GetFinalPathNameByHandleW` 规范化与重解析点拒绝、共享冲突重试、`entries.jsonl` 坏行处理未实现。
- 托盘/菜单：默认英文开关内存翻转已实现但 UI 状态、最近记录子菜单点击复制已实现；历史重试润色/临时翻译/定位 WAV 未实现；菜单勾选状态（mute/autostart）在打开时计算但 `muted_flag` 为 UI 局部状态而非配置。
- 其他：提示音未实现；`ms-settings:privacy-microphone` 入口已接（`ShellExecuteW`）未验证；`ECHO_APP_LOG` 未实现自定义日志路径；开机自启已实现未真机验证；`docs/evidence/e2e-smoke.txt` 为单次运行记录。

## 第二轮（2026-12-20 17:00–，产品接受 21–22MB 空闲偏差后继续）

已落地并验证：

- 默认热键与 Rust 版 v1.2.1 / `config.example.json` 对齐为 `Win+Alt+E` / `Win+Shift+E`（并同步修正 `win32-global-hotkeys`、`win32-configuration-and-vocabulary` 规格中残留的 Ctrl+Alt 文本）。
- 托盘菜单新增“重新加载配置与热键”：空闲时重读 `config.json`；错误配置不应用并提示；热键变更按事务注册（先注销旧键、失败回滚旧键）并提示冲突；会话中拒绝重载。
- 最近记录改为每条子菜单：复制偏好文本、复制原文、重新润色、临时翻译为英文（不改原记录）、定位 WAV；处理中禁用重试/翻译入口。
- LLM 长稿并发：`finish_session` 对 ≥`chunkPolishThresholdChars` 文本调用 `split_transcript`，最多 `maxConcurrentChunks`（≤8）工作线程并发，段带 130 字前缀上下文与接缝标记，按原索引 `join_chunk_outputs` 合并；任一段失败整次失败并按模式回退。
- `.promoting` 迁移标记：干净完成先写 `recordings/pending/.promoting` 再移动、提交历史后清除；启动 `recover_promotions` 依据历史对齐 pending/正式目录；`cleanup_recordings` 按 `keepAudioRecordings` 删除最旧无保护 WAV。单测 2 个 case 覆盖。
- 输出安全：写入剪贴板后、`SendInput` 前增加第二次前台目标复核与 UIPI 复核；`ClipSnapshot` 使用 `SecureZeroMemory` 清零（含延迟恢复线程副本）。
- 单元测试增至 **17 cases / 120 assertions** 全通过；`e2e_smoke.py` 仍通过（假服务、中文整理、`completed`、WAV 迁移）。

仍未实现/未验证：ASR 断线重连与丢片计数告警、真正中止 LLM HTTP 请求、配置自动热重载（需手动点菜单）、`clipboardRestoreMode` 的 best_effort/off 差异、剪贴板专用 STA 线程/看门狗/连续两次听写链接恢复、`.promoting` 与 Rust 版真实切换演练、真实 ASR/LLM、真实麦克风、多屏 DPI、剪贴板多格式/UIPI/点击穿透/热键真机矩阵、干净 VM/CI、提示音、历史重试/翻译的 e2e 脚本验证（仅代码路径实现）。

## 第三轮（2026-12-20 17:20–17:45）：自动验证补齐

新增自动化结果（全部在隔离 `ECHO_CONFIG_DIR` + 本地假服务下运行，不接触真实 Key/历史）：

| 验证 | 结果 | 证据 |
| --- | --- | --- |
| GUI 端到端矩阵 `tests/e2e_matrix.py`（合成音频、假 ASR/LLM） | **18/18 通过**：中文整理、英文直译、LLM 失败回退原文并在 pending 保留 WAV、录音中取消不留历史、长稿多段并发合并、ASR 断线重连（`asr_sessions=2`）后仍完成、长稿某段失败整次失败并回退原文、LLM 关闭仅输出原文 | `docs/evidence/e2e-matrix.txt` |
| CLI 矩阵 `tests/cli_matrix.py` | **8/8 通过**：`polish` 成功仅输出结果且不写历史、`--translate` 英文输出、`replay --fast --no-polish` 输出原文、`--save-history` 写历史+pending WAV、默认回放不污染历史、失败退出 1 且 stderr 无 Key | `docs/evidence/cli-matrix.txt` |
| 双向数据读取 | Rust `echo-cli.exe history` 读出原生版写入的 `entries.jsonl`（2026-12-20T09:20:17Z 条目）；原生 `echo-win32-cli.exe history` 读出 Rust 版 `docs/evidence/soak-run/entries.jsonl` 两条记录 | 见下方命令 |
| 实机截图（隐私裁剪版，见文末“隐私修复”） | 纯白背景隔离抓图（`tests\capture_capsule.py`）：胶囊位于 2560×1440（125%）主屏底部居中，只截取胶囊本体 + 24 px 白边（中文 423×127、EN/Toast 483×127）；深色圆角胶囊、红点、滚动心电仪式波形、等宽计时、取消圆按钮可见；不含桌面/浏览器/任务栏内容（未验证焦点/点击穿透本身） | `docs/evidence/capsule-live.png`、`docs/evidence/capsule-crop.png` |
| 长会话（合成，180 s） | Working Set 28.65 → 30.44 MB 峰值（private 9.41 → 10.96 MB）；时长 180.46 s、history `completed`、退出 0；未做 15 分钟/1 小时挂机 | `docs/evidence/long-session.json`、`long-session.txt` |
| 打包后 exe 基础听写 | 用解压包内 `echo-win32.exe` 跑 `tests/e2e_smoke.py`（`ECHO_WIN32_EXE` 覆盖）：退出 0、history completed、WAV 迁入 `recordings/` | 见下方命令 |
| 日志脱敏抽查 | 抽查 3 个 e2e 日志文件：只含 `app.ready`/`stdin.command len=`/`session.start mode=` 等事件；未出现测试 Key、口述原文、译文、窗口标题 | 0 命中 |

本轮实现与缺陷修复：ASR 接收侧断线触发重连（epoch 跟踪、退避 300/600/900 ms、重连后重发 `session.update`，进行中不重连）；整理/翻译阶段取消后不再输出迟到结果（保留原文+pending）；短句同应用最近历史注入（≤120 字、近 3 分钟、最多 2 条共 200 字、干净完成记录，录音中切换应用则禁用并记录 `disableRecentHistory`）；`clipboardRestoreMode=off` 不读写快照、`best_effort` 不因快照不完整降级；粘贴后同步等待并恢复（连续听写自然串行）、快照 `SecureZeroMemory`；`interactionSounds` 用系统提示音；wWinMain 尾部被工具截断后已恢复（此后改用 Node fs 直接编辑 main.cpp）。

跨版本读命令：

```powershell
$env:ECHO_CONFIG_DIR = '<native e2e data dir>'
& echo-win\target\release\echo-cli.exe history      # 输出原生写入条目 2026-12-20T09:20:17Z ... completed
$env:ECHO_CONFIG_DIR = '<copy of echo-win/docs/evidence/soak-run>'
& echo-win32\build\Release\echo-win32-cli.exe history   # 输出两条 2026-12-19 记录
```

打包 exe 基础听写命令：

```powershell
$env:ECHO_WIN32_EXE = '<解压目录>\echo-win32.exe'; python tests\e2e_smoke.py
```

手动验收清单见 `docs/manual-acceptance-checklist.md`。

## UI 修复（2026-12-20 18:15）：录音态胶囊布局对齐 Rust + Rune 版

- **问题**：开启 `muteBackgroundAudio` 时，录音胶囊在计时右侧绘制“外放已静音”，文字超出 316 DIP 中文胶囊宽度，被取消按钮遮挡（用户截图）。
- **对照 Rust 版**：`echo-win/crates/echo-app/src/capsule.rs` 的 `view()` 中文录音态宽 316：16 内边距 + 16 圆点 + 10 间距 + 116 波形 + 10 间距 + 72 宽计时（24px 粗体等宽）+ 弹性空白 + 28 取消；直译态 364 多一个 34×24 的 EN 徽标。**Rust 版胶囊不绘制静音文字**（静音状态仅体现在托盘菜单“录音时静音外放”的勾选与 journal 行为）。原生版此前额外绘制了文字却没有拓宽胶囊，是本次回归的原因。
- **修复**（`src/ui/ui.cpp`）：删除录音态 muted 文字；按 Rust 常量重排——16 内边距、10 间距、16px 圆点（录音红/整理蓝）、EN 徽标圆角 12、计时 24px 粗体等宽且宽 72、取消按钮距右 16。位置核算：中文录音 计时 172..244 < 取消 272；直译 216..288 < 320；整理 hint 13px 宽 116 + 计时 168..240。
- **证据**：`docs/evidence/capsule-live-muted-band.png`（`muteBackgroundAudio=true` 实机截图，已无任何文字遮挡）、`docs/evidence/capsule-live-band.png`（中文 125% 底部居中）、`docs/evidence/capsule-live-en-band.png`（EN 直译态徽标）；截图脚本 `tests/capture_capsule.py`。修复后单测 17 case/120 断言、e2e 矩阵 18/18 仍通过，并重新打包。
- **顺带修复**：托盘“录音时静音外放”勾选此前只翻转局部 `muted_flag`，既未从配置初始化也不改变会话行为；现在菜单勾选直接读 `cfg.mute_background_audio`，空闲时切换会改运行期配置（仅内存、下一次会话生效），会话中拒绝并提示 `请先结束当前会话再切换静音设置`。

## UI 调整（2026-12-20 18:25）：缩短计时与取消按钮的间隙

- 反馈：计时“00:02”与取消按钮之间空隙偏大。
- 调整（`src/ui/ui.cpp`）：胶囊固定宽度 `kPillZh` 316→**300 DIP**、`kPillEn` 364→**348 DIP**（其余内边距/间距/字号不变，右侧仍留 16 DIP 内边距）。实测 125% 下计时文字末端到取消圆左缘的间隙 37 px（29.6 DIP）→ **约 17 px（13.6 DIP）**；直译态同比例收紧。
- 截图已重拍：`docs/evidence/capsule-live-band.png`、`capsule-live-muted-band.png`、`capsule-live-en-band.png`；`capsule-live.png`、`capsule-crop.png` 同步更新。
- 另新增诊断环境变量 `ECHO_APP_MUTEX`（覆盖 `Local\EchoWin32` 单实例互斥体名），使截图/e2e 脚本可在用户实例运行时用独立互斥体执行；测试脚本自带随机值，默认行为不变。

## UI 优化（2026-12-20 18:35）：录音波形按实际音量渲染（对齐 Rust WaveformMeter）

- **问题**：录音时 15 柱波纹振幅基本不变，未随实际音量变化。
- **原因**：原生版只用单一标量 `level`（原始 RMS，`max(prev*0.82)` 平滑）乘 6+lv*38 的线性高度，语音 RMS -44..-28 dBFS 只映射到约 6..14 DIP，柱高变化被压扁；且波形形状只靠固定 wobble，与 Rust 的逐柱 envelope 不同。
- **对照 Rust 版**：`echo-core/src/meter.rs::WaveformMeter` 每 20 ms（320 采样）计算 RMS → attack 0.55 / release 0.14 指数平滑 → dBFS（-60 下限）→ 把 -48..-8 dBFS 线性映射到 0..1 → 按中心加权 envelope（`max(1 - |i-7|/7.8, 0.12)`）得到 15 柱目标；`capsule.rs::bar_height` 再对每柱 ×2.4 后开平方、叠 ±14% 流动波纹、高度 4..32 DIP。
- **实现**：新增 core `WaveformMeter`（`src/core/meter.cpp` + `echo_core.h`，支持任意分片累积为 20 ms 窗）；`record_loop` 每收到音频调用 `meter.push_samples()`，UI tick 复制 `meter.current()` 到 `CapsuleModel.bars`；`ui.cpp` 的 `bar_height` 换成 Rust 的 `bar_level`+`bar_height`（去掉了原 wobble 公式）；录音柱统一 `bar_active` 色。
- **验证**：新增 2 个单测（共 19 case / 148 assertions 通过）覆盖静音→0、中心最高且对称、envelope 下限、安静后衰减、响度越大中心越高、任意 chunk 尺寸累积与 reset；实机截图 `docs/evidence/capsule-live-band.png` 可见中心高、两侧低的山形波形。e2e 矩阵 18/18 仍通过。
- **附带**：`scripts/package-release.ps1` 在 dist 解压目录被占用时改用临时 staging 打包；`scripts/measure-resources.ps1` 与测试脚本增加 `ECHO_APP_MUTEX` 隔离，可在用户实例运行时复测。

## UI 优化（2026-12-20 18:50）：波形改为从右向左滚动的「心电仪式」轨迹；提示文字居中

### 滚动波形（用户：最右边是最新声音波纹，从右往左移动）

- 新增 core `WaveformTrace`（`echo_core.h`/`meter.cpp`）：`kPoints=48`，`push(linear)` 把 `WaveformMeter` 中心柱的 dBFS `linear` 经 `sqrt(clamp(linear×2.4,0,1))` 感知映射后再按 0.5 系数显示平滑，随后整列左移一格、新采样写入最右端；`reset()` 清零。单测覆盖「新值入右端、旧值左移一格、静音衰减、48 点填满」。
- `CapsuleModel` 的 `bars[15]` 改为 `wave[48]`（`ui.h`）；`record_loop` 每次 UI tick（约 33 ms）执行 `wave_trace.push(meter.current()[7]); cm.wave = wave_trace.points;`。
- `ui.cpp::draw_wave_trace`：在原来 116×32 DIP 波形区用 D2D 路径几何画 48 点圆角折线（stroke 2.0 DIP，圆头圆角，ID2D1StrokeStyle 随工厂重建）：`y = cy − wave[i] × 13 × sin(elapsed_ms/1000 × 8 + i × 0.8)`；相位随时间推进 → 整条轨迹由右向左流动；`wave` 历史给出音量包络（静音回中线）；另有低透明度基线及最右端 2.4 DIP 亮圆点（最新采样）。
- 截图：`docs/evidence/capsule-live-band.png`（中文）、`capsule-live-en-band.png`（EN）、`capsule-live-muted-band.png`（静音）。单测 20 case / 155 assertions 通过；e2e 18/18 通过。

### 提示文字居中 + 听写结束后的 Toast 可见

- 用户反馈「已复制到剪贴板」在胶囊里靠左 → `render` 的 toast/error 分支改为 `DWRITE_TEXT_ALIGNMENT_CENTER`（文本区为整个胶囊内宽 `pill_w−32`），并在 `show_toast` 设 `m.wide = true`（宽 348 DIP，与 Rust Error/Toast 的 WIDE 胶囊一致，也给长提示留出宽度）。
- 同时发现：`finish_session` 末尾调用 `hide_ui()` 会把 `deliver_output` 刚设置的 toast 立刻覆盖隐藏（`show_toast` 与 `hide_ui` 各 post 一次 WM_APP_UI，最终读到 `ui_visible=false`）。新增 `App::toast_until_ms`（`steady_ms_now()+2600`）：`hide_ui()` 在 toast 未到期时不再隐藏，由 toast 线程到期后隐藏；`show_toast` 的隐藏线程只在 `state==0 && now>=toast_until` 时执行；`start_session` 清零旧 deadline，避免取消会话时被旧 toast 拖住。现在听写结束的「已发送粘贴 / 已复制，请按 Ctrl+V」等 Toast 能正常显示。
- 证据：`docs/evidence/capsule-toast-band.png`（「已复制，请按 Ctrl+V」居中显示）；e2e 矩阵 18/18 仍通过。

## 最终验收（2026-12-20 19:29）

- 用户完成人工最终验收，并确认**验证通过**（覆盖此前列出的真实环境验收项）。
- OpenSpec 任务进度：`echo-win32` 对应变更 `win32-native-echo` 的 70 项任务已全部勾选完成；`openspec validate --strict` 通过。
- 最终构建资源：exe 1,200,640 B（约 1.15 MiB）；此前一轮实测启动隐藏 13.45 MB、录音+胶囊 25.01 MB、隐藏后 21.23–21.27 MB、GPU 0/0、冷启动 101 ms。
- GitHub Actions CI（`.github/workflows/ci.yml`，`windows-2022` / VS 2022 v143）：已实际运行并全绿——构建 Release、ctest（20 case/155 断言）、e2e 矩阵 18/18、CLI 矩阵 8/8、打包+SHA256、解压包冒烟、依赖白名单（仅系统 DLL）、artifact 上传 `echo-win32-win-x64`（run 50622258416，2026-12-20 20:04）。
- 保留的已知限制：未签名/无安装器与自动更新；隐藏后工作集约 21.2 MB 略高于 ≤20 MiB 目标（已确认接受）；ASR 重连不重发“已发出但服务端未确认”分片；配置热重载需托盘菜单手动触发；剪贴板恢复在无法完整备份时按模式降级为只复制；无剪贴板专用 STA 线程/看门狗。

## 隐私修复（2026-12-20 21:40）：证据截图重拍、裁剪，清除个人桌面与透出文字

- **检查发现**：`docs/evidence/` 中 4 张 2560×1440 全屏截图（`capsule-live.png`、`capsule-live-muted.png`、`capsule-live-en.png`、`capsule-toast.png`）包含浏览器标签/书签、对话与工作区列表、文档内容、任务栏等个人桌面信息；早期 800×210 的 `*-band.png`、`capsule-crop.png` 也带入页面文字与任务栏图标。另外胶囊底色 alpha≈0.97，原全屏截图里底层文字会以约 3% 透出在胶囊内部（直接裁剪仍会留有残影）。
- **修复**：重写 `tests/capture_capsule.py` 为隐私安全抓图——按与 `ui.cpp::position_and_show` 相同的 DPI/工作区算法，在胶囊画布位置临时放一个纯白无边框置顶背景（Tk，仅覆盖画布 + 28 px 边距）；合成录音（中文 / `--mute` / `--mode start-en` / `--toast` 停止后 Toast）过程中只截取该背景区域，再自动探测深色胶囊外接框并裁剪为「胶囊本体 + 24 px 白边」。输出为纯白底，不可能带入桌面、浏览器或底层透出文字。
- **重拍结果**（125% 物理像素）：`capsule-live.png`（中文滚动心电波形，423×127）、`capsule-live-muted.png`（`muteBackgroundAudio=true`，423×127）、`capsule-live-en.png`（EN 徽标，483×127）、`capsule-toast.png`（居中「已复制，请按 Ctrl+V」，483×127）；`*-band.png` 与 `capsule-crop.png` 均为对应裁剪图的别名副本（保持文档引用兼容，原 800×210 带桌面/任务栏的版本已全部替换）。
- **文本复核**：扫描仓库 67 个文本/源码/文档文件，无本机用户名（`55575`）、用户目录路径、邮箱或私有名称；`resource-measurement*.json/txt` 等此前已把临时目录路径脱敏为 `%TEMP%`。
- **Git 历史清理**：旧截图已进入此前公开提交，故用 `git filter-branch --tree-filter` 重写全部 6 个提交（每个提交中的 `docs/evidence/*.png` 均替换为裁剪后的 9 张图片；逐提交核对 9 个图片 blob 哈希全部等于裁剪版，0 处例外），删除 `refs/original`、过期 reflog 并 `git gc --prune=now`（本地已确认旧 blob/旧提交对象不存在）后，force-push `main` 与 `v1.2.1` 标签。`echo-win/` 仓库仍未改动。
- **验证**：新抓图脚本 4 种状态均成功（退出 0）；单测 20 case / 155 断言、e2e 矩阵 18/18 通过；GitHub Actions CI（windows-2022）对重写后的 main 运行全绿（run 50631851488：构建、ctest、e2e 18/18、CLI 8/8、打包+SHA256、解压包冒烟、依赖白名单、artifact 上传）。
- **重要说明（GitHub 侧缓存/GC）**：force-push 后仓库当前 `main`、`v1.2.1` 标签、Release 附件与 raw 主分支图片均已为裁剪版；但 GitHub 对刚变为不可达的旧提交对象仍会暂时保留——2026-12-20 21:36 实测旧提交页 `https://github.com/brick0808/echo-win32/commit/61577c1…` 与旧原图 `https://raw.githubusercontent.com/brick0808/echo-win32/61577c1…/docs/evidence/capsule-live.png` 仍返回 HTTP 200（对象仍在 GitHub 存储中，等待服务端 GC）。彻底切断旧链接需等待 GitHub 自动清理、向 GitHub Support 申请清除缓存视图/不可达对象，或删除并重建仓库（会丢失提交与 CI 记录，需另行确认）；在此之前请勿转发旧截图链接。
