#!/usr/bin/env python3
"""Mock of the platform's SDK API (/api/sdk/v1) for SDK tests and local development.

Implements every endpoint of recompachievements-web's docs/sdk-protocol.md with in-memory data,
including request signing checks, so the SDK can be tested without the real backend. Uses only
Python's standard library (3.8 or newer).

Usage:
  mock_server.py [--port PORT]           Serve until stopped; prints the base URL.
  mock_server.py --run -- COMMAND ...    Start on a free port, run COMMAND with the base URL in
                                         RCA_MOCK_SERVER_URL (and in place of any "{url}"
                                         argument), stop, and exit with its status.

The game key is the protocol's example key (never valid on the real platform):
  rca_gk_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8
Device links are approved by themselves after a couple of polls. Medals follow the platform's
rules over the three test achievements (TEST_GUARDIAN is the progression step, TEST_ENDING the win
condition): Silver when both are unlocked, Gold when both are hardcore, Platinum when all three are.

Test-only endpoints (no signature):
  POST /__mock/echo            Returns the request's method, path, headers, and body as JSON.
  *    /__mock/echo            Same for PATCH and DELETE.
  GET  /__mock/offline-sessions The offline sessions recorded so far: {"sessions": [{"sessionId",
                               "unlocks": [apiKeyName, ...]}]}.
  GET  /__mock/sleep?ms=N      Answers after N milliseconds.
  POST /__mock/fail            {"path", "status", "code", "times", "retryAfter"}: the next
                               `times` requests to `path` fail with that problem ("{sessionId}"
                               in `path` stands for any session).
"""

import argparse
import base64
import hashlib
import hmac
import json
import os
import re
import secrets
import subprocess
import sys
import threading
import time
import uuid
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

GAME_ID = "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e"
GAME_KEY = bytes(range(32))
GAME_KEY_ID = hashlib.sha256(GAME_KEY).hexdigest()[:16]
TIMESTAMP_TOLERANCE_SECONDS = 300
POLLS_BEFORE_APPROVAL = 2
ASSIST_TOGGLES = {"infinite_health", "level_select"}
ALLOWED_MODS = {"hd-textures"}
UNVERIFIED_BUILD = "0" * 64
PREFIX = "/api/sdk/v1"

ACHIEVEMENTS = [
    {"apiKeyName": "TEST_FIRST_STEP", "title": "First Step", "description": "Start a new game.",
     "points": 1, "rarityTier": "common"},
    {"apiKeyName": "TEST_GUARDIAN", "title": "Gate Opened", "description": "Defeat the gate guardian.",
     "points": 4, "rarityTier": "uncommon"},
    {"apiKeyName": "TEST_ENDING", "title": "Credits Roll", "description": "Reach the ending.",
     "points": 8, "rarityTier": "epic"},
]
ACHIEVEMENT_NAMES = {achievement["apiKeyName"] for achievement in ACHIEVEMENTS}
# Each achievement's kind, which decides medals; the platform keeps it to itself.
KINDS = {"TEST_FIRST_STEP": "standard", "TEST_GUARDIAN": "progression", "TEST_ENDING": "win_condition"}
MEDALS = [None, "silver", "gold", "platinum"]


def now_rfc3339():
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def parse_rfc3339(text):
    try:
        return datetime.strptime(text or "", "%Y-%m-%dT%H:%M:%SZ").replace(
            tzinfo=timezone.utc).timestamp()
    except ValueError:
        return None


