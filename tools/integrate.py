#!/usr/bin/env python3
"""Apply Y2Tube at build time to a clean, supported Y2Reborn source checkout."""

import argparse
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
REBORN = '0232f51e7e1e986729471cbf70220b9e946a2b7c'
LINUX = '3d8877094ce2b27ed7a0580f753c60a2ff445f1f'


class Overlay:
    def __init__(self, repo):
        self.repo = repo
        self.changes = {}

    def edit(self, relative, old, new):
        path = self.repo / relative
        contents = self.changes.get(path)
        if contents is None:
            contents = path.read_text(encoding='utf-8')
        if contents.count(old) != 1:
            raise SystemExit(f'{relative}: source anchor changed ({old!r})')
        self.changes[path] = contents.replace(old, new, 1)

    def save(self):
        for path, contents in self.changes.items():
            path.write_text(contents, encoding='utf-8', newline='\n')


def core(overlay):
    root = 'crates/reborn-core/'
    overlay.edit(root + 'Cargo.toml', '[dependencies]\n',
                 '[dependencies]\ny2tube = { path = "../y2tube" }\n')
    overlay.edit(root + 'src/screens.rs', '    Videos,\n', '    Videos,\n    Y2Tube,\n')
    overlay.edit(root + 'src/lib.rs', 'pub enum Effect {\n',
                 'pub enum Effect {\n    Y2Tube(y2tube::Action),\n')
    overlay.edit(root + 'src/lib.rs', 'pub const RADIO_SOURCE: &str = "radio";',
                 'pub const RADIO_SOURCE: &str = "radio";\n\npub use y2tube;')
    lock = 'Cargo.lock'
    overlay.edit(lock, 'name = "reborn-core"', 'name = "reborn-core"')
    path = overlay.repo / lock
    entries = overlay.changes[path].split('[[package]]')
    for index, package in enumerate(entries):
        if package.startswith('\nname = "reborn-core"\n'):
            package = package.replace(' "serde_json",\n', ' "serde_json",\n "y2tube",\n')
            entries[index] = package
            break
    record = '\nname = "y2tube"\nversion = "1.0.0"\ndependencies = [\n "serde",\n "serde_json",\n]\n\n'
    index = next((i for i, block in enumerate(entries) if block.startswith('\nname = "zero')),
                 len(entries))
    if index == len(entries):
        entries[-1] += '\n'
        record = record.rstrip() + '\n'
    entries.insert(index, record)
    overlay.changes[path] = '[[package]]'.join(entries)


def ui(overlay):
    root = 'crates/reborn-ui/src/'
    overlay.edit(root + 'lib.rs', 'pub struct Ui {\n',
                 'pub struct Ui {\n    pub y2tube_visible: bool,\n    pub y2tube: reborn_core::y2tube::View,\n')
    overlay.edit(root + 'lib.rs', 'mod actions;', 'mod actions;\nmod y2tube;')
    overlay.edit(root + 'pages.rs', '        Screen::Home => Page::rows(home_rows(&m.settings, tracks)),',
                 '''        Screen::Home => {
            let mut rows = home_rows(&m.settings, tracks);
            if ui.y2tube_visible {
                rows.insert(rows.len().saturating_sub(1), row("Y2Tube", "y2tube_open", ""));
            }
            Page::rows(rows)
        }
        Screen::Y2Tube => crate::y2tube::page(ui, m),''')
    overlay.edit(root + 'screens.rs', '        Screen::Videos => keys!("videos"),',
                 '        Screen::Videos => keys!("videos"),\n        Screen::Y2Tube => keys!("y2tube"),')
    overlay.edit(root + 'screens.rs', '        Screen::Videos => "Videos".into(),',
                 '        Screen::Videos => "Videos".into(),\n        Screen::Y2Tube => crate::y2tube::title(m),')
    overlay.edit(root + 'screens.rs', '        Screen::Lyrics => crate::lyrics::draw(c, ui, m),',
                 '        Screen::Lyrics => crate::lyrics::draw(c, ui, m),\n'
                 '        Screen::Y2Tube => crate::y2tube::draw(c, ui, m, interactive),')
    overlay.edit(root + 'screens.rs', '        || film_playing(m)\n',
                 '        || film_playing(m)\n'
                 '        || (m.screen == Screen::Y2Tube && m.navigation.filter == "info")\n')
    overlay.edit(root + 'actions.rs', '        if key.starts_with(crate::views_books::SERIES) {',
                 '''        if m.screen == Screen::Y2Tube || key == "y2tube_open" {
            return self.select_y2tube(m, key);
        }
        if key.starts_with(crate::views_books::SERIES) {''')
    overlay.edit(root + 'keyboard.rs', '    RadioSearch,\n', '    RadioSearch,\n    Y2TubeText(String),\n')
    overlay.edit(root + 'keyboard.rs', '            Self::DeviceName => DEVICE_NAME_MAX_BYTES,',
                 '            Self::DeviceName => DEVICE_NAME_MAX_BYTES,\n'
                 '            Self::Y2TubeText(_) => 180,')
    for old, new in [('"Save"', '"Done"'), ('"Name".into()', '"Y2Tube".into()'),
                     ('"What cars and headphones show (empty: Y2Linux)".into()',
                      '"Search, video ID or address".into()')]:
        anchor = f'            Self::DeviceName => {old},'
        overlay.edit(root + 'keyboard.rs', anchor,
                     f'{anchor}\n            Self::Y2TubeText(_) => {new},')
    overlay.edit(root + 'context_menus.rs', '                    Purpose::RadioSearch => {',
                 '''                    Purpose::Y2TubeText(input) => self.submit_y2tube(m, &input, text),
                    Purpose::RadioSearch => {''')


