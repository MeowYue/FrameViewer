"""Persistent review spool. Only completed files are ever offered to a receiver."""
import base64
import contextlib
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import shutil
import sqlite3
import threading
import time
import unicodedata
import uuid


BLOCK = 1024 * 1024
PACKAGE_LIMIT = 1024 ** 4
RESERVATION_TTL = 24 * 3600
MIRROR_PAGE_SIZE = 50
ONLINE_SECONDS = 30


class Problem(Exception):
    def __init__(self, status, message):
        super().__init__(message)
        self.status = status


def address(value):
    try:
        if not isinstance(value, str) or '%' in value:
            raise ValueError()
        ip = ipaddress.ip_address(value)
        ip = getattr(ip, 'ipv4_mapped', None) or ip
        if ip.is_multicast or ip.is_unspecified or str(ip) == '255.255.255.255':
            raise ValueError()
        return str(ip)
    except ValueError:
        raise Problem(400, 'Expected a unicast IPv4 or IPv6 address.') from None


def identifier(value):
    try:
        result = str(uuid.UUID(value))
        if result != value.lower():
            raise ValueError()
        return result
    except (ValueError, AttributeError, TypeError):
        raise Problem(400, 'Expected a UUID in canonical hyphenated form.') from None


def receiver_name(value):
    if not isinstance(value, str):
        raise Problem(400, 'Expected a receiver name.')
    value = unicodedata.normalize('NFC', value.strip())
    if not value or len(value.encode('utf-16-le')) > 320 or any(unicodedata.category(c) == 'Cc' for c in value):
        raise Problem(400, 'Receiver names must be 1–160 UTF-16 code units without control characters.')
    return value


def exclusive_directory(path):
    handle = path.open('a+b')
    try:
        if os.name == 'nt':
            import msvcrt
            if handle.tell() == 0:
                handle.write(b'\0')
                handle.flush()
            handle.seek(0)
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        handle.close()
        raise ValueError('Another exchange server is using this data directory.') from None
    return handle


