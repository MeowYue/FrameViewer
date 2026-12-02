"""Persistent review spool. Only completed files are ever offered to a receiver."""
import contextlib
import hashlib
import ipaddress
import os
from pathlib import Path
import shutil
import sqlite3
import threading
import time
import uuid


BLOCK = 1024 * 1024
PACKAGE_LIMIT = 1024 ** 4
RESERVATION_TTL = 24 * 3600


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
        """)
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
            for path in self.blobs.glob('*.frameviewpkg'):
                row = self.db.execute("SELECT state FROM reviews WHERE id=?", (path.stem,)).fetchone()
                if not row or row['state'] != 'queued':
                    path.unlink()
            self.prune()

    def prune(self):
        now = int(time.time())
        self.db.execute("DELETE FROM reviews WHERE state='reserved' AND updated < ?", (now - RESERVATION_TTL,))
        # Keep recent terminal receipts for retries and operator inspection.
        self.db.execute("""DELETE FROM reviews WHERE id IN
            (SELECT id FROM reviews WHERE state IN ('delivered','rejected')
             ORDER BY updated DESC,rowid DESC LIMIT -1 OFFSET 4096)""")
        self.db.execute("DELETE FROM receivers WHERE seen < ?", (now - 7 * 86400,))

    def blob(self, review_id):
        return self.blobs / (review_id + '.frameviewpkg')

    def reservation(self, row):
        return {'review_id': row['id'], 'method': 'PUT', 'upload_path': '/v1/uploads/' + row['id'],
                'status': row['state']}

    def reserve(self, args):
        if set(args) - {'target_ip', 'title', 'size_bytes', 'request_id'}:
            raise Problem(400, 'Unknown reservation field.')
        target = address(args.get('target_ip'))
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
                    if (row['target'], row['title'], row['size']) != (target, title, size):
                        raise Problem(409, 'This request_id already belongs to a different reservation.')
                    return self.reservation(row)
            totals = self.db.execute("""SELECT COUNT(*),COALESCE(SUM(size),0) FROM reviews
                                         WHERE state IN ('reserved','uploading','queued')""").fetchone()
            if totals[0] >= 4096 or totals[1] + size > self.quota:
                raise Problem(507, 'Exchange queue is full.')
            now = int(time.time())
            review_id = str(uuid.uuid4())
            self.db.execute("""INSERT INTO reviews (id,request_id,target,title,size,state,created,updated)
                               VALUES (?,?,?,?,?,'reserved',?,?)""",
                            (review_id, key, target, title, size, now, now))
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
                    self.db.execute("UPDATE reviews SET state='queued',updated=? WHERE id=?",
                                    (int(time.time()), review_id))
            return 201, {'review_id': review_id, 'status': 'queued'}
        finally:
            if not existing:
                with self.lock, self.db:
                    # A fully renamed file already has its durable digest, so a DB
                    # commit failure can be recovered here or on process restart.
                    self.db.execute("UPDATE reviews SET state=? WHERE id=? AND state='uploading'",
                                    ('queued' if path.exists() else 'reserved', review_id))
                    part.unlink(missing_ok=True)

    def heartbeat(self, peer):
        self.db.execute("""INSERT INTO receivers VALUES (?,?) ON CONFLICT(ip)
            DO UPDATE SET seen=excluded.seen""", (peer, int(time.time())))

    def next_review(self, peer):
        with self.lock, self.db:
            self.heartbeat(peer)
            row = self.db.execute("""SELECT id AS review_id,title,size AS size_bytes FROM reviews
                WHERE target=? AND state='queued' ORDER BY updated,rowid LIMIT 1""", (peer,)).fetchone()
            return dict(row) if row else None

    def targeted(self, peer, review_id):
        row = self.db.execute('SELECT * FROM reviews WHERE id=? AND target=?', (review_id, peer)).fetchone()
        if not row:
            raise Problem(404, 'Review unavailable for this receiver.')
        return row

    @contextlib.contextmanager
    def download(self, peer, review_id):
        with self.lock:
            row = self.targeted(peer, review_id)
            if row['state'] != 'queued':
                raise Problem(409, 'Review is not queued.')
            file = self.blob(review_id).open('rb')
        try:
            yield file, row['size']
        finally:
            file.close()
            with self.lock:
                state = self.db.execute('SELECT state FROM reviews WHERE id=?', (review_id,)).fetchone()
                if not state or state['state'] in ('delivered', 'rejected'):
                    self.remove_blob(review_id)

    def remove_blob(self, review_id):
        try:
            self.blob(review_id).unlink(missing_ok=True)
        except PermissionError:
            # On Windows a parallel GET can keep the file open until download() exits.
            pass

    def finish(self, peer, review_id, state):
        with self.lock:
            row = self.targeted(peer, review_id)
            if row['state'] not in ('queued', state):
                raise Problem(409, 'Review cannot be acknowledged in its current state.')
            with self.db:
                self.db.execute("UPDATE reviews SET state=?,updated=? WHERE id=? AND state='queued'",
                                (state, int(time.time()), review_id))
            self.remove_blob(review_id)
        return {'review_id': review_id, 'status': state}

    def status(self):
        with self.lock, self.db:
            self.prune()
            counts = self.db.execute('SELECT state,count(*) AS n,sum(size) AS bytes FROM reviews GROUP BY state')
            overview = {r['state']: {'count': r['n'], 'bytes': r['bytes']} for r in counts}
            recent = self.db.execute("""SELECT id AS review_id,title,target AS target_ip,size AS size_bytes,
                state AS status,updated FROM reviews ORDER BY updated DESC,rowid DESC LIMIT 100""").fetchall()
            peers = self.db.execute('SELECT ip,seen FROM receivers ORDER BY seen DESC LIMIT 100').fetchall()
            return {'states': overview, 'quota_bytes': self.quota, 'reviews': [dict(r) for r in recent],
                    'receivers': [dict(r) for r in peers]}