def b64url(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


class State:
    def __init__(self):
        self.lock = threading.Lock()
        self.nonces = set()
        self.links = {}      # device code -> {"polls": int, "token": str or None}
        self.tokens = {}     # player token -> username
        self.sessions = {}   # session id -> {"token", "hardcore", "reasons", "ended", "startedAt"}
        self.offline = {}    # offline session id -> {"username", "unlocks", "results"}
        self.unlocks = {}    # (username, apiKeyName) -> {"softcoreAt", "hardcoreAt"}
        self.medals = {}     # username -> medal tier (1 Silver, 2 Gold, 3 Platinum)
        self.failures = {}   # path -> list of {"status", "code", "retryAfter"}


STATE = State()


def softcore_reasons(build_hash, toggles, mods):
    reasons = []
    if build_hash == UNVERIFIED_BUILD:
        reasons.append("unverified_build")
    if any(enabled and key in ASSIST_TOGGLES for key, enabled in (toggles or {}).items()):
        reasons.append("assist_on")
    if any(mod.get("id") not in ALLOWED_MODS for mod in (mods or [])):
        reasons.append("mod_not_allowed")
    return reasons


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args):  # Quiet unless RCA_MOCK_VERBOSE is set.
        if os.environ.get("RCA_MOCK_VERBOSE"):
            super().log_message(format, *args)

    # Responses -----------------------------------------------------------------------------

    def send_json(self, status, payload, content_type="application/json", extra_headers=None):
        body = json.dumps(payload).encode()
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for name, value in (extra_headers or {}).items():
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)

    def send_empty(self, status=204):
        self.send_response(status)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def send_problem(self, status, code=None, retry_after=None):
        payload = {"title": self.responses.get(status, ("Error",))[0], "status": status,
                   "traceId": "00-" + secrets.token_hex(16) + "-" + secrets.token_hex(8) + "-01"}
        if code:
            payload["code"] = code
        headers = {"Retry-After": str(retry_after)} if retry_after is not None else None
        self.send_json(status, payload, "application/problem+json", headers)

    # Request handling ----------------------------------------------------------------------

    def do_GET(self):
        self.handle_request("GET")

    def do_POST(self):
        self.handle_request("POST")

    def do_PATCH(self):
        self.handle_request("PATCH")

    def do_DELETE(self):
        self.handle_request("DELETE")

    def handle_request(self, method):
        length = int(self.headers.get("Content-Length") or 0)
        self.body = self.rfile.read(length) if length else b""
        url = urlsplit(self.path)
        path = url.path

        if path.startswith("/__mock/"):
            return self.handle_mock(method, path, parse_qs(url.query))
        if not path.startswith(PREFIX + "/"):
            return self.send_problem(404)

        with STATE.lock:
            # "{sessionId}" in a failure's path stands for any session.
            failures = (STATE.failures.get(path) or
                        STATE.failures.get(re.sub(r"/sessions/[^/]+", "/sessions/{sessionId}", path)))
            if failures:
                failure = failures.pop(0)
                return self.send_problem(failure["status"], failure.get("code"),
                                         failure.get("retryAfter"))

        problem = self.check_signature(method)
        if problem:
            return self.send_problem(401, problem)
        try:
            self.json = json.loads(self.body) if self.body else {}
        except ValueError:
            return self.send_problem(400)

        route = path[len(PREFIX):]
        parts = route.strip("/").split("/")
        if method == "POST" and route == "/link/start":
            return self.link_start()
        if method == "POST" and route == "/link/poll":
            return self.link_poll()

        username = self.player()
        if username is None:
            return self.send_problem(401, "invalid_token")
        if method == "DELETE" and route == "/token":
            return self.revoke_token()
        if method == "POST" and route == "/sessions":
            return self.session_start(username)
        if method == "POST" and route == "/offline-sessions":
            return self.offline_session(username)
        if len(parts) >= 2 and parts[0] == "sessions":
            session_id = parts[1]
            action = parts[2] if len(parts) > 2 else None
            with STATE.lock:
                session = STATE.sessions.get(session_id)
            if session is None or session["token"] != self.token:
                return self.send_problem(404, "unknown_session")
            if method == "PATCH" and action is None:
                return self.session_update(session)
            if method == "POST" and action == "heartbeat":
                return self.send_empty()
            if method == "POST" and action == "end":
                session["ended"] = True
                return self.send_empty()
            if method == "POST" and action == "unlocks":
                return self.unlock(username, session)
        return self.send_problem(404)

    def check_signature(self, method):
        key_id = self.headers.get("X-RCA-Key-Id")
        timestamp = self.headers.get("X-RCA-Timestamp")
        nonce = self.headers.get("X-RCA-Nonce")
        signature = self.headers.get("X-RCA-Signature")
        if not (key_id and timestamp and nonce and signature) or key_id != GAME_KEY_ID:
            return "invalid_signature"
        canonical = "\n".join([method, self.path, timestamp, nonce,
                               hashlib.sha256(self.body).hexdigest()])
        expected = b64url(hmac.new(GAME_KEY, canonical.encode(), hashlib.sha256).digest())
        if not hmac.compare_digest(expected, signature):
            return "invalid_signature"
        try:
            skew = abs(time.time() - int(timestamp))
        except ValueError:
            return "invalid_signature"
        with STATE.lock:
            if skew > TIMESTAMP_TOLERANCE_SECONDS or nonce in STATE.nonces:
                return "stale_request"
            STATE.nonces.add(nonce)
        return None

    def player(self):
        authorization = self.headers.get("Authorization") or ""
        self.token = authorization[len("Bearer "):] if authorization.startswith("Bearer ") else ""
        with STATE.lock:
            return STATE.tokens.get(self.token)

    # Endpoints -----------------------------------------------------------------------------

    def link_start(self):
        if self.json.get("gameId") != GAME_ID:
            return self.send_problem(404, "unknown_game")
        device_code = b64url(secrets.token_bytes(32))
        alphabet = "BCDFGHJKLMNPQRSTVWXZ"
        user_code = "".join(secrets.choice(alphabet) for _ in range(8))
        user_code = user_code[:4] + "-" + user_code[4:]
        with STATE.lock:
            STATE.links[device_code] = {"polls": 0, "token": None}
        base = "http://" + self.headers.get("Host", "localhost") + "/link"
        self.send_json(201, {"deviceCode": device_code, "userCode": user_code,
                             "verificationUri": base,
                             "verificationUriComplete": base + "?code=" + user_code,
                             "expiresIn": 600, "interval": 1})

    def link_poll(self):
        with STATE.lock:
            link = STATE.links.get(self.json.get("deviceCode"))
            if link is None:
                return self.send_problem(400, "expired_token")
            link["polls"] += 1
            if link["polls"] <= POLLS_BEFORE_APPROVAL:
                return self.send_problem(400, "authorization_pending")
            if link["token"] is None:
                link["token"] = "rca_pt_" + b64url(secrets.token_bytes(32))
                STATE.tokens[link["token"]] = "test_player"
            token = link["token"]
        self.send_json(200, {"playerToken": token, "player": {"username": "test_player"}})

    def revoke_token(self):
        with STATE.lock:
            STATE.tokens.pop(self.token, None)
        self.send_empty()

    def session_start(self, username):
        if self.json.get("gameId") != GAME_ID:
            return self.send_problem(404, "unknown_game")
        reasons = softcore_reasons(self.json.get("buildHash"), self.json.get("toggles"),
                                   self.json.get("mods"))
        session_id = str(uuid.uuid4())
        with STATE.lock:
            STATE.sessions[session_id] = {"token": self.token, "hardcore": not reasons,
                                          "reasons": reasons, "ended": False,
                                          "startedAt": time.time()}
            unlocks = [{"apiKeyName": name, "softcoreAt": record["softcoreAt"],
                        "hardcoreAt": record["hardcoreAt"]}
                       for (player, name), record in STATE.unlocks.items() if player == username]
        self.send_json(201, {"sessionId": session_id, "serverTime": now_rfc3339(),
                             "heartbeatInterval": 45, "hardcore": not reasons,
                             "softcoreReasons": reasons, "player": {"username": username},
                             "sets": [{"kind": "core", "subsetType": None,
                                       "achievements": ACHIEVEMENTS}],
                             "unlocks": unlocks})

    def session_update(self, session):
        reasons = softcore_reasons(None, self.json.get("toggles"), self.json.get("mods"))
        with STATE.lock:
            if reasons:
                session["hardcore"] = False
                session["reasons"] = sorted(set(session["reasons"]) | set(reasons))
            payload = {"hardcore": session["hardcore"], "softcoreReasons": session["reasons"]}
        self.send_json(200, payload)

    def record_unlock(self, username, name, hardcore):
        key = (username, name)
        record = STATE.unlocks.get(key)
        stamp = now_rfc3339()
        if record is None:
            STATE.unlocks[key] = {"softcoreAt": None if hardcore else stamp,
                                  "hardcoreAt": stamp if hardcore else None}
            return "unlocked"
        if hardcore and record["hardcoreAt"] is None:
            record["hardcoreAt"] = stamp
            return "upgraded"
        return "already"

    def raise_medal(self, username):
        """The medal the player's unlocks now earn, if it's higher than the one they hold."""
        held = {name: record for (player, name), record in STATE.unlocks.items()
                if player == username}

        def finished(hardcore):
            done = [name for name in held if not hardcore or held[name]["hardcoreAt"]]
            steps = [name for name, kind in KINDS.items() if kind == "progression"]
            wins = [name for name, kind in KINDS.items() if kind == "win_condition"]
            return all(name in done for name in steps) and any(name in done for name in wins)

        if all(name in held and held[name]["hardcoreAt"] for name in KINDS):
            tier = 3
        else:
            tier = 2 if finished(True) else 1 if finished(False) else 0
        if tier <= STATE.medals.get(username, 0):
            return None
        STATE.medals[username] = tier
        return MEDALS[tier]

    def unlock(self, username, session):
        name = self.json.get("apiKeyName")
        earned_at = parse_rfc3339(self.json.get("earnedAt"))
        # Dated in the future, or before the platform saw the session start (that part of a
        # session is sent as an offline session).
        if (earned_at is None or earned_at > time.time() + TIMESTAMP_TOLERANCE_SECONDS
                or earned_at < session["startedAt"] - TIMESTAMP_TOLERANCE_SECONDS):
            return self.send_problem(400)
        if name not in ACHIEVEMENT_NAMES:
            return self.send_problem(404, "unknown_achievement")
        with STATE.lock:
            hardcore = session["hardcore"]
            result = self.record_unlock(username, name, hardcore)
            medal = self.raise_medal(username) if result != "already" else None
        self.send_json(200, {"apiKeyName": name, "result": result,
                             "mode": "hardcore" if hardcore else "softcore", "medal": medal})

    def offline_session(self, username):
        session_id = self.json.get("sessionId")
        results = []
        with STATE.lock:
            recorded = STATE.offline.get(session_id)
            if recorded is not None or session_id in STATE.sessions:
                # The same session sent again records nothing new; another's ID is refused.
                if recorded is None or recorded["username"] != username:
                    return self.send_problem(400)
                # A medal is reported once, never again on a retry.
                return self.send_json(200, {"unlocks": [dict(row, medal=None)
                                                        for row in recorded["results"]]})
            last_recorded = None
            for unlock in self.json.get("unlocks", []):
                name = unlock.get("apiKeyName")
                if name not in ACHIEVEMENT_NAMES:
                    results.append({"apiKeyName": name, "result": "unknown_achievement",
                                    "mode": None, "medal": None})
                    continue
                result = self.record_unlock(username, name, False)
                if result != "already":
                    last_recorded = len(results)
                results.append({"apiKeyName": name, "result": result, "mode": "softcore",
                                "medal": None})
            # The batch's last recorded unlock carries the medal it earned.
            medal = self.raise_medal(username) if last_recorded is not None else None
            if medal:
                results[last_recorded]["medal"] = medal
            STATE.offline[session_id] = {
                "username": username, "results": results,
                "unlocks": [unlock.get("apiKeyName") for unlock in self.json.get("unlocks", [])]}
        self.send_json(200, {"unlocks": results})

    # Test controls -------------------------------------------------------------------------

    def handle_mock(self, method, path, query):
        if path == "/__mock/echo":
            return self.send_json(200, {"method": method, "path": self.path,
                                        "headers": dict(self.headers.items()),
                                        "body": self.body.decode("utf-8", "replace")})
        if path == "/__mock/offline-sessions" and method == "GET":
            with STATE.lock:
                sessions = [{"sessionId": session_id, "unlocks": recorded["unlocks"]}
                            for session_id, recorded in STATE.offline.items()]
            return self.send_json(200, {"sessions": sessions})
        if path == "/__mock/sleep":
            time.sleep(int(query.get("ms", ["1000"])[0]) / 1000)
            return self.send_json(200, {"slept": True})
        if path == "/__mock/fail" and method == "POST":
            failure = json.loads(self.body)
            with STATE.lock:
                STATE.failures.setdefault(failure["path"], []).extend(
                    [failure] * int(failure.get("times", 1)))
            return self.send_empty()
        return self.send_problem(404)


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        # A client closing its connection (e.g. a timed-out request) isn't a server error.
        if isinstance(sys.exc_info()[1], (ConnectionResetError, ConnectionAbortedError,
                                          BrokenPipeError)):
            return
        super().handle_error(request, client_address)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, default=0)
    parser.add_argument("--run", action="store_true")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    arguments = parser.parse_args()

    server = Server(("127.0.0.1", arguments.port), Handler)
    url = "http://127.0.0.1:%d" % server.server_address[1]

    if not arguments.run:
        print("Mock SDK API listening on " + url, flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
        return 0

    command = arguments.command[1:] if arguments.command[:1] == ["--"] else arguments.command
    if not command:
        parser.error("--run needs a command after --")
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    environment = dict(os.environ, RCA_MOCK_SERVER_URL=url)
    command = [argument.replace("{url}", url) for argument in command]
    status = subprocess.call(command, env=environment)
    server.shutdown()
    return status


if __name__ == "__main__":
    sys.exit(main())
