"""Private subprocess entry points for the Y2Tube API and queue worker."""

import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import sqlite3
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parent
STATE = ROOT / 'state'
MEDIA = STATE / 'media'
ID = re.compile(r'[A-Za-z0-9_-]{11}', re.ASCII)
JOB = re.compile(r'[a-f0-9]{32}', re.ASCII)
FORMAT = (240, 360, 480)
HD_FORMAT = FORMAT + (720, 1080)


class Problem(Exception):
    def __init__(self, status, code, **extra):
        self.status = status
        self.code = code
        self.extra = extra


def config():
    return json.loads((ROOT / 'config.json').read_text(encoding='utf-8'))


def connect():
    MEDIA.mkdir(mode=0o700, parents=True, exist_ok=True)
    db = sqlite3.connect(STATE / 'jobs.sqlite', timeout=3, isolation_level=None)
    db.row_factory = sqlite3.Row
    db.execute('PRAGMA journal_mode=WAL')
    db.executescript('''
        CREATE TABLE IF NOT EXISTS jobs (
          job TEXT PRIMARY KEY, owner TEXT NOT NULL, video TEXT NOT NULL,
          quality INTEGER NOT NULL, state TEXT NOT NULL, created INTEGER NOT NULL,
          updated INTEGER NOT NULL, bytes INTEGER NOT NULL DEFAULT 0,
          total INTEGER, height INTEGER, error TEXT
        );
        CREATE INDEX IF NOT EXISTS jobs_owner ON jobs(owner, video, quality);
        CREATE INDEX IF NOT EXISTS jobs_phase ON jobs(state, updated);
        CREATE TABLE IF NOT EXISTS nearest_jobs (
          job TEXT PRIMARY KEY, max_bytes INTEGER NOT NULL
        );
        CREATE TRIGGER IF NOT EXISTS remove_nearest_job AFTER DELETE ON jobs
        BEGIN
          DELETE FROM nearest_jobs WHERE job=OLD.job;
        END;
        CREATE TABLE IF NOT EXISTS limits (
          owner TEXT NOT NULL, kind TEXT NOT NULL, window INTEGER NOT NULL,
          count INTEGER NOT NULL, PRIMARY KEY(owner, kind)
        );
        CREATE TABLE IF NOT EXISTS channel_grants (
          owner TEXT NOT NULL, channel TEXT NOT NULL, name TEXT NOT NULL,
          video TEXT NOT NULL, confirmed INTEGER NOT NULL,
          PRIMARY KEY(owner, channel)
        );
        CREATE TABLE IF NOT EXISTS channel_picks (
          owner TEXT NOT NULL, channel TEXT NOT NULL, video TEXT NOT NULL,
          title TEXT NOT NULL, duration INTEGER NOT NULL, added INTEGER NOT NULL,
          PRIMARY KEY(owner, channel, video)
        );
    ''')
    return db


@contextlib.contextmanager
def transaction(db):
    db.execute('BEGIN IMMEDIATE')
    try:
        yield
    except BaseException:
        db.rollback()
        raise
    else:
        db.commit()


def validated(value, pattern, error):
    if not isinstance(value, str) or not pattern.fullmatch(value):
        raise Problem(400, error)
    return value


def regular_size(path, max_bytes):
    if path.is_symlink() or not path.is_file():
        return 0
    size = path.stat().st_size
    return size if 0 < size <= max_bytes else 0


def manual_catalog():
    file = ROOT / 'catalog.json'
    if not regular_size(file, 2 * 1024 * 1024):
        raise Problem(503, 'catalog_unavailable')
    records = json.loads(file.read_text(encoding='utf-8'))
    if not isinstance(records, dict) or len(records) > 2000:
        raise Problem(503, 'invalid_catalog')
    return records


