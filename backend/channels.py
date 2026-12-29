"""Metadata-only index for explicitly approved YouTube channels."""

import json
import os
import re
import sys
import tempfile
import time

from service import ID, STATE

CHANNEL = re.compile(r'UC[A-Za-z0-9_-]{22}')
MAX_ITEMS = 5000


def approved(cfg):
    if cfg.get('youtube_enabled') is not True:
        return
    for cid, name in cfg.get('youtube_channels', {}).items():
        if CHANNEL.fullmatch(cid) and isinstance(name, str) and 0 < len(name.strip()) <= 120:
            yield cid, name


def index_path(cid):
    if not CHANNEL.fullmatch(cid):
        raise ValueError('invalid channel')
    return STATE / f'uploads-{cid}.json'


def read_index(cid):
    path = index_path(cid)
    try:
        if path.is_symlink() or path.stat().st_size > 4 << 20:
            return {}
        data = json.loads(path.read_text(encoding='utf-8'))
        if isinstance(data, dict) and len(data) <= MAX_ITEMS:
            return data
    except (OSError, ValueError):
        pass
    return {}


def entries(cfg):
    for cid, name in approved(cfg):
        for vid, row in read_index(cid).items():
            if (ID.fullmatch(vid) and isinstance(row, list) and len(row) == 2
                    and isinstance(row[0], str) and 0 < len(row[0]) <= 180
                    and type(row[1]) is int and 0 < row[1] <= cfg['max_duration']):
                yield vid, dict(title=row[0], duration=row[1], channel=name, channel_id=cid,
                                source='youtube', youtube_permission=True)


def select_uploads(info, cid, limit):
    if info.get('channel_id') != cid or info.get('_type') != 'playlist':
        raise ValueError('wrong channel')
    result = {}
    for row in info['entries']:
        if not row:
            continue
        vid, seconds, title = row.get('id'), row.get('duration'), row.get('title')
        if (not isinstance(vid, str) or not ID.fullmatch(vid) or not isinstance(title, str)
                or row.get('channel_id') not in (None, cid) or row.get('age_limit')
                or row.get('live_status') not in (None, 'not_live', 'was_live')
                or row.get('availability') not in (None, 'public')
                or type(seconds) not in (float, int) or not 1 <= seconds <= limit):
            continue
        title = ' '.join(title.split())[:180]
        if title:
            result[vid] = [title, int(seconds)]
        if len(result) >= MAX_ITEMS:
            break
    if not result:
        raise ValueError('no eligible uploads')
    return result


def refresh(cfg, cid, full=False):
    from yt_dlp import YoutubeDL

    if cid not in dict(approved(cfg)):
        raise ValueError('channel not approved')
    previous = read_index(cid)
    options = dict(quiet=True, no_warnings=True, cachedir=False, extract_flat='in_playlist',
                   skip_download=True, socket_timeout=10, retries=1, extractor_retries=1,
                   playlistend=MAX_ITEMS if full or not previous else 60)
    with YoutubeDL(options) as ydl:
        listing = ydl.extract_info(f'https://www.youtube.com/channel/{cid}/videos', download=False)
        newest = select_uploads(listing, cid, cfg['max_duration'])
    # A partial refresh may add uploads, but must never wipe the existing library.
    if not full:
        newest.update((vid, row) for vid, row in previous.items() if vid not in newest)
    data = dict(list(newest.items())[:MAX_ITEMS])
    target = index_path(cid)
    target.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    with tempfile.NamedTemporaryFile(dir=target.parent, delete=False, mode='w', encoding='utf-8') as f:
        try:
            json.dump(data, f, ensure_ascii=False, separators=(',', ':'))
            f.close()
            os.replace(f.name, target)
        finally:
            if not f.closed:
                f.close()
            if os.path.exists(f.name):
                os.unlink(f.name)
    return len(data)


def daily(cfg):
    """Run after queued work. Limit retries to one attempt per day per channel."""
    from worker import deadline
    for cid, _ in approved(cfg):
        marker = index_path(cid).with_suffix('.attempt')
        if marker.exists() and time.time() - marker.stat().st_mtime < 86400:
            continue
        marker.touch(mode=0o600)
        try:
            with deadline(45):
                refresh(cfg, cid)
        except Exception:
            # Preserve the last good index if YouTube or the metadata client is unavailable.
            print(f'Y2Tube channel refresh failed for {cid}', file=sys.stderr)
        break
