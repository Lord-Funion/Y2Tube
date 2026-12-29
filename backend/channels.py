"""Metadata-only index for explicitly approved YouTube channels."""

import json
import os
import re
import sys
import tempfile
import time

from service import ID, STATE, Problem, validated

CHANNEL = re.compile(r'UC[A-Za-z0-9_-]{22}')
MAX_ITEMS = 5000


def can_manage(cfg, owner):
    return (cfg.get('youtube_enabled') is True and owner in cfg.get('token_hashes', ())
            and owner in cfg.get('channel_managers', ()))


def for_owner(db, cfg, owner):
    """Overlay just this pairing's permissions. Never write the shared configuration."""
    if not can_manage(cfg, owner):
        return cfg
    names = dict(approved(cfg))
    for cid, name in db.execute('SELECT channel,name FROM channel_grants WHERE owner=? ORDER BY confirmed',
                                (owner,)):
        names.setdefault(cid, name)
    picks = {}
    for cid, vid, title, seconds in db.execute(
            'SELECT channel,video,title,duration FROM channel_picks WHERE owner=? ORDER BY added DESC',
            (owner,)):
        if cid in names:
            picks.setdefault(cid, {})[vid] = [title, seconds]
    return dict(cfg, youtube_channels=names, _picks=picks)


def for_refresh(db, cfg):
    # Only the metadata refresher sees the union. Serving and job checks use for_owner.
    names = dict(approved(cfg))
    for owner, cid, name in db.execute('SELECT owner,channel,name FROM channel_grants'):
        if can_manage(cfg, owner):
            names.setdefault(cid, name)
    return dict(cfg, youtube_channels=names)


def permissions(db, cfg, owner):
    shared = dict(approved(cfg))
    names = dict(approved(for_owner(db, cfg, owner)))
    return dict(can_add=can_manage(cfg, owner), channels=[
        dict(id=cid, name=name, removable=cid not in shared) for cid, name in names.items()])


def change_permission(db, cfg, owner, args):
    from service import catalog, details, manual_catalog, rate, transaction, wake_worker
    from worker import deadline, source_info
    cid = validated(args.get('channel'), CHANNEL, 'invalid_channel')
    action = args.get('action')
    manage = can_manage(cfg, owner)
    if action == 'remove':
        if set(args) != {'action', 'channel'}:
            raise Problem(400, 'unexpected_field')
        if not manage or cid in dict(approved(cfg)):
            raise Problem(403, 'channel_managed_by_server')
        with transaction(db):
            db.execute('DELETE FROM channel_grants WHERE owner=? AND channel=?', (owner, cid))
            db.execute('DELETE FROM channel_picks WHERE owner=? AND channel=?', (owner, cid))
        return 200, {'removed': cid}
    if action not in ('add', 'resolve'):
        raise Problem(400, 'invalid_action')
    fields = {'action', 'channel', 'id'}
    if action == 'add':
        if not manage:
            raise Problem(403, 'channel_management_disabled')
        if args.get('channel_permission') is not True:
            raise Problem(400, 'channel_permission_required')
        fields.add('channel_permission')
    if set(args) != fields:
        raise Problem(400, 'unexpected_field')
    vid = validated(args.get('id'), ID, 'invalid_video_id')
    current = for_owner(db, cfg, owner)
    known = cid in dict(approved(current))
    if not known and action != 'add':
        raise Problem(403, 'channel_permission_required')
    if known:
        existing = catalog(current).get(vid)
        if existing and existing.get('channel_id') == cid:
            return 200, details(vid, existing)
    if not manage:
        raise Problem(403, 'channel_management_disabled')
    manual = manual_catalog().get(vid)
    if manual is not None and vid not in catalog(current):
        raise Problem(403, 'video_excluded')
    rate(db, cfg, owner, 'lookup')
    # Never trust display names, channel ownership, durations or URLs from the device.
    try:
        with deadline(25):
            info = source_info(cfg, vid, cid)
    except Problem:
        raise
    except Exception as exc:
        raise Problem(502, 'source_unavailable') from exc
    name = ' '.join((info.get('channel') or '').split())[:120]
    title = ' '.join((info.get('title') or '').split())[:180]
    seconds = int(info['duration'])
    if not name or not title or seconds < 1:
        raise Problem(422, 'invalid_metadata')
    now = int(time.time())
    with transaction(db):
        if cid not in dict(approved(for_owner(db, cfg, owner))):
            if action != 'add':
                raise Problem(403, 'channel_permission_required')
            if db.execute('SELECT COUNT(*) FROM channel_grants WHERE owner=?', (owner,)).fetchone()[0] >= 32:
                raise Problem(409, 'channel_limit')
            db.execute('INSERT INTO channel_grants VALUES (?,?,?,?,?)', (owner, cid, name, vid, now))
        db.execute('INSERT OR REPLACE INTO channel_picks VALUES (?,?,?,?,?,?)',
                   (owner, cid, vid, title, seconds, now))
        db.execute('''DELETE FROM channel_picks WHERE rowid IN
                   (SELECT rowid FROM channel_picks WHERE owner=? AND channel=?
                    ORDER BY added DESC, rowid DESC LIMIT -1 OFFSET 128)''', (owner, cid))
        entry = catalog(for_owner(db, cfg, owner)).get(vid)
        if not entry or entry.get('channel_id', cid) != cid:
            raise Problem(403, 'video_excluded')
    if not known:
        wake_worker()
    return 200, details(vid, entry)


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
        rows = read_index(cid)
        for vid, row in cfg.get('_picks', {}).get(cid, {}).items():
            rows.setdefault(vid, row)
        for vid, row in rows.items():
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


def refresh(cfg, cid, full=False, recent=False):
    from yt_dlp import YoutubeDL

    if cid not in dict(approved(cfg)):
        raise ValueError('channel not approved')
    previous = read_index(cid)
    options = dict(quiet=True, no_warnings=True, cachedir=False, extract_flat='in_playlist',
                   skip_download=True, socket_timeout=10, retries=1, extractor_retries=1,
                   playlistend=60 if recent or (previous and not full) else MAX_ITEMS)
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
    for cid, _ in sorted(approved(cfg), key=lambda pair: index_path(pair[0]).exists()):
        marker = index_path(cid).with_suffix('.attempt')
        if marker.exists() and time.time() - marker.stat().st_mtime < 86400:
            continue
        marker.touch(mode=0o600)
        try:
            new = not index_path(cid).exists()
            with deadline(45):
                refresh(cfg, cid, recent=new)
            # Show recent uploads first. A failed backfill retains that fast first page.
            if new:
                with deadline(240):
                    refresh(cfg, cid, full=True)
        except Exception:
            # Preserve the last good index if YouTube or the metadata client is unavailable.
            print(f'Y2Tube channel refresh failed for {cid}', file=sys.stderr)
        break