def catalog(cfg):
    records = manual_catalog()
    result = {}
    for vid, entry in records.items():
        if not ID.fullmatch(vid) or not isinstance(entry, dict):
            raise Problem(503, 'invalid_catalog')
        if entry.get('source') == 'youtube' and not (
            cfg.get('youtube_enabled') is True and entry.get('youtube_permission') is True
        ):
            continue
        title, channel, duration = (entry.get(key) for key in ('title', 'channel', 'duration'))
        if not (isinstance(title, str) and 0 < len(title) <= 180 and
                isinstance(channel, str) and 0 < len(channel) <= 120 and
                type(duration) is int and 0 < duration <= cfg['max_duration']):
            raise Problem(503, 'invalid_catalog')
        if entry.get('source') == 'original':
            height = entry.get('height')
            if height not in HD_FORMAT:
                raise Problem(503, 'invalid_catalog')
        elif entry.get('source') != 'youtube':
            raise Problem(503, 'invalid_catalog')
        result[vid] = entry
    if cfg.get('youtube_channels'):
        from channels import entries
        for vid, entry in entries(cfg):
            # Explicit permissions (including denied entries) take precedence.
            if vid not in records:
                result.setdefault(vid, entry)
    return result


def details(vid, entry):
    thumbnail = ROOT / 'artwork' / f'{vid}.jpg'
    return dict(id=vid, title=entry['title'], channel=entry['channel'],
                duration=entry['duration'], thumbnail=bool(regular_size(thumbnail, 262144)),
                qualities=list(FORMAT) if entry['source'] == 'youtube' else [entry['height']])


def rate(db, cfg, owner, kind):
    now = int(time.time())
    start = now // 60 * 60
    limit = cfg['downloads_per_minute'] if kind in ('download', 'lookup') else cfg['requests_per_minute']
    with transaction(db):
        row = db.execute('SELECT window, count FROM limits WHERE owner=? AND kind=?',
                         (owner, kind)).fetchone()
        if row and row['window'] == start and row['count'] >= limit:
            raise Problem(429, 'rate_limited', retry_after=start + 60 - now)
        db.execute('''INSERT INTO limits VALUES (?, ?, ?, 1)
          ON CONFLICT(owner,kind) DO UPDATE SET window=excluded.window,
          count=CASE WHEN window=excluded.window THEN count+1 ELSE 1 END''', (owner, kind, start))


def public_job(row):
    return dict({key: row[key] for key in ('job', 'video', 'quality', 'state', 'bytes', 'total',
                                          'height', 'error')}, part_bytes=8 << 20)


def enqueue(db, cfg, owner, vid, quality, nearest_limit=None):
    from worker import cleanup

    cleanup(db, cfg)
    with transaction(db):
        last = db.execute('''SELECT jobs.* FROM jobs LEFT JOIN nearest_jobs USING(job)
            WHERE owner=? AND video=? AND quality=? AND nearest_jobs.max_bytes IS ?
            AND (state IN ('queued','running') OR (state='ready' AND updated>=?))
            ORDER BY created DESC LIMIT 1''',
                          (owner, vid, quality, nearest_limit, time.time() - cfg['ttl_seconds'])).fetchone()
        if last:
            return last
        in_flight = db.execute('''SELECT COUNT(*), SUM(owner=?) FROM jobs
            WHERE state IN ('queued','running','cancelling')''', (owner,)).fetchone()
        if in_flight[0] >= cfg['max_pending'] or (in_flight[1] or 0) >= cfg['max_per_token']:
            raise Problem(429, 'queue_full', retry_after=15)
        cached = db.execute("SELECT COALESCE(SUM(bytes), 0) FROM jobs WHERE state='ready'").fetchone()[0]
        if cached + (in_flight[0] + 1) * cfg['max_bytes'] > cfg['cache_bytes']:
            raise Problem(507, 'cache_full')
        job = secrets.token_hex(16)
        now = int(time.time())
        db.execute('INSERT INTO jobs VALUES (?,?,?,?,?,?,?,?,?,?,?)',
                   (job, owner, vid, quality, 'queued', now, now, 0, None, None, None))
        if nearest_limit is not None:
            db.execute('INSERT INTO nearest_jobs(job, max_bytes) VALUES (?, ?)', (job, nearest_limit))
        return db.execute('SELECT * FROM jobs WHERE job=?', (job,)).fetchone()


