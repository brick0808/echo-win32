#!/usr/bin/env python3
"""echo-win32 合成音频长会话稳定性采样（默认 180s；正式验收要求 ≥900s，本脚本参数可调）。"""
import argparse, ctypes, json, os, pathlib, subprocess, sys, tempfile, time
from ctypes import wintypes

ROOT = pathlib.Path(__file__).resolve().parent.parent
EXE = ROOT / 'build' / 'Release' / 'echo-win32.exe'

class PMC(ctypes.Structure):
    _fields_ = [('cb', wintypes.DWORD), ('PageFaultCount', wintypes.DWORD), ('PeakWorkingSetSize', ctypes.c_size_t), ('WorkingSetSize', ctypes.c_size_t), ('QuotaPeakPagedPoolUsage', ctypes.c_size_t), ('QuotaPagedPoolUsage', ctypes.c_size_t), ('QuotaPeakNonPagedPoolUsage', ctypes.c_size_t), ('QuotaNonPagedPoolUsage', ctypes.c_size_t), ('PagefileUsage', ctypes.c_size_t), ('PeakPagefileUsage', ctypes.c_size_t)]

def sample(pid):
    h = ctypes.windll.kernel32.OpenProcess(0x0400 | 0x0010, False, pid)
    if not h: return None
    try:
        c = PMC(); c.cb = ctypes.sizeof(PMC); ctypes.windll.psapi.GetProcessMemoryInfo(h, ctypes.byref(c), c.cb)
        return {'wsMB': round(c.WorkingSetSize / 1048576, 2), 'privateMB': round(c.PagefileUsage / 1048576, 2)}
    finally:
        ctypes.windll.kernel32.CloseHandle(h)

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--seconds', type=int, default=180); ap.add_argument('--interval', type=int, default=15); ap.add_argument('--out', default='docs/evidence/long-session.json'); a = ap.parse_args()
    tmp = pathlib.Path(tempfile.mkdtemp(prefix='echo-win32-long-')); ports = tmp / 'ports.json'
    fake = subprocess.Popen([sys.executable, str(ROOT / 'tests' / 'fake_services.py'), '--ports-file', str(ports)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    fake.stdout.readline(); p = json.loads(ports.read_text(encoding='utf-8'))
    data = tmp / 'data'; data.mkdir()
    cfg = {'asr': {'endpoint': f'ws://127.0.0.1:{p["asr"]}/api-ws/v1/realtime', 'apiKey': 'test-asr-key', 'apiKeyEnv': 'DASHSCOPE_API_KEY'}, 'llm': {'enabled': False, 'baseUrl': f'http://127.0.0.1:{p["llm"]}/v1', 'apiKey': 'k', 'apiKeyEnv': 'OLLAMA_API_KEY'}, 'muteBackgroundAudio': False, 'pasteRestoreDelayMs': 80, 'clipboardRestoreMode': 'off', 'keepAudioRecordings': 1000}
    (data / 'config.json').write_text(json.dumps(cfg, ensure_ascii=False), encoding='utf-8')
    env = os.environ.copy(); env.update({'ECHO_CONFIG_DIR': str(data), 'ECHO_APP_AUDIO': 'synthetic', 'ECHO_APP_COPY_ONLY': '1', 'ECHO_APP_STDIN': '1', 'ECHO_APP_QUIT_AFTER_SECS': str(a.seconds + 60), 'ECHO_APP_MUTEX': f'Local\\EchoWin32-test-{os.getpid()}'})
    app = subprocess.Popen([str(EXE)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    time.sleep(1.2); app.stdin.write('start\n'); app.stdin.flush(); time.sleep(0.5)
    samples = []; t0 = time.time(); elapsed = 0; peak_ws = 0; peak_rss = 0
    while elapsed < a.seconds:
        s = sample(app.pid); s['t'] = round(time.time() - t0, 1); samples.append(s); peak_ws = max(peak_ws, s['wsMB']); peak_rss = max(peak_rss, s['privateMB'])
        print(s, flush=True); time.sleep(a.interval); elapsed = time.time() - t0
    app.stdin.write('stop\n'); app.stdin.flush(); time.sleep(3.0)
    s = sample(app.pid); s['t'] = round(time.time() - t0, 1); s['phase'] = 'after_stop'; samples.append(s)
    app.stdin.write('quit\n'); app.stdin.flush()
    try: app.communicate(timeout=15)
    except subprocess.TimeoutExpired: app.kill(); app.communicate()
    fake.terminate()
    hist = [json.loads(x) for x in (data / 'history' / 'entries.jsonl').read_text(encoding='utf-8').splitlines() if x.strip()] if (data / 'history' / 'entries.jsonl').exists() else []
    res = {'seconds': a.seconds, 'interval': a.interval, 'samples': samples, 'peakWsMB': peak_ws, 'peakPrivateMB': peak_rss, 'exit': app.returncode, 'historyStatus': hist[0]['status'] if hist else None, 'durationSeconds': hist[0]['durationSeconds'] if hist else None, 'rawTextLen': len(hist[0].get('rawText', '')) if hist else None}
    out = ROOT / a.out; out.parent.mkdir(parents=True, exist_ok=True); out.write_text(json.dumps(res, ensure_ascii=False, indent=2), encoding='utf-8')
    print(json.dumps({k: res[k] for k in ('seconds','peakWsMB','peakPrivateMB','exit','historyStatus','durationSeconds','rawTextLen')}, ensure_ascii=False))

if __name__ == '__main__': main()
