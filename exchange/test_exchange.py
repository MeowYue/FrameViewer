"""Offline delivery, HTTP authorization, routing isolation and resumable queue tests."""
import base64
import hashlib
import http.client
import io
import json
from pathlib import Path
import secrets
import sqlite3
import tempfile
import threading
import time
import unittest
import uuid
from unittest.mock import patch
from urllib.parse import urlencode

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

    def mirror(self, ip, before=None):
        fields = {'target_ip': ip}
        if before is not None:
            fields['before'] = before
        return self.req('GET', '/v1/mirror/reviews?' + urlencode(fields))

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
        pending = self.req('GET', '/v1/inbox/next')[1]
        self.assertEqual(pending['review_id'], review_id)
        self.assertGreater(pending['submitted_at'], 0)
        self.assertEqual(self.req('GET', target + '/package'), (200, self.data))
        self.assertEqual(self.req('GET', '/v1/inbox/next')[1]['review_id'], review_id)
        for _ in range(2):
            self.assertEqual(self.req('POST', target + '/ack', b'{}', {'Content-Type': 'application/json'})[0], 200)
        self.assertEqual(self.req('GET', '/v1/inbox/next')[0], 204)
        self.stop()
        self.start()
        self.assertTrue(self.spool.blob(review_id).exists())
        self.assertEqual(self.reserve('127.0.0.1', key)['status'], 'delivered')
        self.assertEqual(self.put(receipt, self.data)[1]['status'], 'delivered')
        status = self.req('GET', '/v1/status')[1]
        self.assertEqual(status['states']['delivered']['count'], 1)
        self.assertEqual(status['stored_bytes'], len(self.data))
        self.assertEqual(status['used_bytes'], len(self.data))
        self.assertEqual(status['reviews'][0]['submitted_at'], pending['submitted_at'])
        self.assertEqual(self.mirror('127.0.0.1'), (200, {'reviews': [{
            **pending, 'source_ip': '127.0.0.1'}], 'next_cursor': None}))
        self.assertEqual(self.req('GET', '/v1/mirror/' + review_id + '/package?target_ip=127.0.0.1'), (200, self.data))
        self.assertEqual(pending['sha256'], hashlib.sha256(self.data).hexdigest())
        self.assertEqual(self.req('GET', '/v1/inbox/next')[0], 204)
        self.spool.quota = len(self.data)
        self.assertTrue(self.tool('submit_review', {'title': '满额', 'size_bytes': 1, 'target_ip': '127.0.0.1'})['isError'])
        self.assertEqual(self.req('GET', '/v1/mirror/' + review_id + '/package?target_ip=127.0.0.1'), (200, self.data))

    def test_named_receiver_directory_and_routing(self):
        first, second = str(uuid.uuid4()), str(uuid.uuid4())
        def headers(device, name):
            return {'FrameViewer-Receiver-Id': device,
                    'FrameViewer-Receiver-Name': base64.b64encode(name.encode()).decode()}
        def register(device, name):
            return self.req('GET', '/v1/whoami', headers=headers(device, name))
        self.assertEqual(self.req('GET', '/v1/receivers', authorized=False)[0], 401)
        self.assertEqual(self.req('GET', '/v1/receivers')[1], {'receivers': []})
        self.assertEqual(register(first, '审核 🐈')[1]['receiver_id'], first)
        self.assertEqual(register(second, '审核 🐈')[0], 200)
        self.assertEqual(register(first, '办公室')[1]['display_name'], '办公室')
        self.assertEqual(register(first, 'invalid\rname')[0], 400)
        self.assertEqual(register('bad ID', '审核')[0], 400)
        self.assertEqual(self.req('GET', '/v1/whoami', headers={'FrameViewer-Receiver-Id': first})[0], 400)
        with self.spool.lock, self.spool.db:
            self.spool.db.execute("UPDATE devices SET seen=0 WHERE id=?", (first,))
        self.stop()
        self.start()
        peers = self.req('GET', '/v1/receivers')[1]
        self.assertEqual(peers, json.loads(self.tool('list_receivers', {})['content'][0]['text']))
        self.assertEqual([(r['display_name'], r['online']) for r in peers['receivers']], [('审核 🐈', True), ('办公室', False)])
        reservation = {'target_id': first, 'title': '校样', 'size_bytes': len(self.data), 'request_id': str(uuid.uuid4())}
        for invalid in ({**reservation, 'target_ip': '127.0.0.1'}, {**reservation, 'target_id': str(uuid.uuid4())}):
            self.assertTrue(self.tool('submit_review', invalid)['isError'])
        receipt = json.loads(self.tool('submit_review', reservation)['content'][0]['text'])
        self.assertEqual(self.put(receipt, self.data)[0], 201)
        package = '/v1/inbox/' + receipt['review_id'] + '/package'
        self.assertEqual(self.req('GET', '/v1/inbox/next', headers=headers(second, '审核 🐈'))[0], 204)
        self.assertEqual(self.req('GET', '/v1/inbox/next')[0], 204)
        self.assertEqual(self.req('GET', package, headers=headers(second, '审核 🐈'))[0], 404)
        self.assertEqual(self.req('GET', package)[0], 404)
        self.assertEqual(self.req('GET', package, headers=headers(first, '办公室')), (200, self.data))
        # A move to another VPN IP still receives the same named queue and a retry never duplicates it.
        self.assertEqual(self.spool.next_review('192.0.2.22', first, '新电脑名')['review_id'], receipt['review_id'])
        self.assertEqual(self.spool.reserve(reservation)['review_id'], receipt['review_id'])
        self.assertEqual(self.spool.finish('192.0.2.22', receipt['review_id'], 'delivered', first)['status'], 'delivered')
        peer = next(p for p in self.spool.list_receivers()['receivers'] if p['receiver_id'] == first)
        self.assertEqual((peer['display_name'], peer['ip']), ('新电脑名', '192.0.2.22'))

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

    def test_read_only_mirror_and_return_route(self):
        ip = '192.0.2.117'
        key = str(uuid.uuid4())
        args = {'title': '镜像', 'size_bytes': len(self.data), 'target_ip': ip, 'request_id': key}
        body = self.rpc('tools/call', {'name': 'submit_review', 'arguments': args}, {'X-Forwarded-For': '192.0.2.200'})
        receipt = json.loads(body['content'][0]['text'])
        review_id = receipt['review_id']
        self.assertEqual(self.mirror(ip)[1]['reviews'], [])
        self.put(receipt, self.data)
        self.assertEqual(self.spool.reserve(args, peer='192.0.2.99')['review_id'], review_id)
        self.assertTrue(self.tool('submit_review', {**args, 'source_ip': '192.0.2.99'})['isError'])
        listing = '/v1/mirror/reviews?target_ip=' + ip
        package = '/v1/mirror/' + review_id + '/package?target_ip=' + ip
        self.assertEqual(self.mirror('::ffff:192.0.2.117')[1]['reviews'][0]['source_ip'], '127.0.0.1')
        for path in (listing, package):
            self.assertEqual(self.req('GET', path, authorized=False)[0], 401)
            self.assertEqual(self.req('POST', path, b'{}')[0], 405)
        for path in ('/v1/mirror/reviews', listing + '&target_ip=127.0.0.1', listing + '&before=!!!',
                     listing + '&unknown=1', package + '&before=a', '/v1/mirror/reviews?target_ip=0.0.0.0',
                     '/v1/inbox/next?target_ip=' + ip):
            self.assertEqual(self.req('GET', path)[0], 400, path)
        self.assertEqual(self.req('GET', package.replace(ip, '192.0.2.118'))[0], 404)
        self.assertEqual(self.req('GET', package), (200, self.data))
        self.assertEqual(self.req('GET', '/v1/status')[1]['receivers'], [])
        self.assertEqual(self.spool.next_review(ip)['review_id'], review_id)
        with self.spool.download(ip, review_id, mirror=True) as (file, _):
            self.spool.finish(ip, review_id, 'delivered')
            self.assertEqual(file.read(), self.data)
        self.assertEqual(self.req('GET', package), (200, self.data))
        self.assertIsNone(self.spool.next_review(ip))

        # Sending annotated bytes back is a fresh reservation to the production
        # address. A retry of this submission does not create a second review.
        reply_key = str(uuid.uuid4())
        reply = self.reserve('127.0.0.1', reply_key)
        annotated = bytes(reversed(self.data))
        self.assertEqual(self.put(reply, annotated)[0], 201)
        self.assertEqual(self.reserve('127.0.0.1', reply_key)['review_id'], reply['review_id'])
        self.assertEqual(self.req('GET', '/v1/inbox/next')[1]['review_id'], reply['review_id'])
        self.assertEqual(self.req('GET', '/v1/inbox/' + reply['review_id'] + '/package'), (200, annotated))
        self.assertEqual(self.req('GET', package), (200, self.data))

    @patch('storage.MIRROR_PAGE_SIZE', 2)
    def test_mirror_pagination(self):
        target = '2001:db8::a'
        def submit():
            item = self.spool.reserve({'title': 'page', 'target_ip': target, 'size_bytes': 1})
            self.spool.upload(item['review_id'], 1, io.BytesIO(b'p'), lambda: None)
            return item['review_id']
        with patch('storage.time.time', return_value=int(time.time())):
            ids = [submit() for _ in range(4)]
            first = self.mirror(target)[1]
            cursor = first['next_cursor']
            self.assertEqual([r['review_id'] for r in first['reviews']], ids[::-1][:2])
            self.assertIsInstance(cursor, str)
            new = submit()
            self.spool.finish(target, ids[1], 'delivered')
            self.stop()
            self.start()
            self.assertEqual(self.mirror('192.0.2.1', cursor)[0], 400)
            second = self.mirror(target, cursor)[1]
            self.assertEqual([r['review_id'] for r in second['reviews']], ids[::-1][2:])
            self.assertIsNone(second['next_cursor'])
            self.assertEqual(self.mirror(target)[1]['reviews'][0]['review_id'], new)

    def test_legacy_spool_migration(self):
        root = self.directory / 'legacy'
        packages = root / 'packages'
        packages.mkdir(parents=True)
        old = sqlite3.connect(str(root / 'exchange.sqlite3'))
        old.execute("""CREATE TABLE reviews (id TEXT PRIMARY KEY, request_id TEXT UNIQUE, target TEXT NOT NULL,
            title TEXT NOT NULL, size INTEGER NOT NULL, state TEXT NOT NULL, created INTEGER NOT NULL,
            updated INTEGER NOT NULL, sha256 TEXT)""")
        ids = {}
        for key, state, exists in [('gone','delivered',False), ('saved','delivered',True), ('queued','queued',True),
                                   ('renamed','uploading',True), ('partial','uploading',False)]:
            rid = ids[key] = str(uuid.uuid4())
            checksum = hashlib.sha256(self.data).hexdigest()
            stamp = int(time.time())
            old.execute('INSERT INTO reviews VALUES (?,?,?,?,?,?,?,?,?)',
                        (rid, None, '127.0.0.1', key, len(self.data), state, stamp, stamp, checksum))
            if exists:
                (packages / (rid + '.frameviewpkg')).write_bytes(self.data)
        (packages / (ids['partial'] + '.part')).write_bytes(self.data[:10])
        old.commit()
        old.close()
        store = Spool(root, 4 * len(self.data))
        try:
            self.assertEqual(list(packages.glob('*.part')), [])
            items = store.mirror('127.0.0.1')['reviews']
            self.assertEqual({r['review_id'] for r in items}, {ids[k] for k in ('saved','queued','renamed')})
            self.assertTrue(all(r['source_ip'] is None for r in items))
            with self.assertRaises(Problem) as gone:
                with store.download('127.0.0.1', ids['gone'], mirror=True):
                    self.fail('Missing old bytes were served')
            self.assertEqual(gone.exception.status, 404)
            status = store.status()
            self.assertEqual(status['stored_bytes'], 3 * len(self.data))
            self.assertEqual(status['reserved_bytes'], len(self.data))
            self.assertEqual(status['used_bytes'], store.quota)
            self.assertEqual(status['states']['delivered']['count'], 2)
            with store.download('127.0.0.1', ids['queued'], mirror=True) as (file, _):
                store.finish('127.0.0.1', ids['queued'], 'rejected')
                self.assertEqual(file.read(), self.data)
            self.assertFalse(store.blob(ids['queued']).exists())
            self.assertEqual(store.status()['stored_bytes'], 2 * len(self.data))
        finally:
            store.close()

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
