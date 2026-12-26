"""python3 tools/test_chatgpt_setup.py : the sign-in's checks, without OpenAI or a puck."""
import hashlib
import json
import threading
import unittest
import urllib.parse
import urllib.request
from unittest import mock

import chatgpt_setup as s

# A throwaway 1024-bit test key, made from two fixed primes below; it protects nothing.
P, Q = 2**521 - 1, 2**607 - 1
N, E, D = P * Q, 65537, pow(65537, -1, (P - 1) * (Q - 1))


def big(n):
    return s.b64(n.to_bytes((n.bit_length() + 7) // 8, "big"))


KEYS = [{"kid": "k", "kty": "RSA", "n": big(N), "e": big(E)}]


def token(**change):
    claims = {"iss": s.ISSUER, "aud": "oaiapp_1", "exp": 2000, "nonce": "n", "email": "a@example.com", **change}
    m = s.b64(json.dumps({"alg": "RS256", "kid": "k"}).encode()) + "." + s.b64(json.dumps(claims).encode())
    size = (N.bit_length() + 7) // 8
    dig = bytes.fromhex("3031300d060960864801650304020105000420") + hashlib.sha256(m.encode()).digest()
    pad = b"\x00\x01" + b"\xff" * (size - len(dig) - 3) + b"\x00" + dig
    return m + "." + s.b64(pow(int.from_bytes(pad, "big"), D, N).to_bytes(size, "big"))


class IdToken(unittest.TestCase):
    def test_good(self):
        self.assertEqual(s.check_id_token(token(), KEYS, "oaiapp_1", "n", 1000)["email"], "a@example.com")

    def test_bad(self):
        h, b, g = token().split(".")
        forged = h + "." + s.b64(json.dumps({"iss": s.ISSUER, "aud": "oaiapp_1", "exp": 9999, "nonce": "n"}).encode()) + "." + g
        for t in (token(iss="x"), token(aud="other"), token(exp=500), token(nonce="m"), forged, "", "a.b.c"):
            with self.assertRaises(s.Stop):
                s.check_id_token(t, KEYS, "oaiapp_1", "n", 1000)


class SignIn(unittest.TestCase):
    def go(self, client, answer, scope=s.SCOPES):
        """Plays the browser: comes back with `answer`, first with a wrong state, which must not count."""
        seen = {}

        def browser(url):
            q = {k: v[0] for k, v in urllib.parse.parse_qs(urllib.parse.urlparse(url).query).items()}
            seen.update(q)

            def visit():
                for state in ("wrong", q["state"]):
                    try:
                        urllib.request.urlopen(q["redirect_uri"] + "?" + urllib.parse.urlencode({**answer, "state": state})).read()
                    except urllib.error.HTTPError:
                        pass
            threading.Thread(target=visit).start()

        def fetch(url, form=None, bearer=""):
            if url == s.JWKS:
                return {"keys": KEYS}
            seen["form"] = form
            return {"id_token": token(aud=form["client_id"], nonce=seen["nonce"], exp=9e9), "scope": scope,
                    "access_token": "a", "refresh_token": "r"}

        with mock.patch.object(s.webbrowser, "open", browser), mock.patch.object(s, "fetch", fetch), mock.patch("builtins.print"):
            return s.sign_in(client, "urn:uuid:1"), seen

    def test_first_time(self):
        (client, t), seen = self.go("", {"code": "c", "client_id": "oaiapp_9"})
        self.assertEqual((client, t["refresh_token"]), ("oaiapp_9", "r"))
        self.assertEqual((seen["client_id"], seen["agent_name_hint"]), (s.NEW_CLIENT, "Pocket Puck"))
        self.assertEqual(seen["code_challenge"], s.b64(hashlib.sha256(seen["form"]["code_verifier"].encode()).digest()))

    def test_again(self):
        self.assertEqual(self.go("oaiapp_9", {"code": "c"})[0][0], "oaiapp_9")

    def test_refusals(self):
        for client, answer, scope in (("", {"code": "c"}, s.SCOPES), ("oaiapp_9", {"code": "c", "client_id": "oaiapp_8"}, s.SCOPES),
                                      ("", {"error": "access_denied"}, s.SCOPES), ("", {"code": "c", "client_id": "oaiapp_9"}, "openid")):
            with self.assertRaises(s.Stop):
                self.go(client, answer, scope)


class Zone(unittest.TestCase):
    def test_posix(self):
        self.assertRegex(s.time_zone(), r"^[A-Z<][^ ]+$")


if __name__ == "__main__":
    unittest.main()
