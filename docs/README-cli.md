# echo-win32-cli

与 GUI 共用 `echo_core`/`echo_platform`；控制台子系统，UTF-8 输出（`WriteFile` 写字节）；不初始化托盘/窗口/D2D。

## 命令

```text
echo-win32-cli doctor                        # 离线只读：配置、目录、端点摘要、Key 状态、词表、热键
echo-win32-cli history [--all]               # 离线只读：默认最近 20 条，--all 全部
echo-win32-cli polish [--translate] [--app <名称>] <文本>   # 显式联网：只输出最终文本到 stdout
echo-win32-cli replay [--fast] [--no-polish | --translate] [--verbose] [--save-history | --no-history] <wav|pcm>
echo-win32-cli help | --help | -h
```

退出码：0 成功；1 已发起但失败/IO/配置解析错误；2 用法错误（未知命令、缺参、互斥选项、多余参数）。

## 已验证行为（2026-12-20，隔离目录）

- `doctor` 在全新目录：输出默认值、Key 未配置、词表“尚未创建”，不创建任何文件/目录，退出 0。
- `history` 在空历史：输出“暂无历史记录”，不创建目录，退出 0。
- `--help`/无参：输出用法退出 0；未知命令、缺文本、`--no-polish --translate` 冲突：退出 2。
- `replay` 与 `polish` 已实现，尚未在打包后做专门的在线/假服务验收（单测覆盖 core 规则）。

## 隔离说明

- `replay` 默认不写历史；`--save-history` 才把 pending WAV 与历史记录写入 `ECHO_CONFIG_DIR`。
- `polish` 不写历史与剪贴板。
