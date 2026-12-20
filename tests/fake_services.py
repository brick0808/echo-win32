#!/usr/bin/env python3
"""echo-app 桌面验收用的本地假服务（仅标准库）：
  - 假 DashScope 实时 ASR（WebSocket，ws://127.0.0.1:<port>/api-ws/v1/realtime）
  - 假 OpenAI 兼容 LLM（HTTP SSE，POST /v1/chat/completions）

用法：python fake_services.py --ports-file ports.json --transcript "中文原文" --response "整理结果"
仅用于本地测试：不联网、不记录音频内容（只统计 append 次数）。
"""
import argparse
import base64
import hashlib
import json
import socket
import struct
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
ARGS = None
STATS = {"asr_sessions": 0, "asr_appends": 0, "llm_calls": 0}
DROPPED = {"done": False}
LOCK = threading.Lock()


def write_stats():
    if ARGS is None:
        return
    try:
        with LOCK:
            data = dict(STATS)
        with open(ARGS.ports_file + '.stats.json', 'w', encoding='utf-8') as fh:
            json.dump(data, fh)
    except OSError:
        pass



def ws_send(conn, text):
    data = text.encode("utf-8")
    header = bytearray([0x81])
    n = len(data)
    if n < 126:
        header.append(n)
    elif n < 65536:
        header.append(126)
        header += struct.pack(">H", n)
    else:
        header.append(127)
        header += struct.pack(">Q", n)
    conn.sendall(bytes(header) + data)


def recv_exact(conn, n):
    buf = b""
    while len(buf) < n:
        chunk = conn.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("closed")
        buf += chunk
    return buf


def ws_recv(conn):
    while True:
        b1, b2 = recv_exact(conn, 2)
        opcode = b1 & 0x0F
        masked = b2 & 0x80
        ln = b2 & 0x7F
        if ln == 126:
            ln = struct.unpack(">H", recv_exact(conn, 2))[0]
        elif ln == 127:
            ln = struct.unpack(">Q", recv_exact(conn, 8))[0]
        mask = recv_exact(conn, 4) if masked else b""
        payload = bytearray(recv_exact(conn, ln))
        if masked:
            for i in range(ln):
                payload[i] ^= mask[i % 4]
        if opcode == 0x8:
            raise ConnectionError("close frame")
        if opcode == 0x9:
            # ping -> pong
            conn.sendall(bytes([0x8A, len(payload)]) + bytes(payload))
            continue
        if opcode in (0x1, 0x0):
            return bytes(payload)


def handle_asr(conn):
    try:
        request = b""
        while b"\r\n\r\n" not in request:
            chunk = conn.recv(4096)
            if not chunk:
                return
            request += chunk
        key = ""
        for line in request.decode("latin1").split("\r\n"):
            if line.lower().startswith("sec-websocket-key:"):
                key = line.split(":", 1)[1].strip()
        accept = base64.b64encode(hashlib.sha1((key + GUID).encode()).digest()).decode()
        conn.sendall(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + accept + "\r\n\r\n").encode())
        with LOCK:
            STATS["asr_sessions"] += 1
        while True:
            raw = ws_recv(conn)
            msg = json.loads(raw.decode("utf-8"))
            kind = msg.get("type")
            if kind == "session.update":
                ws_send(conn, json.dumps({"type": "session.created", "session": {"id": "sess_fake"}}))
                ws_send(conn, json.dumps({"type": "session.updated"}))
            elif kind == "input_audio_buffer.append":
                with LOCK:
                    STATS["asr_appends"] += 1
                write_stats()
                if ARGS.drop_once_after_append and not DROPPED["done"] and STATS["asr_appends"] >= ARGS.drop_once_after_append:
                    DROPPED["done"] = True
                    try:
                        conn.close()
                    except OSError:
                        pass
                    return
            elif kind == "session.finish":
                ws_send(conn, json.dumps({"type": "conversation.item.input_audio_transcription.completed", "transcript": ARGS.transcript}))
                ws_send(conn, json.dumps({"type": "session.finished"}))
                try:
                    conn.close()
                except OSError:
                    pass
                return
    except (ConnectionError, OSError):
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass


def asr_server(listener):
    while True:
        try:
            conn, _ = listener.accept()
        except OSError:
            return
        threading.Thread(target=handle_asr, args=(conn,), daemon=True).start()


class LlmHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)
        with LOCK:
            STATS["llm_calls"] += 1
            my_call = STATS["llm_calls"]
        write_stats()
        if ARGS.fail_llm_call and my_call == ARGS.fail_llm_call:
            errbody = json.dumps({"error": {"message": "mock upstream failure on call"}}).encode()
            self.send_response(500)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(errbody)))
            self.end_headers()
            self.wfile.write(errbody)
            return
        # 英文直译的系统提示包含独有的 native-English translator；据此返回英文结果。
        translate_mode = b"native-English translator" in body
        if ARGS.fail_llm:
            body = json.dumps({"error": {"message": "mock upstream failure", "type": "server_error"}}).encode()
            self.send_response(500)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        reply = ARGS.translate_response if translate_mode else ARGS.response
        frame = "data: " + json.dumps({"choices": [{"delta": {"content": reply}, "finish_reason": None}]}) + "\n\n"
        payload = (frame + "data: [DONE]\n\n").encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=UTF-8")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()


def main():
    global ARGS
    parser = argparse.ArgumentParser()
    parser.add_argument("--ports-file", required=True)
    parser.add_argument("--transcript", default="今天天气不错我们去公园散步吧")
    parser.add_argument("--response", default="今天天气不错，我们去公园散步吧。")
    parser.add_argument("--translate-response", default="Nice weather today. Let's go for a walk in the park.")
    parser.add_argument("--fail-llm", action="store_true")
    parser.add_argument("--drop-once-after-append", type=int, default=0)
    parser.add_argument("--fail-llm-call", type=int, default=0)
    ARGS = parser.parse_args()
    asr = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    asr.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    asr.bind(("127.0.0.1", 0))
    asr.listen(8)
    asr_port = asr.getsockname()[1]
    llm = ThreadingHTTPServer(("127.0.0.1", 0), LlmHandler)
    llm_port = llm.server_address[1]
    for s in (llm,):
        s.daemon_threads = True
    threading.Thread(target=asr_server, args=(asr,), daemon=True).start()
    threading.Thread(target=llm.serve_forever, daemon=True).start()
    with open(ARGS.ports_file, "w", encoding="utf-8") as f:
        json.dump({"asr": asr_port, "llm": llm_port}, f)
    print(f"READY asr={asr_port} llm={llm_port}", flush=True)
    try:
        # 保持进程存活，直到被测试脚本结束（Stop-Process）。
        threading.Event().wait()
    except KeyboardInterrupt:
        pass
    with LOCK:
        print("STATS " + json.dumps(STATS), flush=True)


if __name__ == "__main__":
    main()