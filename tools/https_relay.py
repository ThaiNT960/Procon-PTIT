"""Verified-TLS loopback fallback for hosts where Schannel cannot send HTTPS."""
import argparse
import http.server
import json
import os
import hmac
import time
import threading
import urllib.parse
import urllib.error
import urllib.request

parser = argparse.ArgumentParser()
parser.add_argument("--origin", required=True)
parser.add_argument("--port", required=True, type=int)
parser.add_argument("--match", required=True)
args = parser.parse_args()
token = os.environ["HEXUDON_TOKEN"]
origin = args.origin.rstrip("/")
parts = urllib.parse.urlsplit(origin)
if (parts.scheme != 'https' or not parts.hostname or parts.username or parts.password or
        parts.path or parts.query or parts.fragment):
    parser.error('HTTPS origin without credentials or path required')
local_key = os.environ['HEXUDON_RELAY_KEY']
diagnostic_path = os.environ.get('HEXUDON_RELAY_LOG')
diagnostic_lock = threading.Lock()
def diagnostic(event, **fields):
    if not diagnostic_path:
        return
    try:
        record = dict(event=event, unixMs=time.time_ns()//1000000, **fields)
        # Error strings are untrusted; remove both upstream and local credentials.
        for name, value in record.items():
            if isinstance(value, str):
                for secret in (token, local_key):
                    if secret:
                        value = value.replace(secret, '[REDACTED]')
                record[name] = value
        text = json.dumps(record, ensure_ascii=True, separators=(',', ':'))
        with diagnostic_lock, open(diagnostic_path, 'a', encoding='utf-8') as output:
            output.write(text+'\n')
    except Exception:
        pass  # Diagnostic failure must not change proxy/network behavior.
def error_details(error):
    cause = getattr(error, 'reason', error)
    return dict(exceptionType=type(error).__name__, causeType=type(cause).__name__,
                errno=getattr(cause, 'errno', None), winerror=getattr(cause, 'winerror', None),
                verifyCode=getattr(cause, 'verify_code', None), detail=str(cause)[:2048])
class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *_args, **_kwargs):
        return None
opener = urllib.request.build_opener(NoRedirect())
# Read-only TLS preflight; no team token or match request is sent.
preflight_begin = time.monotonic()
diagnostic('preflight-start', origin=origin, match=args.match)
try:
    with opener.open(origin, timeout=5) as preflight:
        preflight.read(1)
        diagnostic('preflight-complete', status=preflight.status,
                   durationMs=round((time.monotonic()-preflight_begin)*1000))
except urllib.error.HTTPError as error:
    diagnostic('preflight-http-error', status=error.code,
               durationMs=round((time.monotonic()-preflight_begin)*1000))
    pass
except Exception as error:
    diagnostic('preflight-failed', **error_details(error),
               durationMs=round((time.monotonic()-preflight_begin)*1000))
    raise

class Relay(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def handle(self):
        try:
            super().handle()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass  # Client cancellation/close after a completed response.
    def reject(self, status):
        self.send_response(status)
        self.send_header('Content-Length', '2')
        self.end_headers()
        self.wfile.write(b'{}')
        diagnostic('local-rejected', status=status) # Do not log untrusted paths/headers.
    def relay(self):
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if length < 0 or length > 8 * 1024 * 1024:
                raise ValueError('body too large')
        except ValueError:
            self.close_connection = True
            self.reject(413); return
        body = self.rfile.read(length) if length else None
        if not hmac.compare_digest(self.headers.get('Authorization', ''), 'Bearer ' + local_key):
            self.reject(403); return
        if self.path not in {f'/api/v1/matches/{args.match}/{suffix}' for suffix in
                            ('setup','assignment','start','state','actions','result')}:
            self.reject(404); return
        request = urllib.request.Request(origin + self.path, data=body, method=self.command,
            headers={"Authorization": "Bearer " + token, "Accept": "application/json",
                     "Content-Type": "application/json"})
        begin = time.monotonic()
        sent_unix_ms = time.time_ns()//1000000
        failure = {}
        try:
            with opener.open(request, timeout=3) as response:
                payload = response.read(8 * 1024 * 1024 + 1)
                status = response.status
                headers = response.headers
        except urllib.error.HTTPError as error:
            payload, status, headers = error.read(), error.code, error.headers
        except (urllib.error.URLError, OSError) as error:
            failure = error_details(error)
            payload = json.dumps({"reason": "E_RELAY_UPSTREAM"}).encode()
            status, headers = 503, {}
        try:
            self.send_response(status)
            for name in ("Content-Type", "Retry-After"):
                value = headers.get(name)
                if value: self.send_header(name, value)
            if status == 503: self.send_header("Retry-After", "1")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        diagnostic('upstream-result', method=self.command, endpoint=self.path,
                   sentUnixMs=sent_unix_ms, durationMs=round((time.monotonic()-begin)*1000),
                   status=status, serverDate=headers.get('Date', ''),
                   retryAfter=headers.get('Retry-After', ''), **failure)
    do_GET = relay
    do_POST = relay
    def log_message(self, *_):
        pass

server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), Relay)
diagnostic('listening', port=server.server_port)
print(server.server_port, flush=True)
server.serve_forever()
