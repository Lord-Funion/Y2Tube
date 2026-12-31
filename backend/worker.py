"""Single active media worker, including recovery and cache expiry."""

import contextlib
import http.client
import ipaddress
import os
import re
import signal
import socket
import ssl
import time
from urllib.parse import urlsplit, urlunsplit

from service import (JOB, MEDIA, ROOT, STATE, Problem, catalog, config, connect,
                     regular_size, transaction)

CHUNK = 64 * 1024
GOOGLEVIDEO = re.compile(r'(?:[a-z0-9-]+\.)+googlevideo\.com', re.ASCII)


def exclusive(file):
    try:
        if os.name == 'nt':
            import msvcrt

            msvcrt.locking(file.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl

            fcntl.flock(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        return False
    return True


def remove_file(path):
    try:
        if os.name == 'nt':
            path.unlink()  # Windows retains the open file until the reader closes it.
        else:
            with path.open('rb') as file:
                if not exclusive(file):
                    return False
                path.unlink()
    except FileNotFoundError:
        pass
    except OSError:
        return False
    return True


def recover(db, cfg):
    now = int(time.time())
    with transaction(db):
        rows = db.execute("SELECT job, state FROM jobs WHERE state IN ('running','cancelling')").fetchall()
        for row in rows:
            for suffix in ('part', 'mp4'):
                (MEDIA / f"{row['job']}.{suffix}").unlink(missing_ok=True)
            state = 'cancelled' if row['state'] == 'cancelling' else 'failed'
            db.execute('UPDATE jobs SET state=?, updated=?, bytes=0, error=? WHERE job=?',
                       (state, now, None if state == 'cancelled' else 'interrupted', row['job']))
        known = {row[0] for row in db.execute('SELECT job FROM jobs')}
        for path in MEDIA.iterdir():
            if path.suffix in ('.part', '.mp4') and JOB.fullmatch(path.stem) and path.stem not in known:
                remove_file(path)
    cleanup(db, cfg)


def cleanup(db, cfg):
    now = int(time.time())
    with transaction(db):
        expired = db.execute('''SELECT job, state FROM jobs WHERE
            (state='ready' AND updated<?) OR (state='queued' AND created<?) OR
            (state IN ('failed','cancelled') AND updated<?)''',
                             (now - cfg['ttl_seconds'], now - cfg['queue_ttl_seconds'], now - 3600))
        for row in expired.fetchall():
            if row['state'] == 'ready' and not remove_file(MEDIA / f"{row['job']}.mp4"):
                continue
            db.execute('DELETE FROM jobs WHERE job=?', (row['job'],))
        db.execute('DELETE FROM limits WHERE window<?', (now - 3600,))


def claim(db):
    with transaction(db):
        row = db.execute("SELECT * FROM jobs WHERE state='queued' ORDER BY created,rowid LIMIT 1").fetchone()
        if row:
            db.execute("UPDATE jobs SET state='running', updated=? WHERE job=?", (int(time.time()), row['job']))
        return row


class BoundStream:
    def __init__(self, database, job, maximum):
        self.db, self.job, self.maximum = database, job, maximum
        self.reported = 0.0

    def check(self, size=0, total=None, publish=False):
        if size > self.maximum or (total is not None and not 0 < total <= self.maximum):
            raise Problem(413, 'video_too_large')
        now = time.monotonic()
        if not publish and now - self.reported < 0.3:
            return
        result = self.db.execute('''UPDATE jobs SET bytes=?, total=?, updated=?
            WHERE job=? AND state='running' ''', (size, total, int(time.time()), self.job))
        if result.rowcount != 1:
            raise Problem(409, 'cancelled')
        self.reported = now

    def copy(self, source, target, total):
        self.check(0, total, publish=True)
        data = source.read(CHUNK)
        if len(data) < 12 or data[4:8] != b'ftyp':
            raise Problem(422, 'invalid_mp4')
        count = 0
        while data:
            count += len(data)
            if count > self.maximum or (total is not None and count > total):
                raise Problem(413, 'video_too_large')
            target.write(data)
            self.check(count, total)
            data = source.read(CHUNK)
        if total is not None and count != total:
            raise Problem(502, 'transfer_interrupted')
        self.check(count, count, publish=True)
        return count


def ranked_formats(formats, quality, limit, nearest=False):
    """Prefer the nearest playable height. Legacy jobs retain their hard ceiling."""
    hd = quality > 480
    ceiling = (1080 if hd else 480) if nearest else quality
    eligible = [f for f in formats if f.get('ext') == 'mp4' and not f.get('has_drm')
                and f.get('protocol') == 'https' and (f.get('vcodec') or '').startswith('avc1')
                and (f.get('acodec') or '').startswith('mp4a') and type(f.get('height')) is int
                and 1 <= f['height'] <= ceiling and (f.get('fps') or 30) <= 30
                and (f.get('width') or 0) <= (1920 if hd else 854)
                and (f.get('filesize') or f.get('filesize_approx') or 0) <= limit]
    if not eligible:
        raise Problem(422, 'compatible_format_unavailable')
    return sorted(eligible, key=lambda f: (abs(f['height'] - quality), f['height'], -(f.get('tbr') or 0)))


def allowed_source(info, video, channel_id, limit):
    return bool(info and info.get('id') == video and info.get('availability') in ('public', 'unlisted')
                and (channel_id is None or (info.get('channel_id') == channel_id
                                            and info.get('availability') == 'public'))
                and not info.get('age_limit') and info.get('live_status') in ('not_live', 'was_live')
                and 0 < (info.get('duration') or 0) <= limit)


def source_info(cfg, video, channel_id=None):
    from yt_dlp import YoutubeDL

    class Log:
        # Upstream exception messages can contain client or CDN URLs.
        def debug(self, _):
            pass

        warning = error = debug

    with YoutubeDL({'quiet': True, 'logger': Log(), 'noplaylist': True, 'cachedir': False,
                    'socket_timeout': 8, 'retries': 0, 'extractor_retries': 0,
                    'allowed_extractors': ['youtube'], 'proxy': '',
                    'js_runtimes': {'deno': {'path': cfg['deno']}}}) as downloader:
        info = downloader.extract_info(f'https://www.youtube.com/watch?v={video}', download=False)
    if not allowed_source(info, video, channel_id, cfg['max_duration']):
        raise Problem(422, 'source_restricted_or_unavailable')
    return info


def download_format(form, stream, target):
    url = urlsplit(form['url'])
    host = url.hostname or ''
    if (url.scheme != 'https' or url.netloc != host or not GOOGLEVIDEO.fullmatch(host)
            or url.path != '/videoplayback' or url.fragment):
        raise Problem(422, 'unexpected_media_host')
    addresses = socket.getaddrinfo(host, 443, type=socket.SOCK_STREAM)
    ips = list(dict.fromkeys(address[4][0] for address in addresses))
    if not ips or any(not ipaddress.ip_address(ip).is_global for ip in ips):
        raise Problem(422, 'unexpected_media_host')
    connection = http.client.HTTPSConnection(host, timeout=8, context=ssl.create_default_context())
    # Resolve once and connect to that address, while retaining hostname verification and SNI.
    connection._create_connection = lambda address, timeout, source_address: socket.create_connection(
        (ips[0], address[1]), timeout, source_address)
    with contextlib.closing(connection):
        path = urlunsplit(('', '', url.path, url.query, ''))
        connection.request('GET', path, headers={'Accept-Encoding': 'identity'})
        with connection.getresponse() as response:
            if response.status != 200 or response.headers.get('Content-Encoding', 'identity') != 'identity':
                raise Problem(502, 'upstream_media_unavailable')
            length = response.getheader('Content-Length')
            return stream.copy(response, target, int(length) if length is not None else None)


@contextlib.contextmanager
def deadline(seconds):
    if os.name == 'nt':
        yield
        return

    def expired(_signum, _frame):
        raise Problem(504, 'source_timeout')

    old = signal.signal(signal.SIGALRM, expired)
    signal.alarm(seconds)
    try:
        yield
    finally:
        signal.alarm(0)
        signal.signal(signal.SIGALRM, old)


def save_best_format(formats, stream, target):
    # Only retry an unusable rendition. Never retry a denied source, a bad
    # media host, cancellation, a job deadline or local storage errors.
    retryable = {'invalid_mp4', 'upstream_media_unavailable', 'video_too_large', 'transfer_interrupted'}
    for i, form in enumerate(formats):
        if i:
            stream.check(publish=True)
            target.seek(0)
            target.truncate()
        try:
            return download_format(form, stream, target), form['height']
        except Problem as exc:
            if exc.code not in retryable or i + 1 == len(formats):
                raise


def fetch(db, cfg, row, staging):
    from channels import for_owner
    video = row['video']
    entry = catalog(for_owner(db, cfg, row['owner'])).get(video)
    if not entry:
        raise Problem(404, 'video_not_in_catalog')
    option = db.execute('SELECT max_bytes FROM nearest_jobs WHERE job=?', (row['job'],)).fetchone()
    limit = min(cfg['max_bytes'], option[0]) if option else cfg['max_bytes']
    stream = BoundStream(db, row['job'], limit)
    stream.check(publish=True)
    with staging.open('xb') as target:
        if entry['source'] == 'original':
            original = ROOT / 'originals' / f'{video}.mp4'
            size = regular_size(original, cfg['max_bytes'])
            if not size:
                raise Problem(422, 'original_unavailable_or_too_large')
            with original.open('rb') as source:
                count = stream.copy(source, target, size)
            height = entry['height']
        else:
            info = source_info(cfg, video, entry.get('channel_id'))
            formats = ranked_formats(info.get('formats', []), row['quality'], limit, nearest=bool(option))
            count, height = save_best_format(formats, stream, target)
        target.flush()
        os.fsync(target.fileno())
    return count, height


def process(db, cfg, row):
    job = row['job']
    staging = MEDIA / f'{job}.part'
    final = MEDIA / f'{job}.mp4'
    try:
        with deadline(cfg['job_timeout_seconds']):
            size, height = fetch(db, cfg, row, staging)
        with transaction(db):
            if db.execute('SELECT state FROM jobs WHERE job=?', (job,)).fetchone()[0] != 'running':
                raise Problem(409, 'cancelled')
            staging.replace(final)
            db.execute("UPDATE jobs SET state='ready', updated=?, bytes=?, total=?, height=? WHERE job=?",
                       (int(time.time()), size, size, height, job))
    except Exception as exc:
        staging.unlink(missing_ok=True)
        final.unlink(missing_ok=True)
        code = exc.code if isinstance(exc, Problem) else 'source_unavailable'
        with transaction(db):
            current = db.execute('SELECT state FROM jobs WHERE job=?', (job,)).fetchone()[0]
            state = 'cancelled' if current == 'cancelling' else 'failed'
            db.execute('UPDATE jobs SET state=?, updated=?, bytes=0, total=NULL, error=? WHERE job=?',
                       (state, int(time.time()), None if state == 'cancelled' else code, job))


def run():
    with contextlib.closing(connect()) as db, (STATE / 'worker.lock').open('a+b') as lock:
        if not exclusive(lock):
            return
        cfg = config()
        recover(db, cfg)
        while row := claim(db):
            process(db, cfg, row)
            cleanup(db, cfg)
        from channels import for_refresh
        cfg = for_refresh(db, cfg)
    if cfg.get('youtube_channels'):
        from channels import daily
        daily(cfg)
