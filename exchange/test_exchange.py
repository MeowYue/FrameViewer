"""Offline delivery, HTTP authorization, routing isolation and resumable queue tests."""
import hashlib
import http.client
import io
import json
from pathlib import Path
import secrets
import tempfile
import threading
import unittest
import uuid

import protocol
from server import Exchange
from storage import Spool, Problem


class ExchangeTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.directory = Path(self.tmp.name)
        self.secret = secrets.token_urlsafe(32)
        self.data = b'FrameViewer test payload' * 10000
        self.headers = {'Authorization': 'Bearer ' + self.secret}
        self.start()

    def start(self):
        self.spool = Spool(self.directory, 4 * len(self.data))
        self.server = Exchange(('127.0.0.1', 0), self.spool, hashlib.sha256(self.secret.encode()).digest())
        self.worker = threading.Thread(target=lambda: self.server.serve_forever(poll_interval=0.01))
        self.worker.start()

    def stop(self):
        self.server.shutdown()
        self.server.server_close()
        self.worker.join()
        self.spool.close()

    def tearDown(self):
        self.stop()
        self.tmp.cleanup()

    def req(self, method, path, data=None, headers=None, authorized=True):
        conn = http.client.HTTPConnection('127.0.0.1', self.server.server_port, timeout=5)
        try:
            fields = dict(self.headers) if authorized else {}
            fields.update(headers or {})
            conn.request(method, path, body=data, headers=fields)
            res = conn.getresponse()
            payload = res.read()
            return res.status, json.loads(payload) if res.getheader('Content-Type') == 'application/json' else payload
        finally:
            conn.close()

    def rpc(self, method, params=None, headers=None):
        req = {'jsonrpc': '2.0', 'id': 1, 'method': method, 'params': params or {}}
        status, obj = self.req('POST', '/mcp', json.dumps(req).encode(),
                               {'Content-Type': 'application/json', **(headers or {})})
        self.assertEqual(status, 200, obj)
        return obj['result']

    def tool(self, name, args):
        return self.rpc('tools/call', {'name': name, 'arguments': args})

    def reserve(self, ip, key=None):
        args = {'title': '手腕修正', 'size_bytes': len(self.data), 'target_ip': ip,
                'request_id': key or str(uuid.uuid4())}
        result = self.tool('submit_review', args)
        self.assertFalse(result['isError'], result)
        return json.loads(result['content'][0]['text'])

    def put(self, result, data):
        return self.req('PUT', result['upload_path'], data, {'Content-Type': 'application/octet-stream'})

    def test_discover_and_kit(self):
        init = self.rpc('initialize', {'protocolVersion': '2025-11-25', 'capabilities': {},
                                       'clientInfo': {'name': 'tester', 'version': '1'}})
        self.assertIn('resources', init['capabilities'])
        metadata = {'io.modelcontextprotocol/protocolVersion': protocol.CURRENT,
                    'io.modelcontextprotocol/clientInfo': {'name': 'tester', 'version': '1'},
                    'io.modelcontextprotocol/clientCapabilities': {}}
        info = self.rpc('server/discover', {'_meta': metadata},
                        {'MCP-Protocol-Version': protocol.CURRENT, 'Mcp-Method': 'server/discover'})
        self.assertIn(protocol.CURRENT, info['supportedVersions'])
        listed = self.rpc('resources/list')['resources']
        self.assertEqual(len(listed), 3)
        for item in listed:
            uri = item['uri']
            part = uri.rsplit('/', 1)[1]
            res = self.rpc('resources/read', {'uri': uri})['contents'][0]
            got = self.tool('get_review_kit', {'part': part})['content'][0]['text']
            self.assertEqual(res['text'], (protocol.ROOT / protocol.PARTS[part][0]).read_text(encoding='utf-8'))
            self.assertEqual(got, res['text'])
        self.assertTrue(self.tool('get_review_kit', {'part': 'other'})['isError'])

    def test_delivery_recovery_and_repeat(self):
        key = str(uuid.uuid4())
        receipt = self.reserve('::ffff:127.0.0.1', key)
        self.assertEqual(self.req('GET', '/v1/inbox/next')[0], 204)
        self.assertEqual(self.put(receipt, self.data)[0], 201)
        self.assertEqual(self.put(receipt, self.data)[0], 200)
        self.assertEqual(self.put(receipt, b'x' * len(self.data))[0], 409)
        self.stop()
        self.start()
        review_id = receipt['review_id']
        target = '/v1/inbox/' + review_id
        self.assertEqual(self.req('GET', '/v1/inbox/next')[1]['review_id'], review_id)
        self.assertEqual(self.req('GET', target + '/package'), (200, self.data))
        self.assertEqual(self.req('GET', '/v1/inbox/next')[1]['review_id'], review_id)
        for _ in range(2):
            self.assertEqual(self.req('POST', target + '/ack', b'{}', {'Content-Type': 'application/json'})[0], 200)
        self.assertEqual(self.req('GET', '/v1/inbox/next')[0], 204)
        self.assertFalse(self.spool.blob(review_id).exists())
        self.assertEqual(self.reserve('127.0.0.1', key)['status'], 'delivered')
        self.assertEqual(self.put(receipt, self.data)[1]['status'], 'delivered')
        self.assertEqual(self.req('GET', '/v1/status')[1]['states']['delivered']['count'], 1)

    def test_peer_isolation_and_credentials(self):
        key = str(uuid.uuid4())
        private = self.reserve('192.0.2.117', key)
        self.assertEqual(self.put(private, self.data)[0], 201)
        target = '/v1/inbox/' + private['review_id']
        forwarded = {'X-Forwarded-For': '192.0.2.117', 'Content-Type': 'application/json'}
        self.assertEqual(self.req('GET', '/v1/whoami', headers=forwarded)[1]['ip'], '127.0.0.1')
        self.assertEqual(self.req('GET', '/v1/inbox/next', headers=forwarded)[0], 204)
        self.assertEqual(self.req('GET', target + '/package', headers=forwarded)[0], 404)
        self.assertEqual(self.req('POST', target + '/ack', b'{}', forwarded)[0], 404)
        self.assertEqual(self.req('POST', target + '/reject', b'{}', forwarded)[0], 404)
        self.assertEqual(self.spool.next_review('192.0.2.117')['review_id'], private['review_id'])
        self.assertTrue(self.tool('submit_review', {'title': 'different', 'size_bytes': len(self.data),
                                                   'target_ip': '192.0.2.117', 'request_id': key})['isError'])
        for path in ['/v1/status', '/v1/whoami', target + '/package', '/v1/inbox/next']:
            self.assertEqual(self.req('GET', path, authorized=False)[0], 401)
        self.assertEqual(self.req('GET', '/v1/status', headers={'Origin': 'http://other.invalid'})[0], 403)
        self.assertEqual(self.req('GET', '/')[0], 200)
        self.assertNotIn(self.secret, str(self.req('GET', '/v1/status')))
        local = self.reserve('127.0.0.1')
        self.put(local, self.data)
        self.assertEqual(self.req('POST', '/v1/inbox/' + local['review_id'] + '/reject', b'{}',
                                  {'Content-Type': 'application/json'})[1]['status'], 'rejected')
        self.assertEqual(self.req('GET', '/v1/inbox/next')[0], 204)
        self.assertEqual(self.reserve('192.0.2.117', key)['status'], 'queued')

    def test_partial_upload_and_quota(self):
        for invalid in ['localhost', 'http://127.0.0.1:123', '0.0.0.0', '224.0.0.1', '255.255.255.255', '::ffff:255.255.255.255']:
            self.assertTrue(self.tool('submit_review', {'target_ip': invalid, 'title': 'test', 'size_bytes': 1})['isError'])
        receipt = self.reserve('127.0.0.1')
        with self.assertRaises(Problem):
            self.spool.upload(receipt['review_id'], len(self.data), io.BytesIO(self.data[:10]), lambda: None)
        self.assertEqual(list(self.spool.blobs.iterdir()), [])
        self.assertEqual(self.req('GET', '/v1/inbox/next')[0], 204)
        self.assertEqual(self.put(receipt, self.data)[0], 201)
        too_big = {'title': 'quota', 'size_bytes': self.spool.quota, 'target_ip': '127.0.0.1'}
        self.assertTrue(self.tool('submit_review', too_big)['isError'])
        with self.assertRaises(ValueError):
            Spool(self.directory, self.spool.quota)


if __name__ == '__main__':
    unittest.main()
