//! Import completed files from an independent Y2Tube process.
use std::{env, ffi::OsString, io, path::PathBuf, process::Command};
use y2tube::shelf::Shelf;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<_> = env::args_os().skip(1).collect();
    let (file, import_id) = match args.as_slice() {
        [action, file, import_id] if action == "import-file" => (file.into(), import_id),
        [action, directory, video_id, import_id] if action == "import-saved" => {
            (saved_file(directory, video_id)?, import_id)
        }
        _ => {
            return Err(
                "usage: y2tube-sdk import-file FILE.mp4 IMPORT_ID\n       y2tube-sdk import-saved SHELF_DIR VIDEO_ID IMPORT_ID"
                    .into(),
            );
        }
    };
    let executable =
        env::var_os("Y2_MEDIA_IMPORT_CLIENT").unwrap_or_else(|| "y2-media-import-example".into());
    let result = Command::new(executable)
        .arg(file)
        .arg(import_id)
        .status()
        .map_err(|error| io::Error::other(format!("could not run the SDK client: {error}")))?;
    if !result.success() {
        return Err("the SDK import did not reach the Videos shelf".into());
    }
    Ok(())
}

fn saved_file(directory: &OsString, video_id: &OsString) -> io::Result<PathBuf> {
    let id = video_id
        .to_str()
        .ok_or_else(|| io::Error::other("invalid saved video ID"))?;
    let directory = PathBuf::from(directory);
    if !directory.symlink_metadata()?.is_dir() {
        return Err(io::Error::other("a Y2Tube shelf directory is required"));
    }
    let shelf = Shelf::open(directory)?;
    if !shelf.list()?.iter().any(|item| item.video.id == id) {
        return Err(io::Error::other(
            "completed video is absent from the Y2Tube shelf",
        ));
    }
    shelf.path(id, "mp4")
}
