# M0 报告：原生 Win32 原型与预算门禁（echo-win32）

时间：2026-12-20。范围：`echo-win32/` 新目录；未修改 `echo-win/`（Rust + Rune 版）。

## 已完成原型

- 工具链：VS Build Tools 2022 17.14（MSVC v143 14.44）+ Windows SDK 10.0.26100 自带 CMake + “Visual Studio 17 2022” 生成器；Release `/MT /O2` + LTCG。没有单独安装 CMake/vcpkg/Rust。
- 源码规模（非正式 SLOC）：`src/core` 7 文件、`src/platform` 2 文件、`src/ui` 2 文件、`src/app/main.cpp`、`src/cli/main.cpp`；第三方仅 yyjson、utf8proc（tests: doctest）。
- 原型覆盖：hidden host、托盘 + 动态菜单 + 最近记录、单实例互斥体、`RegisterHotKey`、胶囊分层窗口（Direct2D 软件渲染到 WIC PBGRA + DirectWrite + `UpdateLayeredWindow`）、`WM_NCHITTEST` 点击穿透、`WM_MOUSEACTIVATE`、WASAPI 共享采集、静音 journal、剪贴板快照/恢复/排除格式、ForegroundWatcher、UIPI 检查、SendInput、WinHTTP WebSocket ASR、WinHTTP SSE LLM、WAV/历史原子提交、CLI。
- 端到端：`tests/e2e_smoke.py`（本地假 WS ASR + 假 SSE LLM）——合成音频 → 中文整理 → 历史 `completed` + 迁移 `recordings/<uuid>.wav`，进程退出 0（`docs/evidence/e2e-smoke.txt`）；15 个 doctest case / 110 断言全绿。

## 资源门禁结果（详见 `docs/resource-evidence.md`）

| 项 | 实测 | 预算 | 判定 |
| --- | ---: | ---: | --- |
| exe | 1.04 MiB（最终构建 1.14 MiB） | ≤ 5 MiB | 通过 |
| 启动隐藏 WS | 13.32 MB | ≤ 15 MiB | 通过 |
| 录音/胶囊可见 WS | 25.15 MB | ≤ 45 MiB | 通过 |
| 隐藏后空闲 WS | 21.32 MB | ≤ 20 MiB | **未通过（+1.3MB）** |
| GPU 设备 | 0 / 0 | 0 | 通过 |
| 冷启动到就绪 | ~0.12 s | ≤ 1 s | 通过 |

## Go / No-Go

- **产品确认（2026-12-20）**：用户明确表示“可以接受，请继续”，接受隐藏后 21–22 MB 空闲 WS 偏差并继续实现。
- 结论：**继续（Go，含已接受偏差）**。体积、启动、活动内存、GPU、冷启动均远好于 Rust + Rune 版并满足预算；隐藏后空闲 WS 超预算 1.3 MB（共享 DLL 页），私有字节仅 4.3 MB。按规划“不达标不宣称达标”，记录为已知偏差；是否接受 21–22 MB 空闲 WS 或继续优化，待产品确认。
- 去 Rune 换原生 Win32 的方向经实测成立：exe 约 1/32、显示胶囊并录音时工作集约 −84%、无 GPU 设备。
- 后续：补齐真实 ASR/LLM 联调、真实麦克风、剪贴板/UIPI/点击穿透真机矩阵、未实现的规格项（见 `acceptance-win32.md` 未完成表）。
