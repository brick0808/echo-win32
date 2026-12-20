# 发布评审（echo-win32）

结论：**通过（Go）— 1.2.1 已通过人工最终验收（2026-12-20），人工验收项由用户确认“验证通过”。**

## 结论依据

- **验收**：用户于 2026-12-20 完成人工最终验收并确认验证通过（真实环境 / 真实 ASR·LLM / 麦克风 / 剪贴板 / 热键 / 多屏等）；OpenSpec 任务 70/70 勾选完成，`openspec validate --strict` 通过。
- **CI**：GitHub Actions workflow（`.github/workflows/ci.yml`，`windows-2022`）实际运行全绿：构建、ctest、e2e 18/18、CLI 8/8、打包、解压包冒烟、依赖白名单、artifact 上传（run 50622258416，2026-12-20）。
- **功能与质量**：单测 20 cases / 155 assertions；GUI 假服务端到端矩阵 18/18；CLI 矩阵 8/8；打包后 exe 冒烟与基础听写通过；跨版本历史读取双向通过；日志脱敏抽查 0 命中；180 秒合成长会话稳定（退出 0、`completed`）。
- **资源**：exe 约 1.15 MiB（1,200,640 B）；启动隐藏 13.45 MB；录音+胶囊 25.01 MB；隐藏后 21.23–21.27 MB（私有约 4.2 MB）；GPU 0/0；冷启动 101 ms。6 项资源预算 5 项达标；隐藏后 WS 超出 ≤20 MiB 约 1.2 MB，**产品已明确接受该偏差**。
- **依赖与交付**：Release 仅依赖系统 DLL（静态 CRT，无 VCRUNTIME/MSVCP/第三方运行时）；仅使用软件渲染无 GPU 设备；资源（图标/版本/清单）已嵌入；产物为绿色 zip（914–922 KB）+ 旁车 `.sha256` + 包内 `SHA256SUMS.txt`。
- **边界**：`echo-win/`（原版）未改动；本轮全部变更位于 `echo-win32/`、`openspec/changes/win32-native-echo/`（及任务勾选）。

## 保留的已知限制（不阻断发布，均已文档化）

1. 未签名；仅绿色 zip，无安装器/自动更新。
2. 隐藏后空闲 WS ≈ 21.2 MB 略高于 ≤20 MiB 规划目标（已接受；私有字节约 4.2 MB）。
3. ASR 重连不重发“已发出但服务端未确认”的分片；队列溢出丢弃最旧分片并告警。
4. 配置热重载由托盘菜单手动触发（不自动监视文件）。
5. 剪贴板读写未用独立 STA 线程/看门狗；`strict` 下无法完整备份时不自动粘贴而只复制。
6. 英文直译失败不回退原文；中文整理失败按配置回退或保留原文。
7. `ECHO_APP_LOG` 为预留变量，日志固定写数据目录 `logs/`。

## 证据索引

- `docs/acceptance-win32.md`：验收记录、UI 迭代与证据（含用户最终验收记录）
- `docs/evidence/`：资源测量 JSON、e2e 矩阵/CLI 矩阵输出、长会话采样、胶囊与 Toast 实机截图
- `docs/resource-evidence.md`、`docs/m0-report.md`：资源与预算门禁
- `docs/release-review.md`：本评审