def job_request(db, cfg, owner, op, args):
    from worker import remove_file

    job = validated(args.get('job'), JOB, 'invalid_job')
    with transaction(db):
        row = db.execute('SELECT * FROM jobs WHERE job=? AND owner=?', (job, owner)).fetchone()
        if not row:
            raise Problem(404, 'job_not_found')
        if row['state'] == 'ready' and row['updated'] < time.time() - cfg['ttl_seconds']:
            raise Problem(410, 'job_expired')
        if op == 'file':
            if row['state'] != 'ready':
                raise Problem(409, 'file_not_ready')
            from channels import for_owner
            if row['video'] not in catalog(for_owner(db, cfg, owner)):
                raise Problem(404, 'video_not_in_catalog')
            # Keep a long, authorized transfer alive while parts are being fetched.
            db.execute("UPDATE jobs SET updated=? WHERE job=?", (int(time.time()), job))
        if op == 'cancel':
            if row['state'] == 'ready' and not remove_file(MEDIA / f'{job}.mp4'):
                raise Problem(409, 'file_in_use')
            if row['state'] in ('queued', 'ready', 'running'):
                state = 'cancelling' if row['state'] == 'running' else 'cancelled'
                db.execute('UPDATE jobs SET state=?, updated=? WHERE job=?',
                           (state, int(time.time()), job))
            row = db.execute('SELECT * FROM jobs WHERE job=?', (job,)).fetchone()
    return 200, public_job(row)


def health(db, cfg):
    import importlib.metadata

    try:
        deno = subprocess.run([cfg['deno'], '--version'], stdin=subprocess.DEVNULL,
                              capture_output=True, check=True, timeout=3)
        deno_version = deno.stdout.decode('ascii').splitlines()[0].split()[1]
        yt_dlp = importlib.metadata.version('yt-dlp')
        ejs = importlib.metadata.version('yt-dlp-ejs')
    except (OSError, ValueError, IndexError, subprocess.SubprocessError,
            importlib.metadata.PackageNotFoundError):
        deno_version, yt_dlp, ejs = None, None, None
    available = not cfg.get('youtube_enabled') or bool(deno_version and yt_dlp and ejs)
    counts = dict(db.execute('SELECT state, COUNT(*) FROM jobs GROUP BY state'))
    return (200 if available else 503), dict(ok=available, python=sys.version.split()[0],
                sqlite=sqlite3.sqlite_version, deno=deno_version, yt_dlp=yt_dlp,
                ejs=ejs, jobs=counts, youtube=bool(cfg.get('youtube_enabled')))


def wake_worker():
    try:
        subprocess.Popen([sys.executable, str(Path(__file__).resolve()), 'work'],
                         stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL, close_fds=True, start_new_session=True)
    except OSError:
        # The scheduled worker will pick up committed jobs if the web SAPI cannot detach.
        pass


def browse(cfg, op, args):
    """Only channel-wide grants get a directory row. One-off grants stay in search."""
    from channels import CHANNEL, approved
    directory = dict(approved(cfg))
    records = catalog(cfg)
    if op == 'channels':
        counts = dict.fromkeys(directory, 0)
        for entry in records.values():
            cid = entry.get('channel_id')
            if cid in counts and entry['source'] == 'youtube':
                counts[cid] += 1
        items = [dict(id=cid, name=name, count=counts[cid])
                 for cid, name in directory.items() if counts[cid]]
        offset = int(validated(args.get('offset', '0'), re.compile(r'[0-9]{1,6}'), 'invalid_offset'))
        return 200, dict(items=items[offset:offset + 48], total=len(items))
    cid = validated(args.get('channel'), CHANNEL, 'invalid_channel')
    if cid not in directory:
        raise Problem(404, 'channel_not_in_catalog')
    offset = int(validated(args.get('offset', '0'), re.compile(r'[0-9]{1,6}'), 'invalid_offset'))
    matches = [(vid, entry) for vid, entry in records.items()
               if entry.get('channel_id') == cid and entry['source'] == 'youtube']
    return 200, dict(channel=cid, total=len(matches),
                     items=[details(vid, entry) for vid, entry in matches[offset:offset + 24]])


