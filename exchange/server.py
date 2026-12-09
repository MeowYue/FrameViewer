#!/usr/bin/env python3
"""Run the FrameViewer store-and-forward exchange with Python 3.9+."""
import argparse
import base64
import hashlib
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import logging
import os
from pathlib import Path
import re
import secrets
import shutil
import socket
import sqlite3
import ssl
import sys
import threading
from urllib.parse import parse_qs, urlsplit

import protocol
from storage import BLOCK, Problem, Spool, address, identifier, receiver_name


def token_for(directory, token_file):
    env = os.environ.get('FRAMEVIEWER_EXCHANGE_TOKEN')
    if token_file and env:
        raise ValueError('Choose one token source: --token-file or FRAMEVIEWER_EXCHANGE_TOKEN.')
    if env is None:
        path = token_file or (directory / 'exchange.token')
        if not token_file:
            directory.mkdir(mode=0o700, parents=True, exist_ok=True)
            try:
                fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            except FileExistsError:
                pass
            else:
                with os.fdopen(fd, 'w', encoding='ascii') as out:
                    out.write(secrets.token_urlsafe(32) + '\n')
        if os.name == 'posix' and path.stat().st_mode & 0o077:
            raise ValueError('Token file must be private (chmod 600).')
        with path.open('rb') as file:
            raw_token = file.read(4097)
        if len(raw_token) > 4096:
            raise ValueError('Token file is too large.')
        env = raw_token.decode('ascii').strip()
    if not re.fullmatch(r'[!-~]{1,1024}', env):
        raise ValueError('The bearer token must be 1–1024 printable ASCII characters with no spaces.')
    return hashlib.sha256(env.encode('ascii')).digest()


class Exchange(ThreadingHTTPServer):
    daemon_threads = False
    allow_reuse_address = True
    request_queue_size = 32

    def __init__(self, bind, spool, token_digest, tls_context=None):
        self.address_family = socket.AF_INET6 if ':' in bind[0] else socket.AF_INET
        self.slots = threading.BoundedSemaphore(32)
        self.spool, self.token_digest, self.tls_context = spool, token_digest, tls_context
        super().__init__(bind, Request)

    def process_request(self, request, client_address):
        if not self.slots.acquire(blocking=False):
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, client_address)
        except BaseException:
            self.slots.release()
            raise

    def process_request_thread(self, request, client_address):
        try:
            request.settimeout(45)
            if self.tls_context:
                request = self.tls_context.wrap_socket(request, server_side=True)
            super().process_request_thread(request, client_address)
        except (ssl.SSLError, OSError):
            request.close()
        finally:
            self.slots.release()


