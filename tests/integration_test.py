"""Runs the real binary against a fake Bot API server on localhost.

Usage: integration_test.py <path to ddbot>
"""

import base64
import email
import email.policy
import json
import os
import signal
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import traceback
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse

BINARY = sys.argv[1]
TOKEN = "123:test-TOKEN_value"
FRIEND, STRANGER = 1001, 2002
SECRET_TEXT = "very private text"


def parse_form(content_type, raw):
    header = f"Content-Type: {content_type}\r\n\r\n".encode()
    form = email.message_from_bytes(header + raw, policy=email.policy.HTTP)
    return {part.get_param("name", header="content-disposition"): part.get_payload(decode=True)
            for part in form.iter_parts()}


class QuietServer(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        # A killed bot drops its connections, that is a part of the tests.
        if not isinstance(sys.exc_info()[1], ConnectionError):
            super().handle_error(request, client_address)


class FakeTelegram:
    def __init__(self, updates=(), fail_sends=0, unauthorized=False, forgetful=False):
        self.updates = list(updates)
        self.fail_sends = fail_sends
        self.unauthorized = unauthorized
        self.forgetful = forgetful  # delivers confirmed updates again to a new process
        self.sent = []  # sendMessage and editMessageText, in order
        self.calls = []
        self.polls = []
        self.changed = threading.Condition()
        self.closed = False
        fake = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def do_POST(self):
                size = int(self.headers["Content-Length"])
                raw = self.rfile.read(size)
                if self.headers["Content-Type"].startswith("multipart/"):
                    params = parse_form(self.headers["Content-Type"], raw)
                else:
                    params = json.loads(raw)
                status, answer = fake.answer(urlparse(self.path).path, params)
                body = json.dumps(answer).encode()
                try:
                    self.send_response(status)
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                except OSError:
                    pass  # the bot has closed the connection, as in the stop test

        self.server = QuietServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_port}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def answer(self, path, params):
        if self.unauthorized or not path.startswith(f"/bot{TOKEN}/"):
            return 401, {"ok": False, "error_code": 401, "description": "Unauthorized"}
        method = path.rsplit("/", 1)[1]
        if method == "getUpdates":
            return 200, {"ok": True, "result": self.wait_for_updates(params)}
        with self.changed:
            self.calls.append((method, params))
            if method in ("sendMessage", "editMessageText"):
                if self.fail_sends > 0:
                    self.fail_sends -= 1
                    return 502, {"ok": False, "error_code": 502, "description": "Bad Gateway"}
                if method == "editMessageText" and self.sent and self.sent[-1] == params:
                    return 400, {"ok": False, "error_code": 400,
                                 "description": "message is not modified"}
                self.sent.append(params)
                return 200, {"ok": True, "result": {"message_id": 1}}
            if method in ("setMyCommands", "answerCallbackQuery", "sendDocument"):
                return 200, {"ok": True, "result": True}
        return 404, {"ok": False, "error_code": 404, "description": "Not Found"}

    def wait_for_updates(self, params):
        deadline = time.monotonic() + params["timeout"]
        with self.changed:
            self.polls.append(params)
            if not self.forgetful:
                self.updates = [u for u in self.updates if u["update_id"] >= params["offset"]]
            while True:
                fresh = [u for u in self.updates if u["update_id"] >= params["offset"]]
                left = deadline - time.monotonic()
                if fresh or left <= 0 or self.closed:
                    return fresh
                self.changed.wait(left)

    def push(self, update):
        with self.changed:
            self.updates.append(update)
            self.changed.notify_all()

    def close(self):
        with self.changed:
            self.closed = True
            self.changed.notify_all()
        self.server.shutdown()
        self.server.server_close()