def request(db, cfg, owner, op, args):
    if owner not in cfg['token_hashes']:
        raise Problem(401, 'unauthorized')
    if args == []:
        args = {}
    if not isinstance(args, dict):
        raise Problem(400, 'invalid_input')
    rate(db, cfg, owner, 'request')
    if op == 'health':
        return health(db, cfg)
    if op in ('status', 'file', 'cancel'):
        return job_request(db, cfg, owner, op, args)
    from channels import for_owner, permissions, change_permission
    if op == 'permission':
        return change_permission(db, cfg, owner, args)
    if op == 'permissions':
        return 200, permissions(db, cfg, owner)
    cfg = for_owner(db, cfg, owner)
    if op in ('channels', 'uploads'):
        return browse(cfg, op, args)
    if op == 'search':
        query = args.get('q')
        if not isinstance(query, str) or not 1 <= len(query.strip()) <= 120:
            raise Problem(400, 'invalid_query')
        offset = validated(args.get('offset', '0'), re.compile(r'[0-9]{1,6}'), 'invalid_offset')
        skip = int(offset)
        words = query.casefold().split()
        channel = cfg.get('youtube_aliases', {}).get(words[0])
        if channel:
            words.pop(0)
        matches = []
        records = catalog(cfg)
        for vid, entry in records.items():
            if channel and entry.get('channel_id') != channel:
                continue
            text = f"{entry['title']} {entry['channel']} {vid}".casefold()
            if all(word in text for word in words):
                if skip:
                    skip -= 1
                    continue
                if len(matches) == 24:
                    return 200, {'items': matches, 'more': True}
                matches.append(details(vid, entry))
        return 200, {'items': matches, 'more': False}
    vid = validated(args.get('id'), ID, 'invalid_video_id')
    entry = catalog(cfg).get(vid)
    if not entry:
        raise Problem(404, 'video_not_in_catalog')
    if op == 'info':
        return 200, details(vid, entry)
    if op == 'thumbnail':
        bytes_ = regular_size(ROOT / 'artwork' / f'{vid}.jpg', 262144)
        if not bytes_:
            raise Problem(404, 'thumbnail_unavailable')
        return 200, {'id': vid, 'bytes': bytes_}
    if op != 'download':
        raise Problem(404, 'not_found')
    if set(args) - {'id', 'quality', 'nearest', 'max_bytes'}:
        raise Problem(400, 'unexpected_field')
    choices = details(vid, entry)['qualities']
    quality = args.get('quality', 360 if 360 in choices else choices[0])
    nearest = args.get('nearest', False)
    if type(nearest) is not bool or ('max_bytes' in args and not nearest):
        raise Problem(400, 'invalid_nearest')
    limit = None
    if nearest:
        requested = args.get('max_bytes', cfg['max_bytes'])
        if type(requested) is not int or not 12 <= requested <= 10 << 30:
            raise Problem(400, 'invalid_max_bytes')
        limit = min(requested, cfg['max_bytes'])
    if type(quality) is not int or quality not in (HD_FORMAT if nearest else choices):
        raise Problem(400, 'invalid_quality')
    rate(db, cfg, owner, 'download')
    row = enqueue(db, cfg, owner, vid, quality, limit)
    if row['state'] == 'queued':
        wake_worker()
    return 202, public_job(row)


def main():
    os.umask(0o077)
    if sys.argv[1:] == ['token']:
        token = secrets.token_urlsafe(32)
        print(token, hashlib.sha256(token.encode('ascii')).hexdigest(), sep='\n')
        return
    if sys.argv[1:] == ['work']:
        from worker import run

        run()
        return
    if sys.argv[1:] == ['sync-channels']:
        from channels import approved, refresh
        cfg = config()
        for cid, name in approved(cfg):
            print(name, refresh(cfg, cid, full=True))
        return
    if sys.argv[1:] != ['request']:
        raise SystemExit('usage: service.py request|work|token|sync-channels')
    try:
        with contextlib.closing(connect()) as db:
            reply = request(db, config(), *json.loads(sys.stdin.buffer.read(16384)))
    except Problem as exc:
        reply = exc.status, {'error': exc.code, **exc.extra}
    except (OSError, ValueError, TypeError, KeyError, sqlite3.Error) as exc:
        print(f'Y2Tube API failed ({type(exc).__name__})', file=sys.stderr)
        reply = 503, {'error': 'service_unavailable'}
    print(json.dumps(reply, separators=(',', ':')))


if __name__ == '__main__':
    # Keep one copy of the module when worker.py imports it from a CLI invocation.
    sys.modules['service'] = sys.modules[__name__]
    main()