class Request(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    server_version = 'FrameViewerExchange/1'
    sys_version = ''

    def log_message(self, format, *args):
        pass  # URLs and credentials do not belong in the access log.

    def handle_expect_100(self):
        return True  # Confirm authorization and the reserved size first.

    def headers_for(self, status, mime, length, extra=None):
        self.response_started = True
        self.send_response(status)
        self.send_header('Content-Length', str(length))
        if mime:
            self.send_header('Content-Type', mime)
        self.send_header('Cache-Control', 'no-store')
        self.send_header('X-Content-Type-Options', 'nosniff')
        self.send_header('Referrer-Policy', 'no-referrer')
        self.send_header('Content-Security-Policy',
                         "default-src 'none'; style-src 'self'; script-src 'self'; connect-src 'self'; frame-ancestors 'none'")
        self.send_header('Connection', 'close')
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()

    def respond(self, status, value=None, extra=None):
        body = json.dumps(value, ensure_ascii=False, separators=(',', ':')).encode() if value is not None else b''
        self.headers_for(status, 'application/json' if body else None, len(body), extra)
        if body:
            self.wfile.write(body)

    def size(self, limit=None):
        if self.headers.get('Transfer-Encoding'):
            raise Problem(400, 'A fixed Content-Length is required.')
        lengths = self.headers.get_all('Content-Length', [])
        if not lengths:
            raise Problem(411, 'Content-Length is required.')
        if len(lengths) != 1 or not re.fullmatch(r'[0-9]{1,15}', lengths[0]):
            raise Problem(400, 'Invalid Content-Length.')
        size = int(lengths[0])
        if limit is not None and size > limit:
            raise Problem(413, 'Request is too large.')
        return size

    def expect_continue(self):
        if self.headers.get('Expect', '').lower() == '100-continue':
            self.send_response_only(100)
            self.end_headers()

    def read_json(self, limit=128 * 1024):
        if self.headers.get_content_type() != 'application/json':
            raise Problem(415, 'Use application/json.')
        size = self.size(limit)
        self.expect_continue()
        try:
            data = self.rfile.read(size)
            if len(data) != size:
                raise ValueError()
            result = json.loads(data.decode('utf-8'))
            # Reject unpaired UTF-16 surrogates, including those supplied as JSON escapes.
            json.dumps(result, ensure_ascii=False).encode('utf-8')
            return result
        except (ValueError, RecursionError):
            raise Problem(400, 'Invalid UTF-8 JSON payload.') from None

    def serve(self):
        self.response_started = False
        self.close_connection = True
        try:
            self.route()
        except Problem as problem:
            if not self.response_started:
                extra = {'WWW-Authenticate': 'Bearer realm="FrameViewer Exchange"'} if problem.status == 401 else None
                self.respond(problem.status, {'error': str(problem)}, extra)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, TimeoutError):
            pass
        except (sqlite3.Error, OSError):
            logging.exception('Exchange storage or socket operation failed')
            if not self.response_started:
                self.respond(503, {'error': 'Exchange storage is unavailable.'})

    do_POST = do_GET = do_PUT = do_DELETE = serve

    def receiver(self):
        ids = self.headers.get_all('FrameViewer-Receiver-Id', [])
        names = self.headers.get_all('FrameViewer-Receiver-Name', [])
        if not ids and not names:
            return None, None
        if len(ids) != 1 or len(names) != 1 or len(names[0]) > 900:
            raise Problem(400, 'Supply one receiver ID and name.')
        try:
            name = base64.b64decode(names[0], validate=True).decode('utf-8')
        except (ValueError, UnicodeError):
            raise Problem(400, 'Invalid encoded receiver name.') from None
        return identifier(ids[0]), receiver_name(name)

    def route(self):
        path, separator, query = self.path.partition('?')
        if '#' in self.path or not path.startswith('/') or (separator and not path.startswith('/v1/mirror/')):
            raise Problem(400, 'Unexpected request path or query.')
        if self.headers.get('Expect', '').lower() not in ('', '100-continue'):
            raise Problem(417, 'Unsupported expectation.')
        if 'Origin' in self.headers:
            try:
                origin = urlsplit(self.headers['Origin'])
            except ValueError:
                raise Problem(403, 'Invalid Origin.') from None
            scheme = 'https' if self.server.tls_context else 'http'
            if (origin.scheme != scheme or not origin.netloc or origin.netloc.lower() != self.headers.get('Host', '').lower()
                    or origin.path or origin.query or origin.fragment):
                raise Problem(403, 'Origin does not match this exchange.')
        static = {'/': ('status.html', 'text/html; charset=utf-8'), '/status.css': ('status.css', 'text/css'),
                  '/status.js': ('status.js', 'text/javascript; charset=utf-8')}
        if path in static and self.command == 'GET':
            filename, mime = static[path]
            body = Path(__file__).with_name(filename).read_bytes()
            self.headers_for(200, mime, len(body))
            self.wfile.write(body)
            return
        credentials = self.headers.get_all('Authorization', [])
        value = credentials[0] if len(credentials) == 1 else ''
        if value[:7].lower() != 'bearer ' or not hmac.compare_digest(
                hashlib.sha256(value[7:].encode('latin1')).digest(), self.server.token_digest):
            raise Problem(401, 'A valid exchange bearer token is required.')
        spool = self.server.spool
        peer = address(self.client_address[0])
        if path == '/mcp':
            if self.command != 'POST':
                self.headers_for(405, None, 0, {'Allow': 'POST'})
                return
            try:
                payload = self.read_json()
            except Problem as problem:
                if problem.status != 400:
                    raise
                self.respond(400, {'jsonrpc': '2.0', 'id': None,
                                   'error': {'code': -32700, 'message': 'Invalid JSON request.'}})
                return
            self.respond(*protocol.handle(payload, self.headers, spool, peer))
            return
        if path == '/v1/whoami' and self.command == 'GET':
            device, name = self.receiver()
            with spool.lock, spool.db:
                spool.heartbeat(peer, device, name)
            self.respond(200, {'ip': peer, 'receiver_id': device, 'display_name': name} if device else {'ip': peer})
            return
        if path == '/v1/receivers' and self.command == 'GET':
            self.respond(200, spool.list_receivers())
            return
        if path == '/v1/status' and self.command == 'GET':
            self.respond(200, spool.status())
            return
        if path == '/v1/inbox/next' and self.command == 'GET':
            review = spool.next_review(peer, *self.receiver())
            self.respond(200 if review else 204, review)
            return
        parts = path.strip('/').split('/')
        if parts[:2] == ['v1', 'mirror']:
            if self.command != 'GET':
                self.headers_for(405, None, 0, {'Allow': 'GET'})
                return
            listing = path == '/v1/mirror/reviews'
            if not listing and not (len(parts) == 4 and parts[3] == 'package'):
                raise Problem(404, 'Unknown mirror route.')
            try:
                fields = parse_qs(query, keep_blank_values=True, strict_parsing=True, max_num_fields=2)
            except ValueError:
                raise Problem(400, 'Invalid mirror query.') from None
            allowed = {'target_ip', 'before'} if listing else {'target_ip'}
            if set(fields) - allowed or any(len(values) != 1 for values in fields.values()):
                raise Problem(400, 'Invalid mirror query fields.')
            target = address(fields.get('target_ip', [None])[0])
            if listing:
                self.respond(200, spool.mirror(target, fields.get('before', [None])[0]))
            else:
                self.send_package(target, identifier(parts[2]), mirror=True)
            return
        if len(parts) == 3 and parts[:2] == ['v1', 'uploads'] and self.command == 'PUT':
            if self.headers.get_content_type() != 'application/octet-stream':
                raise Problem(415, 'Use application/octet-stream.')
            self.respond(*spool.upload(identifier(parts[2]), self.size(), self.rfile, self.expect_continue))
            return
        if len(parts) == 4 and parts[:2] == ['v1', 'inbox']:
            review_id = identifier(parts[2])
            if parts[3] == 'package' and self.command == 'GET':
                self.send_package(peer, review_id, device=self.receiver()[0])
                return
            if parts[3] in ('ack', 'reject') and self.command == 'POST':
                data = self.read_json(4096)
                if not isinstance(data, dict):
                    raise Problem(400, 'Expected a JSON object.')
                self.respond(200, spool.finish(peer, review_id, 'delivered' if parts[3] == 'ack' else 'rejected', self.receiver()[0]))
                return
        raise Problem(404, 'Unknown exchange route.')

    def send_package(self, target, review_id, mirror=False, device=None):
        with self.server.spool.download(target, review_id, mirror=mirror, device=device) as (file, size):
            self.headers_for(200, 'application/octet-stream', size)
            shutil.copyfileobj(file, self.wfile, BLOCK)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bind', default='0.0.0.0', help='Listen address (default: %(default)s)')
    parser.add_argument('--port', type=int, default=45782)
    parser.add_argument('--data-dir', type=Path, default=Path.home() / '.frameviewer-exchange')
    parser.add_argument('--token-file', type=Path, help='Private file containing the shared exchange bearer token')
    parser.add_argument('--quota-gib', type=int, default=64, help='Total quota for reservations and stored packages in GiB')
    parser.add_argument('--tls-cert', type=Path, help='PEM certificate for built-in HTTPS')
    parser.add_argument('--tls-key', type=Path, help='PEM private key for built-in HTTPS')
    args = parser.parse_args()
    if not 0 <= args.port <= 65535 or not 1 <= args.quota_gib <= 1024:
        parser.error('Choose a port in 0–65535 and quota in 1–1024 GiB.')
    if bool(args.tls_cert) != bool(args.tls_key):
        parser.error('Supply both --tls-cert and --tls-key for HTTPS.')
    try:
        ctx = None
        if args.tls_cert:
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(args.tls_cert, args.tls_key)
        digest = token_for(args.data_dir, args.token_file)
        store = Spool(args.data_dir, args.quota_gib * 1024 ** 3)
        try:
            with Exchange((args.bind, args.port), store, digest, ctx) as app:
                protocol_name = 'https' if ctx else 'http'
                host = '[' + args.bind + ']' if ':' in args.bind else args.bind
                print('FrameViewer Exchange serving {}://{}:{}'.format(protocol_name, host, app.server_port), flush=True)
                try:
                    app.serve_forever()
                except KeyboardInterrupt:
                    pass
        finally:
            store.close()
    except (OSError, UnicodeError, ValueError, sqlite3.Error) as exc:
        print('Exchange startup failed: ' + str(exc), file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
