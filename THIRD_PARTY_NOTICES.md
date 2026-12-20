# Third-Party Notices — Echo for Windows (Native Win32)

`echo-win32/` vendors the following source-level third-party components. Their original license texts are kept beside the sources under `third_party/`.

| Component | Version / source | License | Files |
| --- | --- | --- | --- |
| yyjson | master snapshot (github.com/ibireme/yyjson) | MIT | `third_party/yyjson/{yyjson.h,yyjson.c,LICENSE}` |
| utf8proc | master snapshot (github.com/JuliaStrings/utf8proc) | MIT | `third_party/utf8proc/{utf8proc.h,utf8proc.c,utf8proc_data.c,LICENSE.md}` |
| doctest | master snapshot (github.com/doctest/doctest) | MIT | `third_party/doctest/doctest.h` (test-only; not linked into release binaries) |

Notes:

- yyjson and utf8proc are compiled into both `echo-win32.exe` and `echo-win32-cli.exe`; doctest is used only by the unit test target `echo_win32_tests`.
- Windows system libraries (Direct2D, DirectWrite, WIC, WinHTTP, WASAPI, CNG/BCrypt, Shell/User32/GDI32/Ole32, etc.) are linked dynamically from the operating system and are not redistributed with this package.
- The echoed Echo v1.2.1 prompt assets (`assets/prompts/*.txt`) were copied from the existing Rust + Rune implementation in `echo-win/` (same project, MIT License, Copyright (c) 2026 Echo Windows contributors) and are verified by SHA-256 in `tests/test_main.cpp`.
- Echo for Windows (native) is an independent implementation; it is not the official Echo Windows release or endorsed by the original macOS Echo author. See `licenses/` in the release package for the original Echo MIT license and Rune licenses (Rune itself is NOT used by this native build).

MIT License (for the vendored MIT components): Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions: The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
