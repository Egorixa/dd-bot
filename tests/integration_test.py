"""Runs the real binary against a fake Bot API server on localhost.

Usage: integration_test.py <path to ddbot>
"""

import json
import os
import signal
import subprocess
import sys
import threading
import time
import traceback
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse

BINARY = sys.argv[1]
TOKEN = "123:test-TOKEN_value"
FRIEND, STRANGER = 1001, 2002
SECRET_TEXT = "very private text"


class FakeTelegram:
    def __init__(self, updates=(), fail_sends=0, unauthorized=False):
        self.updates = list(updates)
        self.fail_sends = fail_sends
        self.unauthorized = unauthorized
        self.sent = []
        self.offsets = []
        self.poll_params = None
        self.closing = threading.Event()
        fake = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def do_POST(self):
                size = int(self.headers["Content-Length"])
                params = json.loads(self.rfile.read(size))
                status, answer = fake.answer(urlparse(self.path).path, params)
                body = json.dumps(answer).encode()
                try:
                    self.send_response(status)
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                except OSError:
                    pass  # the bot has closed the connection, as in the stop test

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.daemon_threads = True
        self.url = f"http://127.0.0.1:{self.server.server_port}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def answer(self, path, params):
        if self.unauthorized or not path.startswith(f"/bot{TOKEN}/"):
            return 401, {"ok": False, "error_code": 401, "description": "Unauthorized"}
        method = path.rsplit("/", 1)[1]
        if method == "getUpdates":
            self.poll_params = params
            self.offsets.append(params["offset"])
            fresh = [u for u in self.updates if u["update_id"] >= params["offset"]]
            if not fresh:
                self.closing.wait(params["timeout"])
            return 200, {"ok": True, "result": fresh}
        if method == "sendMessage":
            if self.fail_sends > 0:
                self.fail_sends -= 1
                return 502, {"ok": False, "error_code": 502, "description": "Bad Gateway"}
            self.sent.append(params)
            return 200, {"ok": True, "result": {"message_id": 1}}
        return 404, {"ok": False, "error_code": 404, "description": "Not Found"}

    def close(self):
        self.closing.set()
        self.server.shutdown()
        self.server.server_close()


class Bot:
    def __init__(self, api_base, proxy=None):
        env = {k: v for k, v in os.environ.items() if not k.startswith("DDBOT_")}
        env.update(DDBOT_TOKEN=TOKEN, DDBOT_ALLOWED_IDS=str(FRIEND), DDBOT_API_BASE=api_base)
        if proxy:
            env["DDBOT_PROXY"] = proxy
        self.process = subprocess.Popen(
            [BINARY], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

    def stop(self):
        """Returns the exit code, the log and how long the stop took."""
        started = time.monotonic()
        if self.process.poll() is None:
            self.process.send_signal(signal.SIGTERM)
        try:
            out, err = self.process.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            self.process.kill()
            raise
        return self.process.returncode, out + err, time.monotonic() - started


def wait_for(condition, what, timeout=15):
    deadline = time.monotonic() + timeout
    while not condition():
        if time.monotonic() > deadline:
            raise AssertionError(f"timed out waiting for: {what}")
        time.sleep(0.02)


def message(update_id, sender, chat_type="private"):
    return {"update_id": update_id, "message": {
        "from": {"id": sender}, "chat": {"id": sender, "type": chat_type}, "text": SECRET_TEXT}}


def replies_only_to_listed_users():
    api = FakeTelegram([
        message(5, STRANGER),
        message(6, FRIEND, "group"),
        {"update_id": 7, "message": {"from": {}, "chat": {}}},  # malformed, must be skipped
        message(8, FRIEND),
    ])
    bot = Bot(api.url)
    try:
        wait_for(lambda: 9 in api.offsets, "all updates processed")
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert [m["chat_id"] for m in api.sent] == [FRIEND], api.sent
    assert api.poll_params["allowed_updates"] == ["message", "callback_query"], api.poll_params
    assert log.count(str(STRANGER)) == 1, log
    assert TOKEN not in log and SECRET_TEXT not in log, log


def stops_quickly_and_confirms_updates():
    api = FakeTelegram([message(5, FRIEND)])
    bot = Bot(api.url)
    try:
        wait_for(lambda: 6 in api.offsets, "long poll started")
        polls = len(api.offsets)
    finally:
        code, log, seconds = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert seconds < 5, f"stop took {seconds:.1f} s"
    assert api.offsets[polls:] == [6], api.offsets
    assert api.poll_params["timeout"] == 0, api.poll_params


def retries_a_failed_reply_once_delivered():
    api = FakeTelegram([message(5, FRIEND)], fail_sends=2)
    bot = Bot(api.url)
    try:
        wait_for(lambda: 6 in api.offsets, "reply delivered after errors")
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert len(api.sent) == 1, api.sent
    assert log.count("retrying") == 1, log


def exits_when_token_is_rejected():
    api = FakeTelegram(unauthorized=True)
    bot = Bot(api.url)
    try:
        bot.process.wait(timeout=10)
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 78, (code, log)
    assert TOKEN not in log, log


def falls_back_to_proxy():
    api = FakeTelegram([message(5, FRIEND)])
    bot = Bot("http://telegram.invalid", proxy=api.url)
    try:
        wait_for(lambda: api.sent, "reply through the proxy")
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert TOKEN not in log, log


def main():
    scenarios = [
        replies_only_to_listed_users,
        stops_quickly_and_confirms_updates,
        retries_a_failed_reply_once_delivered,
        exits_when_token_is_rejected,
        falls_back_to_proxy,
    ]
    failed = 0
    with ThreadPoolExecutor(len(scenarios)) as pool:
        for scenario, future in [(s, pool.submit(s)) for s in scenarios]:
            try:
                future.result()
                print(f"ok    {scenario.__name__}")
            except Exception:
                failed += 1
                print(f"FAIL  {scenario.__name__}\n{traceback.format_exc()}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
