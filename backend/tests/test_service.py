import contextlib
import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import service
import worker
import channels


class ServiceTest(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.state = self.root / 'state'
        self.media = self.state / 'media'
        for module in (service, worker):
            for key, value in {'ROOT': self.root, 'STATE': self.state, 'MEDIA': self.media}.items():
                self.enterContext(patch.object(module, key, value))
        self.enterContext(patch.object(service, 'wake_worker'))
        self.enterContext(patch.object(channels, 'STATE', self.state))
        self.owner = hashlib.sha256(b'owner').hexdigest()
        self.other = hashlib.sha256(b'other').hexdigest()
        self.ids = ('test0000001', 'test0000002', 'test0000003')
        self.cfg = json.loads((Path(service.__file__).parent / 'config.example.json').read_text())
        self.cfg.update(token_hashes=[self.owner, self.other], max_bytes=1024, cache_bytes=2048)
        self.db = self.enterContext(contextlib.closing(service.connect()))
        catalog = {vid: dict(title='Offline test ' + vid, channel='Creator', duration=2,
                             height=360, source='original') for vid in self.ids}
        (self.root / 'catalog.json').write_text(json.dumps(catalog), encoding='utf-8')
        originals = self.root / 'originals'
        originals.mkdir()
        self.binary = b'\x00\x00\x00\x18ftypisom' + bytes(500)
        for vid in self.ids:
            (originals / f'{vid}.mp4').write_bytes(self.binary)

    def request(self, operation, args=None, owner=None):
        return service.request(self.db, self.cfg, owner or self.owner, operation, args or {})

    def download(self, index=0):
        code, job = self.request('download', {'id': self.ids[index]})
        self.assertEqual(code, 202)
        return job['job']

    def assert_problem(self, code, function, *args):
        with self.assertRaises(service.Problem) as exc:
            function(*args)
        self.assertEqual(exc.exception.code, code)

    def test_catalog_authentication_and_input(self):
        self.assert_problem('unauthorized', self.request, 'search', {'q': 'test'}, 'bad')
        self.assert_problem('invalid_video_id', self.request, 'info', {'id': '../abcdefgh'})
        self.assert_problem('invalid_video_id', self.request, 'info', {'id': ['test0000001']})
        self.assert_problem('video_not_in_catalog', self.request, 'info', {'id': 'notallowed1'})
        self.assert_problem('unexpected_field', self.request, 'download',
                            {'id': self.ids[0], 'url': 'https://example.test'})
        self.assertEqual(len(self.request('search', {'q': 'offLine creator'})[1]['items']), 3)
        self.assertEqual(self.request('info', {'id': self.ids[0]})[1]['qualities'], [360])

    def test_channel_search_and_revocation(self):
        cid = 'UC' + 'X' * 22
        self.cfg.update(youtube_enabled=True, youtube_channels={cid: 'My Channel'}, youtube_aliases={'mc': cid})
        items = {f'clip{i:07d}': ['Test film', 21600] for i in range(52)}
        items[self.ids[0]] = ['Should not override a manual entry', 4]
        items['clip9999999'] = ['Too long', 21601]
        channels.index_path(cid).write_text(json.dumps(items))
        self.assertEqual(self.request('info', {'id': self.ids[0]})[1]['channel'], 'Creator')
        page = self.request('search', {'q': 'MC film'})[1]
        self.assertTrue(page['more'])
        self.assertEqual(len(page['items']), 24)
        last = self.request('search', {'q': 'mc', 'offset': '48'})[1]
        self.assertFalse(last['more'])
        self.assertEqual(len(last['items']), 4)
        self.assertEqual(last['items'][0]['duration'], 21600)
        self.assert_problem('invalid_offset', self.request, 'search', {'q': 'mc', 'offset': '-1'})
        self.assert_problem('video_not_in_catalog', self.request, 'download', {'id': 'clip9999999'})
        self.cfg['youtube_channels'] = {}
        self.assert_problem('video_not_in_catalog', self.request, 'download', {'id': 'clip0000001'})

    def test_private_channel_directory_and_upload_pages(self):
        a, b, empty = ['UC' + c * 22 for c in 'ABC']
        self.cfg.update(youtube_enabled=True, youtube_channels={a: 'One', b: 'Two', empty: 'Empty'})
        data = {f'clip{i:07d}': ['Episode ' + str(i), 100] for i in range(30)}
        data[self.ids[0]] = ['Manual original', 1]
        data['excluded001'] = ['Explicit denial', 10]
        data['toolong0001'] = ['Over duration limit', 21601]
        manual = self.root / 'catalog.json'
        manual.write_text(json.dumps({**json.loads(manual.read_text()),
                                      'excluded001': dict(source='youtube', youtube_permission=False)}))
        channels.index_path(a).write_text(json.dumps(data))
        channels.index_path(b).write_text(json.dumps({'test0000099': ['Another channel', 15]}))
        self.assert_problem('unauthorized', self.request, 'channels', {}, 'bad')
        self.assert_problem('unauthorized', self.request, 'uploads', {'channel': a}, 'bad')
        self.assertEqual(self.request('channels')[1], dict(total=2, items=[
            dict(id=a, name='One', count=30), dict(id=b, name='Two', count=1)]))
        self.assertEqual(self.request('channels', {'offset': '1'})[1]['items'][0]['id'], b)
        first = self.request('uploads', {'channel': a})[1]
        last = self.request('uploads', {'channel': a, 'offset': '24'})[1]
        self.assertEqual((first['channel'], first['total'], len(first['items'])), (a, 30, 24))
        self.assertEqual([v['id'] for v in last['items']], list(data)[24:30])
        self.assert_problem('invalid_offset', self.request, 'uploads', {'channel': a, 'offset': '-1'})
        self.assert_problem('invalid_channel', self.request, 'uploads', {'channel': '../catalog'})
        self.cfg['youtube_channels'].pop(a)
        self.assert_problem('channel_not_in_catalog', self.request, 'uploads', {'channel': a})
        self.cfg['youtube_enabled'] = False
        self.assertEqual(self.request('channels')[1]['items'], [])

    def test_channel_confirmation_and_owner_isolation(self):
        cid = 'UC' + 'Q'*22
        vid = 'creator0001'
        args = dict(action='add', channel=cid, id=vid, channel_permission=True)
        self.cfg.update(youtube_enabled=True, channel_managers=[self.owner, self.other])
        self.assertEqual(self.request('permissions')[1], dict(can_add=True, channels=[]))
        video = dict(channel='Example Creator', title='Episode One', duration=75)
        with patch.object(worker, 'source_info', return_value=video) as lookup:
            self.assertEqual(self.request('permission', args)[1]['id'], vid)
            self.assertEqual(self.request('permission', args)[1]['id'], vid)
            self.request('permission', dict(action='resolve', id=vid, channel=cid))
            lookup.assert_called_once_with(self.cfg, vid, cid)
        self.assertEqual(self.request('permissions')[1]['channels'][0]['removable'], True)
        self.assertEqual(self.request('uploads', {'channel': cid})[1]['total'], 1)
        self.assertEqual(self.request('channels', owner=self.other)[1]['total'], 0)
        self.assert_problem('video_not_in_catalog', self.request, 'info', {'id': vid}, self.other)
        self.assertEqual(self.request('download', {'id': vid})[0], 202)
        row = worker.claim(self.db)
        with patch.object(worker, 'extract', return_value={'height': 360}) as extract, \
                patch.object(worker, 'download_format', side_effect=lambda form, stream, f: f.write(self.binary)):
            worker.process(self.db, self.cfg, row)
            extract.assert_called_once_with(self.cfg, vid, 360, cid)
        self.assertEqual(self.request('file', {'job': row['job']})[0], 200)
        channels.index_path(cid).write_text(json.dumps({'creator0002': ['Another upload', 12]}))
        self.assertEqual(self.request('channels')[1]['items'][0]['count'], 2)
        self.request('permission', dict(action='remove', channel=cid))
        self.assert_problem('video_not_in_catalog', self.request, 'file', {'job': row['job']})
        self.assert_problem('video_not_in_catalog', self.request, 'download', {'id': 'creator0002'})
        self.assert_problem('channel_permission_required', self.request, 'permission',
                            dict(action='resolve', id=vid, channel=cid))
        self.assertEqual(self.request('permissions')[1]['channels'], [])
        self.assertEqual(self.db.execute('SELECT COUNT(*) FROM channel_picks').fetchone()[0], 0)

    def test_grant_must_be_explicit_enabled_and_verified(self):
        cid = 'UC' + 'Q'*22
        args = dict(action='add', channel=cid, id='creator0001', channel_permission=True)
        self.assert_problem('unauthorized', self.request, 'permission', args, 'anonymous')
        self.assert_problem('channel_management_disabled', self.request, 'permission', args)
        self.cfg.update(youtube_enabled=True, channel_managers=[self.owner])
        self.assert_problem('channel_management_disabled', self.request, 'permission', args, self.other)
        with patch.object(worker, 'source_info', side_effect=service.Problem(422, 'source_restricted_or_unavailable')) as lookup:
            for value in (False, 1, 'true', None):
                self.assert_problem('channel_permission_required', self.request, 'permission',
                                    dict(args, channel_permission=value))
            self.assert_problem('unexpected_field', self.request, 'permission', dict(args, url='https://example.test'))
            self.assert_problem('invalid_channel', self.request, 'permission', dict(args, channel='name'))
            self.assert_problem('source_restricted_or_unavailable', self.request, 'permission', args)
            self.assertEqual(self.request('permissions')[1]['channels'], [])
            (self.root / 'catalog.json').write_text(json.dumps({
                args['id']: dict(source='youtube', youtube_permission=False)}))
            self.assert_problem('video_excluded', self.request, 'permission', args)
            lookup.assert_called_once()
        self.cfg.update(youtube_channels={cid: 'Shared channel'})
        self.assert_problem('channel_managed_by_server', self.request, 'permission', dict(action='remove', channel=cid))

    def test_channel_listing_and_source_constraints(self):
        cid = 'UC' + 'A' * 22
        source = dict(id='video000001', title='Live test', duration=21600, availability='public',
                      channel_id=cid, live_status='not_live')
        listing = dict(channel_id=cid, _type='playlist', entries=[source])
        self.assertIn(source['id'], channels.select_uploads(listing, cid, 21600))
        self.assertTrue(worker.allowed_source(source, source['id'], cid, 21600))
        for change in (dict(channel_id='different'), dict(availability='unlisted'), dict(age_limit=18),
                       dict(duration=21601), dict(live_status='is_live')):
            unsafe = dict(source, **change)
            self.assertFalse(worker.allowed_source(unsafe, source['id'], cid, 21600))
            with self.assertRaises(ValueError):
                channels.select_uploads(dict(listing, entries=[unsafe]), cid, 21600)
        with self.assertRaises(ValueError):
            channels.select_uploads(listing, 'wrong', 21600)

    def test_transfer_status_isolation_delete_and_expiry(self):
        job = self.download()
        self.assertEqual(self.download(), job)
        self.assert_problem('job_not_found', self.request, 'status', {'job': job}, self.other)
        self.assert_problem('file_not_ready', self.request, 'file', {'job': job})
        row = worker.claim(self.db)
        stream = worker.BoundStream(self.db, job, 1024)
        stream.check(80, 400, publish=True)
        self.assertEqual(self.request('status', {'job': job})[1]['bytes'], 80)
        worker.process(self.db, self.cfg, row)
        self.assertEqual(self.request('file', {'job': job})[1]['height'], 360)
        self.assertEqual((self.media / f'{job}.mp4').read_bytes(), self.binary)
        self.assertEqual(self.request('cancel', {'job': job})[1]['state'], 'cancelled')
        self.assertFalse((self.media / f'{job}.mp4').exists())
        newer = self.download()
        worker.process(self.db, self.cfg, worker.claim(self.db))
        self.db.execute('UPDATE jobs SET updated=0 WHERE job=?', (newer,))
        self.assert_problem('job_expired', self.request, 'file', {'job': newer})
        worker.cleanup(self.db, self.cfg)
        self.assertFalse((self.media / f'{newer}.mp4').exists())

    def test_quota_is_atomic_under_concurrent_requests(self):
        def create(vid):
            with contextlib.closing(service.connect()) as db:
                try:
                    service.enqueue(db, self.cfg, self.owner if vid == self.ids[0] else self.other, vid, 360)
                except service.Problem as error:
                    return error.code
            return 'queued'

        with ThreadPoolExecutor(max_workers=3) as pool:
            outcomes = list(pool.map(create, self.ids))
        self.assertEqual(sorted(outcomes), ['cache_full', 'queued', 'queued'])

    def test_cancellation_and_interrupted_recovery(self):
        job = self.download()
        row = worker.claim(self.db)
        self.assertEqual(self.request('cancel', {'job': job})[1]['state'], 'cancelling')
        worker.process(self.db, self.cfg, row)
        self.assertEqual(self.request('status', {'job': job})[1]['state'], 'cancelled')
        job = self.download()
        worker.claim(self.db)
        (self.media / f'{job}.part').write_bytes(b'partial')
        (self.media / 'unrelated.mp4').write_bytes(b'preserve')
        worker.recover(self.db, self.cfg)
        self.assertEqual(self.request('status', {'job': job})[1]['error'], 'interrupted')
        self.assertFalse((self.media / f'{job}.part').exists())
        self.assertTrue((self.media / 'unrelated.mp4').exists())

    def test_oversize_and_incomplete_transfers(self):
        job = self.download()
        worker.claim(self.db)
        stream = worker.BoundStream(self.db, job, 1024)
        self.assert_problem('video_too_large', stream.copy, io.BytesIO(self.binary), io.BytesIO(), 1025)
        self.assert_problem('transfer_interrupted', stream.copy,
                            io.BytesIO(self.binary), io.BytesIO(), len(self.binary) + 10)

    def test_request_rate(self):
        self.cfg['requests_per_minute'] = 1
        with patch.object(service.time, 'time', return_value=60 * (int(time.time()) // 60) + 1):
            self.request('info', {'id': self.ids[0]})
            self.assert_problem('rate_limited', self.request, 'info', {'id': self.ids[0]})

    def test_format_selection_stays_progressive_bounded_and_unrestricted(self):
        fmt = dict(ext='mp4', protocol='https', vcodec='avc1', acodec='mp4a', height=360, fps=30)
        self.assertEqual(worker.choose_format([fmt, dict(fmt, height=480)], 360, 1024), fmt)
        self.assert_problem('compatible_format_unavailable', worker.choose_format,
                            [dict(fmt, has_drm=True), dict(fmt, acodec='none'), dict(fmt, filesize=1025)], 360, 1024)


if __name__ == '__main__':
    unittest.main()