class Bot:
    def __init__(self, api_base, db, proxy=None, app_url=None):
        env = {k: v for k, v in os.environ.items() if not k.startswith("DDBOT_")}
        env.update(DDBOT_TOKEN=TOKEN, DDBOT_ALLOWED_IDS=str(FRIEND), DDBOT_API_BASE=api_base,
                   DDBOT_DB=db)
        if proxy:
            env["DDBOT_PROXY"] = proxy
        if app_url:
            env["DDBOT_APP_URL"] = app_url
        self.process = subprocess.Popen(
            [BINARY], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

    def stop(self, how=signal.SIGTERM):
        """Returns the exit code, the log and how long the stop took."""
        started = time.monotonic()
        if self.process.poll() is None:
            self.process.send_signal(how)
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


def message(update_id, sender, chat_type="private", text=SECRET_TEXT):
    return {"update_id": update_id, "message": {
        "from": {"id": sender}, "chat": {"id": sender, "type": chat_type}, "text": text}}


def press(update_id, screen, text):
    for row in screen["reply_markup"]["inline_keyboard"]:
        for button in row:
            if button["text"] == text:
                return {"update_id": update_id, "callback_query": {
                    "id": str(update_id), "from": {"id": FRIEND}, "data": button["callback_data"],
                    "message": {"message_id": 1, "chat": {"id": FRIEND, "type": "private"}}}}
    raise AssertionError(f"no button {text!r} in {screen}")


def confirmed(api, update_id):
    return lambda: any(p["offset"] > update_id for p in api.polls)


def replies_only_to_listed_users(db):
    api = FakeTelegram([
        message(5, STRANGER),
        message(6, FRIEND, "group"),
        {"update_id": 7, "message": {"from": {}, "chat": {}}},  # malformed, must be skipped
        message(8, FRIEND),
    ])
    bot = Bot(api.url, db)
    try:
        wait_for(confirmed(api, 8), "all updates processed")
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert [m["chat_id"] for m in api.sent] == [FRIEND], api.sent
    assert api.polls[-1]["allowed_updates"] == ["message", "callback_query"], api.polls
    assert log.count(str(STRANGER)) == 1, log
    assert TOKEN not in log and SECRET_TEXT not in log, log


def stops_quickly(db):
    api = FakeTelegram([message(5, FRIEND)])
    bot = Bot(api.url, db)
    try:
        wait_for(confirmed(api, 5), "long poll started")
    finally:
        code, log, seconds = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert seconds < 5, f"stop took {seconds:.1f} s"


def retries_a_failed_reply(db):
    api = FakeTelegram([message(5, FRIEND)], fail_sends=2)
    bot = Bot(api.url, db)
    try:
        wait_for(lambda: api.sent, "reply delivered after errors")
        time.sleep(0.5)
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert len(api.sent) == 1, api.sent
    assert log.count("retrying") == 1, log


def exits_when_token_is_rejected(db):
    api = FakeTelegram(unauthorized=True)
    bot = Bot(api.url, db)
    try:
        bot.process.wait(timeout=10)
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 78, (code, log)
    assert TOKEN not in log, log


def falls_back_to_proxy(db):
    api = FakeTelegram([message(5, FRIEND)])
    bot = Bot("http://telegram.invalid", db, proxy=api.url)
    try:
        wait_for(lambda: api.sent and api.polls, "reply through the proxy")
        time.sleep(0.5)
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert "fallback proxy is set" in log and "connected via proxy" in log, log
    assert TOKEN not in log, log


def dialog_survives_a_crash(db):
    """Adds an item; the bot is killed twice and gets old updates again."""
    api = FakeTelegram(forgetful=True)
    bot = Bot(api.url, db)
    steps = [
        lambda n: message(n, FRIEND, text="/add"),
        lambda n: press(n, api.sent[-1], "Домашка"),
        lambda n: message(n, FRIEND, text="Алгосы"),
        lambda n: message(n, FRIEND, text="дз 7"),
        lambda n: press(n, api.sent[-1], "Завтра"),
        lambda n: press(n, api.sent[-1], "18:00"),
        lambda n: press(n, api.sent[-1], "Сохранить"),
    ]
    try:
        for number, step in enumerate(steps, start=1):
            api.push(step(number))
            wait_for(lambda: len(api.sent) == number, f"answer to step {number}")
            if number in (3, 7):
                wait_for(confirmed(api, number), "queue is empty")
                bot.stop(signal.SIGKILL)
                api.polls.clear()
                bot = Bot(api.url, db)
                wait_for(confirmed(api, number), "old updates received again")
        assert api.sent[-1]["text"].startswith("Добавил"), api.sent[-1]
        api.push(message(8, FRIEND, text="/list"))
        wait_for(lambda: len(api.sent) == 8, "list")
        double = press(9, api.sent[-1], "1")
        api.push(double)
        wait_for(lambda: len(api.sent) == 9, "item")
        api.push(dict(double, update_id=10))  # a double press
        wait_for(confirmed(api, 10), "double press handled")
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert len(api.sent) == 9, api.sent
    assert "завтра 18:00  Алгосы: дз 7" in api.sent[7]["text"], api.sent[7]
    assert "2." not in api.sent[7]["text"], api.sent[7]
    assert "rejected" not in log, log


def sends_the_digest_once(db):
    api = FakeTelegram()
    bot = Bot(api.url, db)
    wait_for(lambda: api.polls, "database created")
    bot.stop()
    with closing(sqlite3.connect(db)) as connection:
        connection.execute("UPDATE users SET digest_minute = 0, digest_last_day = 0")
        connection.commit()
    api.polls.clear()

    def moscow_hour():
        return int(time.time() + 3 * 3600) % 86400 // 3600

    before = moscow_hour()
    for _ in range(2):  # the second start must not send it again
        bot = Bot(api.url, db)
        wait_for(lambda: api.polls, "bot is polling")
        code, log, _ = bot.stop()
        api.polls.clear()
        assert code == 0, (code, log)
    after = moscow_hour()
    api.close()
    if after < 22 and before <= after:
        assert len(api.sent) == 1 and "Дедлайнов нет" in api.sent[0]["text"], api.sent
    elif before >= 22 and after >= 22:
        assert not api.sent, api.sent  # too late for today


def restores_from_the_sent_copy(db):
    api = FakeTelegram()
    bot = Bot(api.url, db)
    wait_for(lambda: api.polls, "database created")
    bot.stop()
    with closing(sqlite3.connect(db)) as connection:
        connection.executescript(f"""
            INSERT INTO items VALUES (1, 0, 'Алгосы', 'дз 7', 4102444800, 1, {FRIEND}, 0, 0, NULL);
            INSERT INTO assignees VALUES (1, {FRIEND}, NULL);
            DELETE FROM state;
        """)
    api.calls.clear()
    bot = Bot(api.url, db)
    try:
        wait_for(lambda: any(m == "sendDocument" for m, _ in api.calls), "copy sent")
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 0 and "failed" not in log, (code, log)
    form = next(p for m, p in api.calls if m == "sendDocument")
    assert form["chat_id"] == str(FRIEND).encode(), form["chat_id"]
    assert form["document"].startswith(b"SQLite format 3"), form["document"][:20]

    restored = db + ".restored"
    with open(restored, "wb") as file:
        file.write(form["document"])
    api = FakeTelegram([message(5, FRIEND, text="/list")])
    bot = Bot(api.url, restored)
    try:
        wait_for(lambda: api.sent, "list from the restored database")
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert any("Алгосы: дз 7" in m["text"] for m in api.sent), api.sent


def mini_app_round_trip(db):
    change = {"v": 1, "add": [{"k": 0, "s": "Алгосы", "n": "дз 7", "m": 1080, "w": 1}]}
    change["add"][0]["d"] = int(time.time() + 3 * 3600) // 86400 + 1
    update = message(5, FRIEND)
    del update["message"]["text"]
    update["message"]["web_app_data"] = {"data": json.dumps(change), "button_text": "Календарь"}
    api = FakeTelegram([update])
    bot = Bot(api.url, db, app_url="https://app.test/")
    try:
        wait_for(lambda: api.sent, "answer to the app")
    finally:
        code, log, _ = bot.stop()
        api.close()
    assert code == 0, (code, log)
    assert api.sent[0]["text"] == "Добавлено\n• завтра 18:00  Алгосы: дз 7", api.sent
    link = api.sent[0]["reply_markup"]["keyboard"][0][0]["web_app"]["url"]
    prefix, _, data = link.partition("#d=")
    assert prefix == "https://app.test/", link
    data = json.loads(base64.urlsafe_b64decode(data + "=" * (-len(data) % 4)))
    assert [row[2:4] for row in data["i"]] == [["Алгосы", "дз 7"]], data


def main():
    scenarios = [
        replies_only_to_listed_users,
        stops_quickly,
        retries_a_failed_reply,
        exits_when_token_is_rejected,
        falls_back_to_proxy,
        dialog_survives_a_crash,
        sends_the_digest_once,
        restores_from_the_sent_copy,
        mini_app_round_trip,
    ]
    failed = 0
    with tempfile.TemporaryDirectory() as directory, ThreadPoolExecutor(len(scenarios)) as pool:
        futures = []
        for scenario in scenarios:  # copies are stored next to the database
            own = os.path.join(directory, scenario.__name__)
            os.mkdir(own)
            futures.append((scenario, pool.submit(scenario, os.path.join(own, "ddbot.db"))))
        for scenario, future in futures:
            try:
                future.result()
                print(f"ok    {scenario.__name__}")
            except Exception:
                failed += 1
                print(f"FAIL  {scenario.__name__}\n{traceback.format_exc()}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
