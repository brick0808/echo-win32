#!/usr/bin/env python3
"""抓取录音/提示胶囊实机截图（合成音频 + 本地假服务）。

隐私安全抓图：在鼠标所在显示器底部（胶囊将出现的位置）放一个无边框纯白置顶背景窗口，
只覆盖画布 + 少量边距；胶囊（TOPMOST，后显示）画在其上，再用 ImageGrab 截取该区域并
裁剪到胶囊本体 + 边距。输出图片只有胶囊与纯白背景，不含桌面、浏览器或任务栏内容。
"""
import argparse, ctypes, json, os, pathlib, subprocess, sys, tempfile, time
from ctypes import wintypes
from PIL import Image, ImageGrab

ROOT = pathlib.Path(__file__).resolve().parent.parent
EXE = ROOT / 'build' / 'Release' / 'echo-win32.exe'
PY = sys.executable
BACKDROP_PAD = 28

class POINT(ctypes.Structure):
    _fields_ = [('x', wintypes.LONG), ('y', wintypes.LONG)]
class RECT(ctypes.Structure):
    _fields_ = [('left', wintypes.LONG), ('top', wintypes.LONG), ('right', wintypes.LONG), ('bottom', wintypes.LONG)]
class MONITORINFO(ctypes.Structure):
    _fields_ = [('cbSize', wintypes.DWORD), ('rcMonitor', RECT), ('rcWork', RECT), ('dwFlags', wintypes.DWORD)]

def capsule_canvas_rect():
    """与 src/ui/ui.cpp position_and_show 相同的放置逻辑（物理像素, Per-Monitor DPI）。"""
    try: ctypes.windll.shcore.SetProcessDpiAwareness(2)
    except Exception: pass
    u32 = ctypes.windll.user32
    pt = POINT(); u32.GetCursorPos(ctypes.byref(pt))
    mon = u32.MonitorFromPoint(pt, 2)
    mi = MONITORINFO(); mi.cbSize = ctypes.sizeof(MONITORINFO); u32.GetMonitorInfoW(mon, ctypes.byref(mi))
    dx = ctypes.c_uint(); dy = ctypes.c_uint(); ctypes.windll.shcore.GetDpiForMonitor(mon, 0, ctypes.byref(dx), ctypes.byref(dy))
    scale = dx.value / 96.0; work = mi.rcWork
    cw, ch = round(540.0 * scale), round(100.0 * scale)
    cx = work.left + ((work.right - work.left) - cw) // 2
    cy = work.bottom - round(20.0 * scale) - ch
    return cx, cy, cw, ch

def main():
    ap = argparse.ArgumentParser(description='Echo for Windows capsule screenshot (clean white backdrop, no desktop content)')
    ap.add_argument('--mute', action='store_true', help='capture with muteBackgroundAudio=true')
    ap.add_argument('--mode', default='start', choices=['start', 'start-en'])
    ap.add_argument('--toast', action='store_true', help='capture the toast after stop (已复制，请按 Ctrl+V)')
    ap.add_argument('--seconds', type=float, default=2.5)
    ap.add_argument('--out', default='docs/evidence/capsule-live.png')
    ap.add_argument('--margin', type=int, default=24, help='white margin around the pill (px, 125% DPI)')
    a = ap.parse_args()
    if a.margin > BACKDROP_PAD: ap.error('--margin must be <= %d' % BACKDROP_PAD)
    cx, cy, cw, ch = capsule_canvas_rect()
    bx, by, bw, bh = cx - BACKDROP_PAD, cy - BACKDROP_PAD, cw + 2 * BACKDROP_PAD, ch + 2 * BACKDROP_PAD

    # 纯白无边框置顶背景（只覆盖胶囊所在区域）
    import tkinter as tk
    root = tk.Tk(); root.overrideredirect(True); root.attributes('-topmost', True)
    root.configure(bg='#ffffff'); root.geometry(f'{bw}x{bh}+{bx}+{by}'); root.update()
    tmp = pathlib.Path(tempfile.mkdtemp(prefix='echo-win32-shot-')); ports = tmp / 'ports.json'
    fake = app = None
    try:
        fake = subprocess.Popen([PY, str(ROOT / 'tests' / 'fake_services.py'), '--ports-file', str(ports)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        fake.stdout.readline(); p = json.loads(ports.read_text(encoding='utf-8'))
        data = tmp / 'data'; data.mkdir()
        cfg = {'asr': {'endpoint': f'ws://127.0.0.1:{p["asr"]}/api-ws/v1/realtime', 'apiKey': 'test-asr', 'apiKeyEnv': 'DASHSCOPE_API_KEY'}, 'llm': {'enabled': True, 'baseUrl': f'http://127.0.0.1:{p["llm"]}/v1', 'apiKey': 'k', 'apiKeyEnv': 'OLLAMA_API_KEY'}, 'muteBackgroundAudio': bool(a.mute), 'clipboardRestoreMode': 'off'}
        (data / 'config.json').write_text(json.dumps(cfg, ensure_ascii=False), encoding='utf-8')
        env = os.environ.copy(); env.update({'ECHO_CONFIG_DIR': str(data), 'ECHO_APP_AUDIO': 'synthetic', 'ECHO_APP_COPY_ONLY': '1', 'ECHO_APP_STDIN': '1', 'ECHO_APP_QUIT_AFTER_SECS': '40', 'ECHO_APP_MUTEX': f'Local\\EchoWin32-shot-{os.getpid()}'})
        app = subprocess.Popen([str(EXE)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
        for _ in range(12): root.update(); time.sleep(0.1)
        app.stdin.write(a.mode + '\n'); app.stdin.flush()
        if a.toast:
            for _ in range(20): root.update(); time.sleep(0.1)
            app.stdin.write('stop\n'); app.stdin.flush()
            for _ in range(15): root.update(); time.sleep(0.1)
        else:
            for _ in range(int(round(a.seconds * 10))): root.update(); time.sleep(0.1)
        root.update(); time.sleep(0.05); root.update()
        shot = ImageGrab.grab(bbox=(bx, by, bx + bw, by + bh), all_screens=True).convert('RGB')
        # 在纯白背景上自动探测深色胶囊外接框，再裁到胶囊 + 白边
        import numpy as np
        arr = np.array(shot); lum = arr.mean(axis=2); ys, xs = np.nonzero(lum < 70)
        if len(xs) == 0: raise RuntimeError('capsule not found in capture')
        x0, x1, y0, y1 = int(xs.min()), int(xs.max()), int(ys.min()), int(ys.max())
        m = a.margin
        if x0 - m < 0 or y0 - m < 0 or x1 + m >= bw or y1 + m >= bh: raise RuntimeError('capsule too close to backdrop edge')
        out_im = shot.crop((x0 - m, y0 - m, x1 + m + 1, y1 + m + 1))
        out = ROOT / a.out; out.parent.mkdir(parents=True, exist_ok=True); out_im.save(out, optimize=True)
        print('saved', out, out_im.size, '| pill', (x0, y0, x1, y1), '| region', (bx, by, bw, bh))
        app.stdin.write('quit\n'); app.stdin.flush()
        try: app.communicate(timeout=12)
        except subprocess.TimeoutExpired: app.kill(); app.communicate()
    finally:
        if fake is not None:
            try: fake.terminate()
            except Exception: pass
        try: root.destroy()
        except Exception: pass

if __name__ == '__main__':
    main()
