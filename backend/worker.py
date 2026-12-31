"""Single active media worker, including recovery and cache expiry."""

import contextlib
import http.client
import ipaddress
import os
import re
import signal
import subprocess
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
            for suffix in ('part', 'mp4', 'video', 'audio'):
                (MEDIA / f"{row['job']}.{suffix}").unlink(missing_ok=True)
            state = 'cancelled' if row['state'] == 'cancelling' else 'failed'
            db.execute('UPDATE jobs SET state=?, updated=?, bytes=0, error=? WHERE job=?',
                       (state, now, None if state == 'cancelled' else 'interrupted', row['job']))
        known = {row[0] for row in db.execute('SELECT job FROM jobs')}
        for path in MEDIA.iterdir():
            if path.suffix in ('.part', '.mp4', '.video', '.audio') and JOB.fullmatch(path.stem) and path.stem not in known:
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


def choose_format(formats, quality, limit):
    eligible = [f for f in formats if f.get('ext') == 'mp4' and not f.get('has_drm')
                and f.get('protocol') == 'https' and (f.get('vcodec') or '').startswith('avc1')
                and (f.get('acodec') or '').startswith('mp4a') and type(f.get('height')) is int
                and 1 <= f['height'] <= quality and (f.get('fps') or 30) <= 30
                and (f.get('filesize') or f.get('filesize_approx') or 0) <= limit]
    if not eligible:
        raise Problem(422, 'compatible_format_unavailable')
    return max(eligible, key=lambda f: (f['height'], f.get('tbr') or 0))



def choose_hd_pair(formats, quality, limit):
    """Prefer H.264 video and AAC audio, with no DRM or adaptive manifests."""
    videos = [f for f in formats if f.get('ext') == 'mp4'
              and f.get('protocol') == 'https' and not f.get('has_drm')
              and (f.get('vcodec') or '').startswith('avc1')
              and f.get('acodec') == 'none'
              and type(f.get('height')) is int and 1 <= f['height'] <= quality
              and (f.get('fps') or 30) <= 30]
    audios = [f for f in formats if f.get('ext') in ('m4a', 'mp4')
              and f.get('protocol') == 'https' and not f.get('has_drm')
              and f.get('vcodec') == 'none'
              and (f.get('acodec') or '').startswith('mp4a')]
    pairs = [(v, a) for v in videos for a in audios
             if (v.get('filesize') or v.get('filesize_approx') or 0)
             + (a.get('filesize') or a.get('filesize_approx') or 0) <= limit]
    if not pairs:
        raise Problem(422, 'compatible_format_unavailable')
    return max(pairs, key=lambda pair: (pair[0]['height'], pair[0].get('tbr') or 0,
                                        pair[1].get('abr') or 0))


def extract(cfg, video, quality):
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
    if (not info or info.get('id') != video or info.get('availability') not in ('public', 'unlisted')
            or info.get('age_limit', 0) or info.get('live_status') not in ('not_live', 'was_live')
            or not 0 < (info.get('duration') or 0) <= cfg['max_duration']):
        raise Problem(422, 'source_restricted_or_unavailable')
    formats = info.get('formats', [])
    if quality > 480:
        try:
            return choose_hd_pair(formats, quality, cfg['max_bytes'])
        except Problem:
            pass
    return choose_format(formats, quality, cfg['max_bytes'])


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


def fetch(db, cfg, row, staging):
    video = row['video']
    entry = catalog(cfg).get(video)
    if not entry:
        raise Problem(404, 'video_not_in_catalog')
    stream = BoundStream(db, row['job'], cfg['max_bytes'])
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
            form = extract(cfg, video, row['quality'])
            if isinstance(form, tuple):
                video_format, audio_format = form
                video_part = MEDIA / f"{row['job']}.video"
                audio_part = MEDIA / f"{row['job']}.audio"
                try:
                    with video_part.open('xb') as video_target:
                        video_size = download_format(video_format, stream, video_target)
                    if video_size >= cfg['max_bytes']:
                        raise Problem(413, 'video_too_large')
                    with audio_part.open('xb') as audio_target:
                        audio_size = download_format(audio_format, stream, audio_target)
                    if video_size + audio_size > cfg['max_bytes']:
                        raise Problem(413, 'video_too_large')
                    command = [cfg.get('ffmpeg', '/usr/bin/ffmpeg'), '-nostdin',
                               '-hide_banner', '-loglevel', 'error', '-y',
                               '-i', str(video_part), '-i', str(audio_part),
                               '-map', '0:v:0', '-map', '1:a:0',
                               '-c', 'copy', '-movflags', '+frag_keyframe+empty_moov',
                               '-f', 'mp4', 'pipe:1']
                    # FFmpeg outputs to a bounded pipe, never an unchecked file.
                    with subprocess.Popen(command, stdout=subprocess.PIPE,
                                          stderr=subprocess.DEVNULL) as proc:
                        target.seek(0)
                        target.truncate()
                        count = stream.copy(proc.stdout, target, None)
                        if proc.wait(timeout=15) != 0:
                            raise Problem(502, 'mux_failed')
                    height = video_format['height']
                finally:
                    video_part.unlink(missing_ok=True)
                    audio_part.unlink(missing_ok=True)
            else:
                count = download_format(form, stream, target)
                height = form['height']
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
