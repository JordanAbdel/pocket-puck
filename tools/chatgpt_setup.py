"""Signs the pocket puck in to ChatGPT, over USB.

  python3 tools/chatgpt_setup.py              sign in, and fill in anything missing
  python3 tools/chatgpt_setup.py --speech     change only the speech key
  python3 tools/chatgpt_setup.py --wipe       erase everything on the puck

On a Mac, double-click "Set up puck.command" instead. Needs Python 3.9+ and pyserial.
The sign-in happens on OpenAI's own page in your browser; this program never sees a password.
What it receives goes straight onto the puck and is not kept on the computer.
"""

from __future__ import annotations

import argparse
import base64
import getpass
import hashlib
import hmac
import http.server
import json
import secrets
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid
import webbrowser
from pathlib import Path

ISSUER = "https://auth.openai.com"
AUTHORIZE = ISSUER + "/api/accounts/authorize"
TOKEN = ISSUER + "/api/accounts/oauth/token"
JWKS = ISSUER + "/.well-known/jwks.json"
API = "https://api.openai.com/v1"
NEW_CLIENT = "dynamic_agent_client"
SHARING = "chatgpt.tokens.use.direct"
SCOPES = f"openid profile email offline_access resource.invoke {SHARING}"
AGENT = "PocketPuck/1.0"
WAIT_S = 300


class Stop(Exception):
    """Something the person has to know about; shown without a traceback."""


# ---------- the puck ----------

class Puck:
    def __init__(self, port: str | None):
        import serial
        from serial.tools import list_ports

        if not port:
            found = [p.device for p in list_ports.comports() if p.vid == 0x303A]
            if not found:
                raise Stop("No puck found. Plug it in with a USB-C cable that carries data, and wake it up.")
            if len(found) > 1:
                raise Stop("More than one found; pick one with --port: " + ", ".join(found))
            port = found[0]
        self.s = serial.Serial(port, 115200, timeout=0.2)

    def command(self, line: str, expect: str, timeout: float = 5.0) -> list[str]:
        """The lines up to and including 'OK <expect>'. Never repeats the line in an error: it may hold a secret."""
        self.s.reset_input_buffer()
        self.s.write((line + "\n").encode())
        end, got = time.monotonic() + timeout, ""
        while time.monotonic() < end:
            got += self.s.read(512).decode(errors="replace")
            lines = got.splitlines()
            for i, ln in enumerate(lines):
                if ln.strip() == "OK " + expect:
                    return lines[: i + 1]
                if ln.startswith("ERR"):
                    raise Stop(f"The puck refused '{expect}'.")
        raise Stop("The puck did not answer. Unplug it, plug it back in and try again.")

    def show(self) -> dict[str, str]:
        for tries in range(4):  # opening the port may have restarted it
            try:
                lines = self.command("show", "show", 4)
                break
            except Stop:
                if tries == 3:
                    raise
        found = dict(ln.split(" = ", 1) if " = " in ln else (ln.rstrip(" ="), "") for ln in lines if " =" in ln)
        if "client_id" not in found:
            raise Stop("This puck does not have the ChatGPT firmware.")
        return found

    def set(self, key: str, value: str) -> None:
        if any(ord(c) < 32 for c in value):
            raise Stop(f"'{key}' holds a character the puck cannot store.")
        self.command(f"set {key} {value}", key)


# ---------- HTTPS ----------

def fetch(url: str, form: dict[str, str] | None = None, bearer: str = "") -> dict:
    headers = {"User-Agent": AGENT, "Accept": "application/json"}
    if bearer:
        headers["Authorization"] = "Bearer " + bearer
    data = urllib.parse.urlencode(form).encode() if form else None
    try:
        with urllib.request.urlopen(urllib.request.Request(url, data, headers), timeout=30) as r:
            return json.load(r)
    except urllib.error.HTTPError as e:
        try:
            m = json.loads(e.read())
            err = m.get("error")
            why = (err.get("code") or err.get("message")) if isinstance(err, dict) else (m.get("error_description") or err or m.get("detail"))
        except (ValueError, AttributeError):
            why = ""
        raise Stop(f"OpenAI answered {e.code}{': ' + str(why) if why else ''}.") from None
    except (urllib.error.URLError, TimeoutError) as e:
        raise Stop(f"Can't reach OpenAI ({getattr(e, 'reason', e)}).") from None


# ---------- signing in ----------

