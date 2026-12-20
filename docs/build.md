# 构建与测试（echo-win32）

## 环境

- Windows 11 x64；Visual Studio Build Tools 2022 17.14（MSVC v143 14.44）+ Windows SDK 10.0.26100.0。
- Build Tools 自带 CMake 与 Visual Studio 2022 生成器（无需单独安装 CMake/vcpkg/Rust）。
- 单元测试与端到端脚本需要 Python 3（仅本地假服务与驱动使用；发布 exe 不依赖 Python）。

## 命令

```powershell
cd echo-win32
# 推荐：脚本定位 Build Tools 自带 CMake 并构建 + 跑单测
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build.ps1 -Config Release -Test

# 手动：
$vs = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools'
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
& $cmake -S . -B build -G 'Visual Studio 17 2022' -A x64
& $cmake --build build --config Release
.\build\Release\echo_win32_tests.exe
```

- Release 配置：`/MT` 静态 CRT、`/O2`、`/GL /LTCG`（Interprocedural optimization）、`/GR-`（无 C++ RTTI）、`/utf-8`、`/permissive-`、`/EHsc`。
- 资源：`packaging/echo.rc`（图标 + 版本信息）、`packaging/echo.manifest`（Per-Monitor V2 DPI、Common Controls v6、longPathAware）。
- 第三方源码：`third_party/yyjson`、`third_party/utf8proc`（编译进 exe）；`third_party/doctest` 仅测试使用。

## 测试

```powershell
.\build\Release\echo_win32_tests.exe            # doctest：15 cases / 110 assertions（当前）
python tests\e2e_smoke.py                         # 本地假 ASR/LLM，合成音频端到端（需 Python 3）
powershell -NoProfile -File scripts\measure-resources.ps1   # exe/WS/private/GPU/冷启动采样
powershell -NoProfile -File scripts\package-release.ps1     # 构建 + 打包 + SHA256
powershell -NoProfile -File scripts\smoke.ps1               # 解压包 --version / doctor / history 冒烟
```

## 依赖 DLL 检查

`dumpbin /dependents build\Release\echo-win32.exe` 当前仅列出系统 DLL：`bcrypt.dll WINHTTP.dll ole32.dll SHELL32.dll ADVAPI32.dll USER32.dll GDI32.dll d2d1.dll DWrite.dll KERNEL32.dll`（以及可能由编译器/系统引入的条目）；无 `VCRUNTIME140`/`MSVCP140`（`/MT`）、无 Rust/Rune/WebView/.NET。

## 预期产物

- `build\Release\echo-win32.exe`（约 1.04 MiB）
- `build\Release\echo-win32-cli.exe`
- `build\Release\echo_win32_tests.exe`
- `dist\echo-win32-1.2.1-win-x64.zip`（打包脚本生成）