class Spool:
    def __init__(self, directory, quota):
        self.directory = Path(directory)
        self.directory.mkdir(mode=0o700, parents=True, exist_ok=True)
        self.lease = exclusive_directory(self.directory / 'exchange.lock')
        self.blobs = self.directory / 'packages'
        self.blobs.mkdir(mode=0o700, exist_ok=True)
        self.quota = quota
        self.lock = threading.RLock()
        self.db = sqlite3.connect(str(self.directory / 'exchange.sqlite3'), check_same_thread=False)
        self.db.row_factory = sqlite3.Row
        self.db.executescript("""
            PRAGMA journal_mode=WAL;
            CREATE TABLE IF NOT EXISTS reviews (
                id TEXT PRIMARY KEY, request_id TEXT UNIQUE, target TEXT NOT NULL,
                title TEXT NOT NULL, size INTEGER NOT NULL, state TEXT NOT NULL,
                created INTEGER NOT NULL, updated INTEGER NOT NULL, sha256 TEXT
            );
            CREATE INDEX IF NOT EXISTS next_review ON reviews(target,state,updated,id);
            CREATE TABLE IF NOT EXISTS receivers (ip TEXT PRIMARY KEY, seen INTEGER NOT NULL);
            CREATE TABLE IF NOT EXISTS devices (
                id TEXT PRIMARY KEY, name TEXT NOT NULL, ip TEXT NOT NULL, seen INTEGER NOT NULL
            );
        """)
        with self.db:
            columns = {row['name'] for row in self.db.execute('PRAGMA table_info(reviews)')}
            for name, kind in [('has_blob', 'INTEGER NOT NULL DEFAULT 0'), ('source_ip', 'TEXT'),
                               ('sort_order', 'INTEGER'), ('receiver_id', 'TEXT')]:
                if name not in columns:
                    self.db.execute(f'ALTER TABLE reviews ADD COLUMN {name} {kind}')
            self.db.execute('UPDATE reviews SET sort_order=rowid WHERE sort_order IS NULL')
            self.db.execute('CREATE UNIQUE INDEX IF NOT EXISTS review_order ON reviews(sort_order)')
            self.db.execute("""CREATE INDEX IF NOT EXISTS mirror_order ON reviews(target,created,sort_order)
                               WHERE has_blob=1 AND state IN ('queued','delivered')""")
            self.db.execute('CREATE INDEX IF NOT EXISTS device_queue ON reviews(receiver_id,state,updated)')
        self.recover()

    def close(self):
        self.db.close()
        self.lease.close()

    def recover(self):
        with self.db:
            for part in self.blobs.glob('*.part'):
                part.unlink()
            for row in self.db.execute("SELECT * FROM reviews WHERE state='uploading'").fetchall():
                path = self.blob(row['id'])
                if path.is_file() and row['sha256'] and path.stat().st_size == row['size']:
                    self.db.execute("UPDATE reviews SET state='queued' WHERE id=?", (row['id'],))
                else:
                    path.unlink(missing_ok=True)
                    self.db.execute("UPDATE reviews SET state='reserved', sha256=NULL WHERE id=?", (row['id'],))
            # Older releases normally removed a delivered blob at ACK. Only
            # publish packages actually present, including ones restored from backup.
            self.db.execute('UPDATE reviews SET has_blob=0 WHERE has_blob=1')
            for path in self.blobs.glob('*.frameviewpkg'):
                row = self.db.execute("SELECT state,sha256,size FROM reviews WHERE id=?", (path.stem,)).fetchone()
                if not row or row['state'] not in ('queued','delivered'):
                    path.unlink()
                elif row['sha256'] and path.stat().st_size == row['size']:
                    self.db.execute('UPDATE reviews SET has_blob=1 WHERE id=?', (path.stem,))
                else:
                    raise ValueError('Stored package length or digest metadata is invalid: ' + path.name)
            self.prune()

    def prune(self):
        now = int(time.time())
        self.db.execute("DELETE FROM reviews WHERE state='reserved' AND updated < ?", (now - RESERVATION_TTL,))
        # Keep recent terminal receipts for retries and operator inspection.
        self.db.execute("""DELETE FROM reviews WHERE id IN
            (SELECT id FROM reviews WHERE has_blob=0 AND state IN ('delivered','rejected')
             ORDER BY updated DESC,rowid DESC LIMIT -1 OFFSET 4096)""")
        self.db.execute("DELETE FROM receivers WHERE seen < ?", (now - 7 * 86400,))

    def blob(self, review_id):
        return self.blobs / (review_id + '.frameviewpkg')

    def reservation(self, row):
        return {'review_id': row['id'], 'method': 'PUT', 'upload_path': '/v1/uploads/' + row['id'],
                'status': row['state']}

    def usage(self):
        return self.db.execute("""SELECT COUNT(CASE WHEN state IN ('reserved','uploading','queued') THEN 1 END) AS pending,
            COALESCE(SUM(CASE WHEN state IN ('reserved','uploading') THEN size END),0) AS reserved_bytes,
            COALESCE(SUM(CASE WHEN has_blob=1 THEN size END),0) AS stored_bytes FROM reviews""").fetchone()

    def reserve(self, args, peer=None):
        if set(args) - {'target_ip', 'target_id', 'title', 'size_bytes', 'request_id'}:
            raise Problem(400, 'Unknown reservation field.')
        if ('target_ip' in args) == ('target_id' in args):
            raise Problem(400, 'Choose one target_id from list_receivers or one target_ip.')
        device = identifier(args['target_id']) if 'target_id' in args else None
        target = None if device else address(args['target_ip'])
        title = args.get('title')
        size = args.get('size_bytes')
        if not isinstance(title, str) or not title.strip() or len(title.encode('utf-16-le')) > 512:
            raise Problem(400, 'Supply a nonblank review title of up to 256 UTF-16 code units.')
        title = title.strip()
        if type(size) != int or not 0 < size <= PACKAGE_LIMIT:
            raise Problem(400, 'Invalid size_bytes (1 byte to 1 TiB).')
        key = identifier(args['request_id']) if 'request_id' in args else None
        with self.lock, self.db:
            self.prune()
            if key:
                row = self.db.execute('SELECT * FROM reviews WHERE request_id=?', (key,)).fetchone()
                if row:
                    if (row['receiver_id'] != device or (not device and row['target'] != target)
                            or (row['title'], row['size']) != (title, size)):
                        raise Problem(409, 'This request_id already belongs to a different reservation.')
                    return self.reservation(row)
            if device:
                row = self.db.execute('SELECT ip FROM devices WHERE id=?', (device,)).fetchone()
                if not row:
                    raise Problem(404, 'Unknown target_id. List receivers on this exchange and choose again.')
                target = row['ip']
            totals = self.usage()
            if totals['pending'] >= 4096 or totals['reserved_bytes'] + totals['stored_bytes'] + size > self.quota:
                raise Problem(507, 'Exchange storage or pending review limit reached.')
            now = int(time.time())
            review_id = str(uuid.uuid4())
            self.db.execute("""INSERT INTO reviews (id,request_id,target,title,size,state,created,updated,source_ip,receiver_id,sort_order)
                               SELECT ?,?,?,?,?,'reserved',?,?,?,?,COALESCE(MAX(sort_order),0)+1 FROM reviews""",
                            (review_id, key, target, title, size, now, now, peer, device))
            return self.reservation({'id': review_id, 'state': 'reserved'})

    def upload(self, review_id, size, source, ready):
        path = self.blob(review_id)
        part = path.with_suffix('.part')
        with self.lock, self.db:
            row = self.db.execute('SELECT * FROM reviews WHERE id=?', (review_id,)).fetchone()
            if not row:
                raise Problem(404, 'Unknown or expired review.')
            if size != row['size']:
                raise Problem(400, 'Content-Length does not match the reservation.')
            state = row['state']
            if state in ('uploading', 'rejected'):
                raise Problem(409, 'Review is ' + state + '.')
            existing = state != 'reserved'
            if not existing:
                if shutil.disk_usage(self.blobs).free < size:
                    raise Problem(507, 'Insufficient free disk space.')
                self.db.execute("UPDATE reviews SET state='uploading',updated=? WHERE id=?",
                                (int(time.time()), review_id))
        try:
            ready()
            digest = hashlib.sha256()
            remaining = size
            with (contextlib.nullcontext(None) if existing else part.open('xb')) as out:
                while remaining:
                    chunk = source.read(min(BLOCK, remaining))
                    if not chunk:
                        raise Problem(400, 'Upload ended before Content-Length.')
                    remaining -= len(chunk)
                    digest.update(chunk)
                    if out:
                        out.write(chunk)
                if out:
                    out.flush()
                    os.fsync(out.fileno())
            checksum = digest.hexdigest()
            if existing:
                if checksum != row['sha256']:
                    raise Problem(409, 'A different package was already committed for this review.')
                return 200, {'review_id': review_id, 'status': state}
            with self.lock:
                with self.db:
                    self.db.execute("UPDATE reviews SET sha256=? WHERE id=?", (checksum, review_id))
                os.replace(part, path)
                if os.name == 'posix':
                    directory_fd = os.open(self.blobs, os.O_RDONLY)
                    try:
                        os.fsync(directory_fd)
                    finally:
                        os.close(directory_fd)
                with self.db:
                    self.db.execute("UPDATE reviews SET state='queued',has_blob=1,updated=? WHERE id=?",
                                    (int(time.time()), review_id))
            return 201, {'review_id': review_id, 'status': 'queued'}
        finally:
            if not existing:
                with self.lock, self.db:
                    # A fully renamed file already has its durable digest, so a DB
                    # commit failure can be recovered here or on process restart.
                    published = path.exists()
                    self.db.execute("UPDATE reviews SET state=?,has_blob=? WHERE id=? AND state='uploading'",
                                    ('queued' if published else 'reserved', published, review_id))
                    part.unlink(missing_ok=True)

    def heartbeat(self, peer, device=None, name=None):
        if device is not None:
            self.db.execute("""INSERT INTO devices (id,name,ip,seen) VALUES (?,?,?,?)
                ON CONFLICT(id) DO UPDATE SET name=excluded.name,ip=excluded.ip,seen=excluded.seen""",
                            (device, name, peer, int(time.time())))
        else:
            self.db.execute("""INSERT INTO receivers (ip,seen) VALUES (?,?) ON CONFLICT(ip)
                DO UPDATE SET seen=excluded.seen""", (peer, int(time.time())))

    def list_receivers(self):
        # Preserve named devices for offline delivery. IP-only legacy peers expire after a week.
        now = int(time.time())
        with self.lock:
            peers = self.db.execute("""SELECT id AS receiver_id,name AS display_name,ip,seen FROM devices
                UNION ALL SELECT NULL,NULL,ip,seen FROM receivers r WHERE seen >= ?
                AND NOT EXISTS (SELECT 1 FROM devices d WHERE d.ip=r.ip AND d.seen>=r.seen)
                ORDER BY seen DESC,display_name,receiver_id,ip""", (now - 7 * 86400,)).fetchall()
            return {'receivers': [{**dict(r), 'online': r['seen'] >= now - ONLINE_SECONDS} for r in peers]}

    def next_review(self, peer, device=None, name=None):
        with self.lock, self.db:
            self.heartbeat(peer, device, name)
            row = self.db.execute("""SELECT id AS review_id,title,size AS size_bytes,created AS submitted_at,sha256
                FROM reviews WHERE (receiver_id=? OR (receiver_id IS NULL AND target=?))
                AND state='queued' AND has_blob=1 ORDER BY updated,sort_order LIMIT 1""",
                                  (device, peer)).fetchone()
            return dict(row) if row else None

    def mirror(self, target, before=None):
        params = [target]
        boundary = ''
        if before is not None:
            try:
                if len(before) > 256:
                    raise ValueError()
                raw = base64.b64decode(before + '=' * (-len(before) % 4), altchars=b'-_', validate=True)
                ip, timestamp, order = json.loads(raw)
                if ip != target or not all(type(n) is int and 0 <= n < 2**63 for n in (timestamp, order)):
                    raise ValueError()
            except (ValueError, TypeError, RecursionError):
                raise Problem(400, 'Invalid mirror cursor for this target.') from None
            boundary = ' AND (created,sort_order) < (?,?)'
            params.extend([timestamp, order])
        with self.lock:
            rows = self.db.execute("""SELECT id AS review_id,title,size AS size_bytes,created AS submitted_at,
                sha256,source_ip,sort_order FROM reviews
                WHERE target=? AND state IN ('queued','delivered') AND has_blob=1""" + boundary +
                ' ORDER BY created DESC,sort_order DESC LIMIT ?', (*params, MIRROR_PAGE_SIZE + 1)).fetchall()
        reviews = [dict(r) for r in rows[:MIRROR_PAGE_SIZE]]
        cursor = None
        if len(rows) > MIRROR_PAGE_SIZE:
            last = reviews[-1]
            key = json.dumps([target, last['submitted_at'], last['sort_order']], separators=(',', ':')).encode()
            cursor = base64.urlsafe_b64encode(key).decode('ascii').rstrip('=')
        for item in reviews:
            del item['sort_order']
        return {'reviews': reviews, 'next_cursor': cursor}

    def targeted(self, peer, review_id, device=None, mirror=False):
        if mirror:
            row = self.db.execute('SELECT * FROM reviews WHERE id=? AND target=?', (review_id, peer)).fetchone()
        else:
            row = self.db.execute("""SELECT * FROM reviews WHERE id=?
                AND (receiver_id=? OR (receiver_id IS NULL AND target=?))""", (review_id, device, peer)).fetchone()
        if not row:
            raise Problem(404, 'Review unavailable for this receiver.')
        return row

    @contextlib.contextmanager
    def download(self, peer, review_id, mirror=False, device=None):
        with self.lock:
            row = self.targeted(peer, review_id, device, mirror)
            if mirror and (not row['has_blob'] or row['state'] not in ('queued', 'delivered')):
                raise Problem(404, 'Review package unavailable in this mirror.')
            if not mirror and row['state'] != 'queued':
                raise Problem(409, 'Review is not queued.')
            file = self.blob(review_id).open('rb')
        try:
            yield file, row['size']
        finally:
            file.close()
            with self.lock:
                state = self.db.execute('SELECT state FROM reviews WHERE id=?', (review_id,)).fetchone()
                if state and state['state'] == 'rejected':
                    self.remove_blob(review_id)

    def remove_blob(self, review_id):
        try:
            self.blob(review_id).unlink(missing_ok=True)
            with self.db:
                self.db.execute('UPDATE reviews SET has_blob=0 WHERE id=?', (review_id,))
        except PermissionError:
            # On Windows a parallel GET can keep the file open until download() exits.
            pass

    def finish(self, peer, review_id, state, device=None):
        with self.lock:
            row = self.targeted(peer, review_id, device)
            if row['state'] not in ('queued', state):
                raise Problem(409, 'Review cannot be acknowledged in its current state.')
            with self.db:
                self.db.execute("UPDATE reviews SET state=?,updated=? WHERE id=? AND state='queued'",
                                (state, int(time.time()), review_id))
            if state == 'rejected':
                self.remove_blob(review_id)
        return {'review_id': review_id, 'status': state}

    def status(self):
        with self.lock, self.db:
            self.prune()
            counts = self.db.execute('SELECT state,count(*) AS n,sum(size) AS bytes FROM reviews GROUP BY state')
            overview = {r['state']: {'count': r['n'], 'bytes': r['bytes']} for r in counts}
            recent = self.db.execute("""SELECT id AS review_id,title,target AS target_ip,size AS size_bytes,
                state AS status,created AS submitted_at,updated,has_blob,receiver_id,
                (SELECT name FROM devices WHERE devices.id=reviews.receiver_id) AS display_name FROM reviews
                ORDER BY updated DESC,sort_order DESC LIMIT 100""").fetchall()
            totals = self.usage()
            return {'states': overview, 'quota_bytes': self.quota, 'reserved_bytes': totals['reserved_bytes'],
                    'stored_bytes': totals['stored_bytes'], 'used_bytes': totals['stored_bytes'] + totals['reserved_bytes'],
                    'reviews': [dict(r) for r in recent],
                    **self.list_receivers()}