def runtime(overlay):
    root = 'app/reborn/src/'
    overlay.edit(root + 'main.rs', 'mod video;', 'mod video;\nmod y2tube_app;')
    overlay.edit(root + 'main_loop.rs', '    let mut ui = Ui::default();',
                 '    let mut ui = Ui::default();\n'
                 '    ui.y2tube_visible = crate::y2tube_app::configured(&root);')
    overlay.edit(root + 'runtime/effects.rs', '            Effect::Radio(request) => self.radio(request)?,',
                 '            Effect::Radio(request) => self.radio(request)?,\n'
                 '            Effect::Y2Tube(action) => self.y2tube_action(action),')
    overlay.edit(root + 'runtime/transport.rs', '    pub(crate) fn finish_track_inner(&mut self) -> Result<(), String> {',
                 '''    pub(crate) fn finish_track_inner(&mut self) -> Result<(), String> {
        if self.y2tube_finished() {
            return Ok(());
        }''')
    overlay.edit(root + 'video.rs', '        self.video_tick();',
                 '        self.video_tick();\n        self.y2tube_tick();')
    overlay.edit(root + 'video.rs', '    failed: bool,', '    failed: bool,\n    decode_failed: bool,')
    overlay.edit(root + 'video.rs', '    failed: Option<i64>,',
                 '    failed: Option<i64>,\n    decode_failed: Option<i64>,')
    overlay.edit(root + 'video.rs', '        self.failed = None;',
                 '        self.failed = None;\n        self.decode_failed = None;')
    overlay.edit(root + 'video.rs', '        let fields = json!({',
                 '''        if result.is_err() { self.link.lock().decode_failed = true; }
        let fields = json!({''')
    overlay.edit(root + 'video.rs', '        let Some((_, link, thread)) = self.running.take() else {',
                 '        let Some((id, link, thread)) = self.running.take() else {')
    overlay.edit(root + 'video.rs', '        let _ = thread.join();\n        true',
                 '        let joined = thread.join();\n'
                 '        let state = link.lock();\n'
                 '        if joined.is_err() || state.failed || state.decode_failed {\n'
                 '            self.decode_failed = Some(id);\n'
                 '        }\n        true')
    overlay.edit(root + 'video.rs', '    fn video_tick(&mut self) {',
                 '''    pub(crate) fn y2tube_release_picture(&mut self, id: i64) -> bool {
        PLAYER.with_borrow_mut(|player| {
            player.stop();
            player.failed != Some(id) && player.decode_failed != Some(id)
        })
    }

    fn video_tick(&mut self) {''')
    path = 'crates/reborn-platform/src/storage.rs'
    anchor = 'pub fn pin_track(track: &Track, music: &Path) -> Result<PinnedTrack, String> {\n'
    overlay.edit(path, anchor, anchor + '''    if track.source_id == "y2tube" {
        let source = Source {
            id: "y2tube".into(),
            kind: MediaSource::Internal,
            root: PathBuf::from("/data/reborn/y2tube/media"),
            mount: "private Y2Tube shelf".into(),
            mount_id: None,
            online: true,
        };
        return pin_source_path(track, &source);
    }
''')
    overlay.edit(path, '#[derive(Clone, Debug)]\npub struct Mount {',
                 '''/// Whether Reborn no longer holds an open descriptor for this media inode.
pub fn file_released(path: &Path) -> std::io::Result<bool> {
    let target = fs::symlink_metadata(path)?;
    if !target.is_file() {
        return Ok(false);
    }
    for descriptor in fs::read_dir("/proc/self/fd")? {
        match fs::metadata(descriptor?.path()) {
            Ok(meta) if target.dev() == meta.dev() && target.ino() == meta.ino() => return Ok(false),
            Ok(_) => {}
            Err(err) if err.kind() == std::io::ErrorKind::NotFound => {}
            Err(err) => return Err(err),
        }
    }
    Ok(true)
}

#[derive(Clone, Debug)]
pub struct Mount {''')
    overlay.edit('crates/reborn-platform/src/lib.rs', 'pub mod storage;',
                 'pub mod storage;\npub mod y2tube_http;')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('checkout', type=Path)
    repo = parser.parse_args().checkout.resolve()
    git = ['git', '-C', str(repo)]
    if subprocess.check_output(git + ['rev-parse', 'HEAD'], text=True).strip() != REBORN:
        raise SystemExit(f'Check out Y2Reborn {REBORN} before applying the integration')
    if subprocess.check_output(git + ['status', '--porcelain'], text=True).strip():
        raise SystemExit('Use a separate, clean Y2Reborn checkout')
    overlay = Overlay(repo)
    core(overlay)
    ui(overlay)
    runtime(overlay)
    overlay.save()
    crate = repo / 'crates/y2tube'
    crate.mkdir()
    shutil.copy2(ROOT / 'native/Cargo.toml', crate)
    shutil.copytree(ROOT / 'native/src', crate / 'src')
    shutil.copy2(ROOT / 'tools/reborn_app.rs', repo / 'app/reborn/src/y2tube_app.rs')
    shutil.copy2(ROOT / 'tools/reborn_http.rs', repo / 'crates/reborn-platform/src/y2tube_http.rs')
    shutil.copy2(ROOT / 'tools/reborn_ui.rs', repo / 'crates/reborn-ui/src/y2tube.rs')
    shutil.copy2(ROOT / 'tools/reborn-y2tube.md', repo / 'docs/y2tube.md')
    print(f'Integrated Y2Tube into {repo}')


if __name__ == '__main__':
    main()
