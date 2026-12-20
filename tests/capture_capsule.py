#!/usr/bin/env python3
"""抓取录音中胶囊实机截图（合成音频 + 本地假服务），用于视觉回归对照 Rust 版。"""
import argparse, json, os, pathlib, subprocess, sys, tempfile, time
from PIL import ImageGrab
ROOT = pathlib.Path(__file__).resolve().parent.parent
EXE = ROOT / 'build' / 'Release' / 'echo-win32.exe'

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--mute', action='store_true'); ap.add_argument('--out', default='docs/evidence/capsule-live.png'); ap.add_argument('--seconds', type=float, default=2.5); ap.add_argument('--mode', default='start'); a = ap.parse_args()
    tmp = pathlib.Path(tempfile.mkdtemp(prefix='echo-win32-shot-')); ports = tmp / 'ports.json'
    fake = subprocess.Popen([sys.executable, str(ROOT / 'tests' / 'fake_services.py'), '--ports-file', str(ports)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    fake.stdout.readline(); p = json.loads(ports.read_text(encoding='utf-8'))
    data = tmp / 'data'; data.mkdir()
    cfg = {'asr': {'endpoint': f'ws://127.0.0.1:{p["asr"]}/api-ws/v1/realtime', 'apiKey': 'test-asr', 'apiKeyEnv': 'DASHSCOPE_API_KEY'}, 'llm': {'enabled': True, 'baseUrl': f'http://127.0.0.1:{p["llm"]}/v1', 'apiKey': 'k', 'apiKeyEnv': 'OLLAMA_API_KEY'}, 'muteBackgroundAudio': bool(a.mute), 'clipboardRestoreMode': 'off'}
    (data / 'config.json').write_text(json.dumps(cfg, ensure_ascii=False), encoding='utf-8')
    env = os.environ.copy(); env.update({'ECHO_CONFIG_DIR': str(data), 'ECHO_APP_AUDIO': 'synthetic', 'ECHO_APP_COPY_ONLY': '1', 'ECHO_APP_STDIN': '1', 'ECHO_APP_QUIT_AFTER_SECS': '30', 'ECHO_APP_MUTEX': f'Local\\EchoWin32-test-{os.getpid()}'})
    app = subprocess.Popen([str(EXE)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    time.sleep(1.2); app.stdin.write(a.mode + '\n'); app.stdin.flush(); time.sleep(a.seconds)
    im = ImageGrab.grab(all_screens=True); out = ROOT / a.out; out.parent.mkdir(parents=True, exist_ok=True); im.save(out)
    w, h = im.size; band = im.crop((w // 2 - 400, h - 210, w // 2 + 400, h)); band.save(str(out).replace('.png', '-band.png'))
    print('saved', out, im.size, 'band', band.size)
    app.stdin.write('stop\n'); app.stdin.flush(); time.sleep(2.5); app.stdin.write('quit\n'); app.stdin.flush()
    try: app.communicate(timeout=12)
    except subprocess.TimeoutExpired: app.kill(); app.communicate()
    fake.terminate()
    print('app exit', app.returncode)

if __name__ == '__main__': main()