def b64(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


def unb64(text: str) -> bytes:
    return base64.urlsafe_b64decode(text + "=" * (-len(text) % 4))


def check_id_token(token: str, keys: list[dict], client_id: str, nonce: str, now: float | None = None) -> dict:
    """OpenID Connect's checks: signed by OpenAI (RS256), for this puck, for this sign-in, still valid."""
    now = time.time() if now is None else now
    try:
        head, body, sig = token.split(".")
        header, claims = json.loads(unb64(head)), json.loads(unb64(body))
        key = next(k for k in keys if k.get("kid") == header.get("kid") and k.get("kty") == "RSA")
        n, e = (int.from_bytes(unb64(key[x]), "big") for x in ("n", "e"))
        size = (n.bit_length() + 7) // 8
        digest = bytes.fromhex("3031300d060960864801650304020105000420") + hashlib.sha256(f"{head}.{body}".encode()).digest()
        want = b"\x00\x01" + b"\xff" * (size - len(digest) - 3) + b"\x00" + digest
        raw = unb64(sig)
        signed = len(raw) == size and hmac.compare_digest(pow(int.from_bytes(raw, "big"), e, n).to_bytes(size, "big"), want)
        aud = claims.get("aud")
        ok = (header.get("alg") == "RS256" and signed and claims.get("iss") == ISSUER
              and client_id in (aud if isinstance(aud, list) else [aud])
              and claims["exp"] > now - 60 and hmac.compare_digest(str(claims.get("nonce")), nonce))
    except (ValueError, KeyError, StopIteration, TypeError):
        ok = False
    if not ok:
        raise Stop("The sign-in could not be verified, so nothing was saved. Please try again.")
    return claims


def wait_for_browser(url_for, state: str) -> dict[str, str]:
    """Opens the sign-in page and waits for the browser to come back to this computer."""
    got: dict[str, str] = {}

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            u = urllib.parse.urlparse(self.path)
            q = {k: v[0] for k, v in urllib.parse.parse_qs(u.query).items()}
            mine = u.path == "/auth/callback" and hmac.compare_digest(q.get("state", ""), state)
            if mine and not got:
                got.update(q)
            text = ("Not found." if not mine else "Nearly done. You can close this page and go back to the setup window."
                    if "code" in q else "The sign-in was not finished. Go back to the setup window.")
            page = f"<!doctype html><meta charset=utf-8><title>Pocket puck</title><body style='font:20px system-ui;margin:15vh auto;max-width:26em'>{text}"
            self.send_response(200 if mine else 404)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Referrer-Policy", "no-referrer")
            self.end_headers()
            self.wfile.write(page.encode())

        def log_message(self, *a):  # the address holds the sign-in code
            pass

    try:
        server = http.server.HTTPServer(("127.0.0.1", 1455), Handler)
    except OSError:  # Codex uses the same port while it signs in; any port is allowed
        server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
    with server:
        back = f"http://127.0.0.1:{server.server_port}/auth/callback"
        url = url_for(back)
        print("\nYour browser opens now. Sign in to the ChatGPT account the puck should use, and allow it.")
        print("If no page opens, copy this address into a browser on this computer:\n\n" + url + "\n")
        webbrowser.open(url)
        server.timeout = 1
        end = time.monotonic() + WAIT_S
        while not got and time.monotonic() < end:
            server.handle_request()
    if not got:
        raise Stop("Nobody signed in within 5 minutes. Run this again when ready.")
    if "code" not in got:
        raise Stop("The sign-in was not finished: " + (got.get("error_description") or got.get("error") or "no reason given"))
    got["redirect_uri"] = back
    return got


def sign_in(client_id: str, host_id: str) -> tuple[str, dict]:
    """Returns the puck's client ID and its tokens."""
    verifier, state, nonce = secrets.token_urlsafe(64), secrets.token_urlsafe(32), secrets.token_urlsafe(32)

    def url_for(back: str) -> str:
        q = {"response_type": "code", "client_id": client_id or NEW_CLIENT, "redirect_uri": back, "scope": SCOPES,
             "resource": API, "state": state, "nonce": nonce, "code_challenge_method": "S256",
             "code_challenge": b64(hashlib.sha256(verifier.encode()).digest()), "ext_agent_host_id": host_id}
        if not client_id:
            q["agent_name_hint"] = "Pocket Puck"
        return AUTHORIZE + "?" + urllib.parse.urlencode(q)

    got = wait_for_browser(url_for, state)
    issued = got.get("client_id") or client_id
    if not issued or issued == NEW_CLIENT:
        raise Stop("OpenAI did not finish registering the puck. Please try again.")
    if client_id and issued != client_id:
        raise Stop("OpenAI answered for a different puck. Try again with --new-account.")
    t = fetch(TOKEN, {"grant_type": "authorization_code", "client_id": issued, "code": got["code"],
                      "redirect_uri": got["redirect_uri"], "code_verifier": verifier, "resource": API})
    who = check_id_token(t.get("id_token", ""), fetch(JWKS).get("keys", []), issued, nonce)
    if SHARING not in t.get("scope", "").split():
        raise Stop("ChatGPT did not allow the puck to use your plan. It needs Go, Plus, Pro or Business, and your OK on the page.")
    if not t.get("access_token") or not t.get("refresh_token"):
        raise Stop("OpenAI sent an incomplete sign-in. Please try again.")
    print("Signed in" + (f" as {who['email']}." if who.get("email") else "."))
    return issued, t


def pick_model(access: str, now: str) -> str:
    models = [m for m in fetch(API + "/models", bearer=access).get("models", []) if m.get("visibility") == "list" and m.get("slug")]
    if not models:
        raise Stop("This ChatGPT account has no models the puck can use.")
    slugs = [m["slug"] for m in models]
    usual = slugs.index(now) if now in slugs else 0
    print("\nWhich model should answer? Smaller ones answer sooner.")
    for i, m in enumerate(models, 1):
        print(f"  {i}. {m.get('display_name') or m['slug']}")
    while True:
        a = input(f"Number [{usual + 1}]: ").strip()
        if not a:
            return slugs[usual]
        if a.isdigit() and 1 <= int(a) <= len(slugs):
            return slugs[int(a) - 1]


# ---------- the rest ----------

def time_zone() -> str:
    """This computer's time zone as the puck wants it (POSIX), e.g. AEST-10AEDT,M10.1.0,M4.1.0/3."""
    try:
        last = Path("/etc/localtime").read_bytes().rstrip(b"\n").rsplit(b"\n", 1)[-1].decode("ascii")
        return last if 3 < len(last) < 64 and last.isprintable() else ""
    except (OSError, UnicodeDecodeError):
        return ""


def ask_speech_key(have: bool) -> str:
    print("\nThe puck needs a second, separate key: ChatGPT sign-in does not cover turning speech into text.")
    print("A free one from Groq allows 100 questions a day: https://console.groq.com/keys")
    print("Recordings of what you say go to Groq to be written down.")
    return getpass.getpass("Paste the speech key (not shown" + ("; Enter keeps the one on the puck" if have else "; Enter skips it for now") + "): ").strip()


def run(a: argparse.Namespace) -> None:
    puck = Puck(a.port)
    now = puck.show()
    if a.wipe:
        print("This erases the ChatGPT sign-in, the speech key, all Wi-Fi networks and all conversations on the puck.")
        if input("Type WIPE to go ahead: ").strip() != "WIPE":
            raise Stop("Nothing changed.")
        puck.command("wipe", "wipe", 20)
        print("Erased. You can also remove 'Pocket Puck' in ChatGPT's settings, under connected apps.")
        return
    if not a.speech:
        host = now.get("host_id") or f"urn:uuid:{uuid.uuid4()}"
        client, tokens = sign_in("" if a.new_account else now["client_id"], host)
        model = pick_model(tokens["access_token"], now.get("model", ""))
        zone = time_zone()
        for key, value in (("host_id", host), ("client_id", client), ("model", model), ("tz", zone), ("refresh", tokens["refresh_token"])):
            if value:
                puck.set(key, value)
        print("The sign-in is on the puck.")
        place = input(f"\nWhich town is the puck in, for weather and the like? [{now.get('place') or 'skip'}]: ").strip()
        if place:
            puck.set("place", place)
    key = ask_speech_key(now.get("stt_key") == "(set)")
    if key:
        puck.set("stt_key", key)
    puck.command("reboot", "reboot")
    print("\nDone. The puck is restarting. Hold its bottom button and talk.")
    if not key and now.get("stt_key") != "(set)":
        print("It can't hear you until it has a speech key: run this again with --speech.")
    if not a.speech:
        print("Turn it on at least once a month, or ChatGPT signs it out and you need to run this again.")


def main() -> None:
    ap = argparse.ArgumentParser(description="Signs the pocket puck in to ChatGPT, over USB.")
    ap.add_argument("--port", help="the puck's USB port, if it is not found by itself")
    ap.add_argument("--speech", action="store_true", help="change only the speech key")
    ap.add_argument("--new-account", action="store_true", help="sign in to a different ChatGPT account")
    ap.add_argument("--wipe", action="store_true", help="erase everything on the puck")
    try:
        run(ap.parse_args())
    except Stop as e:
        sys.exit("\n" + str(e))
    except ImportError:
        sys.exit("pyserial is missing. Run: python3 -m pip install pyserial")
    except (KeyboardInterrupt, EOFError):
        sys.exit("\nStopped.")


if __name__ == "__main__":
    main()
