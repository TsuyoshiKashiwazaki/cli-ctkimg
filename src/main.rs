mod meta;

use std::env;
use std::ffi::{OsStr, OsString};
use std::fs::{self, File, OpenOptions};
use std::io;
use std::os::raw::{c_char, c_int};
#[cfg(unix)]
use std::io::Read;
#[cfg(unix)]
use std::os::unix::fs::{FileExt, OpenOptionsExt};
#[cfg(unix)]
use std::os::unix::process::ExitStatusExt;
#[cfg(windows)]
use std::ffi::c_void;
#[cfg(windows)]
use std::os::windows::{ffi::OsStrExt, fs::FileExt, io::{AsRawHandle, FromRawHandle}};
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode, Stdio};
use std::thread;
use std::time::{Duration, Instant};

const VERSION: &str = "ctkimg 1.0.1";
const HELP: &str = "ctkimg [--quality 1..100] [--] INPUT OUTPUT\nDetect input by content; select output by filename extension.\nInput: JPEG, PNG, WebP, AVIF, JP2, JPEG XR. Output: .webp .avif .jp2 .jxr .png\nStatic 8-bit images only. Default quality: 80; quality scales differ by format.\nExisting output is never overwritten. --formats lists supported formats.";
const MAX_INPUT: u64 = 128 * 1024 * 1024;
const MAX_PIXELS: u64 = 24_000_000;
#[repr(C)]
struct Img {
    w: u32,
    h: u32,
    rgba: *mut u8,
}
impl Drop for Img {
    fn drop(&mut self) {
        unsafe { img_drop(self) }
    }
}
type Reader = unsafe extern "C" fn(*const c_char, *mut Img, *mut c_char) -> c_int;
type Writer = unsafe extern "C" fn(*const c_char, *const Img, c_int, *mut c_char) -> c_int;
extern "C" {
    fn img_drop(im: *mut Img);
    fn worker_limits(parent: u32, nonce: u64) -> c_int;
    fn watch_interrupts() -> c_int;
    fn cancel_signal() -> c_int;
    fn worker_input_header(out: *mut u8, len: u32) -> c_int;
    fn ctk_meta_set(kind: c_int, data: *const u8, size: usize) -> c_int;
    fn ctk_meta_get(kind: c_int, size: *mut usize) -> *const u8;
    fn ctk_input_size(size: *mut u64) -> c_int;
    fn ctk_input_read(offset: u64, out: *mut u8, size: usize) -> c_int;
    fn ctk_output_size(size: *mut u64) -> c_int;
    fn ctk_output_load(out: *mut u8, size: usize) -> c_int;
    fn ctk_output_store(data: *const u8, size: usize) -> c_int;
    #[cfg(unix)]
    fn input_nonblocking_flag() -> c_int;
    #[cfg(windows)]
    fn random_id(out: *mut u64) -> c_int;
    #[cfg(windows)]
    fn create_private_file(path: *const u16) -> *mut c_void;
    #[cfg(windows)]
    fn create_worker_job(nonce: u64) -> *mut c_void;
    #[cfg(windows)]
    fn attach_worker_job(job: *mut c_void, worker: *mut c_void) -> c_int;
    #[cfg(windows)]
    fn drop_worker_job(job: *mut c_void);
    fn jpeg_read(p: *const c_char, i: *mut Img, e: *mut c_char) -> c_int;
    fn png_read(p: *const c_char, i: *mut Img, e: *mut c_char) -> c_int;
    fn webp_read(p: *const c_char, i: *mut Img, e: *mut c_char) -> c_int;
    fn avif_read(p: *const c_char, i: *mut Img, e: *mut c_char) -> c_int;
    fn jp2_read(p: *const c_char, i: *mut Img, e: *mut c_char) -> c_int;
    fn jxr_read(p: *const c_char, i: *mut Img, e: *mut c_char) -> c_int;
    fn png_write(p: *const c_char, i: *const Img, q: c_int, e: *mut c_char) -> c_int;
    fn webp_write(p: *const c_char, i: *const Img, q: c_int, e: *mut c_char) -> c_int;
    fn avif_write(p: *const c_char, i: *const Img, q: c_int, e: *mut c_char) -> c_int;
    fn jp2_write(p: *const c_char, i: *const Img, q: c_int, e: *mut c_char) -> c_int;
    fn jxr_write(p: *const c_char, i: *const Img, q: c_int, e: *mut c_char) -> c_int;
}
fn detect(f: &File) -> Result<&'static str, String> {
    let mut b = [0u8; 32];
    #[cfg(unix)]
    let n = f.read_at(&mut b, 0);
    #[cfg(windows)]
    let n = f.seek_read(&mut b, 0);
    let n = n.map_err(|e| e.to_string())?;
    classify(&b[..n])
}
fn classify(b: &[u8]) -> Result<&'static str, String> {
    if b.starts_with(b"\xff\xd8\xff") {
        Ok("jpeg")
    } else if b.starts_with(b"\x89PNG\r\n\x1a\n") {
        Ok("png")
    } else if b.starts_with(b"RIFF") && b.get(8..12) == Some(b"WEBP") {
        Ok("webp")
    } else if b.starts_with(b"\0\0\0\x0cjP  \r\n\x87\n") {
        Ok("jp2")
    } else if b.starts_with(b"II\xbc\x01") {
        Ok("jxr")
    } else if b.get(4..8) == Some(b"ftyp") {
        Ok("avif")
    } else {
        Err("unsupported or invalid image signature".into())
    }
}
fn reader(id: &str) -> Option<Reader> {
    match id {
        "jpeg" => Some(jpeg_read),
        "png" => Some(png_read),
        "webp" => Some(webp_read),
        "avif" => Some(avif_read),
        "jp2" => Some(jp2_read),
        "jxr" => Some(jxr_read),
        _ => None,
    }
}
fn writer(id: &str) -> Option<Writer> {
    match id {
        "png" => Some(png_write),
        "webp" => Some(webp_write),
        "avif" => Some(avif_write),
        "jp2" => Some(jp2_write),
        "jxr" => Some(jxr_write),
        _ => None,
    }
}
fn quality(q: &OsStr) -> Result<c_int, String> {
    q.to_str()
        .and_then(|v| v.parse::<i32>().ok())
        .filter(|v| (1..=100).contains(v))
        .ok_or_else(|| "quality must be 1..100".to_string())
}
fn text(err: &[u8]) -> String {
    let n = err.iter().position(|&c| c == 0).unwrap_or(err.len());
    if n == 0 {
        return "codec failed".into();
    }
    String::from_utf8_lossy(&err[..n]).into_owned()
}
fn worker(dst: &OsStr, q: c_int, parent: u32, nonce: u64) -> Result<(), String> {
    if unsafe { worker_limits(parent, nonce) } == 0 {
        return Err("cannot set worker resource limits".into());
    }
    let mut header = [0u8; 32];
    let n = unsafe { worker_input_header(header.as_mut_ptr(), header.len() as u32) };
    if n < 0 || n as usize > header.len() {
        return Err("worker requires separate regular input and empty output files".into());
    }
    let source = classify(&header[..n as usize])?;
    let read = reader(source).ok_or("invalid input format")?;
    let target = dst.to_str().ok_or("unsupported output format")?;
    let write = writer(target).ok_or("unsupported output format")?;
    let mut im = Img {
        w: 0,
        h: 0,
        rgba: std::ptr::null_mut(),
    };
    let mut err = [0u8; 256];
    if unsafe { read(std::ptr::null(), &mut im, err.as_mut_ptr().cast()) } == 0 {
        return Err(text(&err));
    }
    if im.rgba.is_null()
        || im.w == 0
        || im.h == 0
        || im.w > 32768
        || im.h > 32768
        || u64::from(im.w) * u64::from(im.h) > MAX_PIXELS
    {
        return Err("invalid image dimensions".into());
    }
    let found = input_metadata(source)?;
    if unsafe {
        ctk_meta_set(0, found.exif.as_ptr(), found.exif.len()) == 0
            || ctk_meta_set(1, found.xmp.as_ptr(), found.xmp.len()) == 0
    } {
        return Err("not enough memory for metadata".into());
    }
    err.fill(0);
    if unsafe { write(std::ptr::null(), &im, q, err.as_mut_ptr().cast()) } == 0 {
        return Err(text(&err));
    }
    let (width, height) = (im.w, im.h);
    drop(im);
    if matches!(target, "webp" | "png" | "jp2" | "jxr") && !(found.exif.is_empty() && found.xmp.is_empty()) {
        let mut size = 0u64;
        if unsafe { ctk_output_size(&mut size) } == 0 || size == 0 || size > MAX_INPUT {
            return Err("cannot read the encoded image".into());
        }
        let mut encoded = vec![0u8; size as usize];
        if unsafe { ctk_output_load(encoded.as_mut_ptr(), encoded.len()) } == 0 {
            return Err("cannot read the encoded image".into());
        }
        let stored = meta::embed(target, encoded, &found, width, height)?;
        if stored.len() as u64 > MAX_INPUT {
            return Err("output exceeds 128 MiB; no output saved".into());
        }
        if unsafe { ctk_output_store(stored.as_ptr(), stored.len()) } == 0 {
            return Err("cannot write metadata to the output".into());
        }
    }
    Ok(())
}
/// Gathers the metadata of the input image, ready to be stored in the output.
fn input_metadata(source: &str) -> Result<meta::Meta, String> {
    let mut raw = meta::Raw::default();
    if source == "avif" {
        // This decoder hands the blocks over itself.
        for (kind, slot) in [(0, &mut raw.exif), (1, &mut raw.xmp)] {
            let mut size = 0usize;
            let data = unsafe { ctk_meta_get(kind, &mut size) };
            if !data.is_null() && size > 0 {
                *slot = unsafe { std::slice::from_raw_parts(data, size) }.to_vec();
            }
        }
    } else {
        let mut size = 0u64;
        if unsafe { ctk_input_size(&mut size) } == 0 {
            return Err("cannot read input metadata".into());
        }
        let mut read = |offset: u64, len: usize| -> Option<Vec<u8>> {
            if len > meta::MAX_BLOCK || offset.checked_add(len as u64)? > size {
                return None;
            }
            let mut buf = vec![0u8; len];
            (unsafe { ctk_input_read(offset, buf.as_mut_ptr(), len) } != 0).then_some(buf)
        };
        raw = meta::collect(source, size, &mut read)?;
    }
    meta::normalize(raw, matches!(source, "jpeg" | "png" | "webp"))
}
struct Temp(PathBuf);
impl Drop for Temp {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.0);
    }
}
#[cfg(unix)]
fn open_temp(path: &Path) -> io::Result<File> {
    OpenOptions::new().create_new(true).read(true).write(true).mode(0o600).open(path)
}
#[cfg(windows)]
fn open_temp(path: &Path) -> io::Result<File> {
    let path: Vec<u16> = path.as_os_str().encode_wide().chain(Some(0)).collect();
    let handle = unsafe { create_private_file(path.as_ptr()) };
    if handle.is_null() {
        return Err(io::Error::last_os_error());
    }
    Ok(unsafe { File::from_raw_handle(handle) })
}
fn create_temp(dir: &Path) -> io::Result<(Temp, File, u64)> {
    #[cfg(unix)]
    let mut rng = File::open("/dev/urandom")?;
    #[cfg(windows)]
    let dir = fs::canonicalize(dir)?;
    for _ in 0..16 {
        #[cfg(unix)]
        let id = {
            let mut bytes = [0; 8];
            rng.read_exact(&mut bytes)?;
            u64::from_ne_bytes(bytes)
        };
        #[cfg(windows)]
        let id = {
            let mut id = 0;
            if unsafe { random_id(&mut id) } == 0 {
                return Err(io::Error::other("cannot generate temporary file name"));
            }
            id
        };
        let path = dir.join(format!(".ctkimg-{id:016x}.tmp"));
        match open_temp(&path) {
            Ok(f) => return Ok((Temp(path), f, id)),
            Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
            Err(e) => return Err(e),
        }
    }
    Err(io::Error::new(io::ErrorKind::AlreadyExists, "temporary name unavailable"))
}
#[cfg(windows)]
struct WorkerJob(*mut c_void);
#[cfg(windows)]
impl WorkerJob {
    fn create(nonce: u64) -> io::Result<Self> {
        let job = unsafe { create_worker_job(nonce) };
        if job.is_null() { Err(io::Error::last_os_error()) } else { Ok(Self(job)) }
    }
    fn attach(&self, child: &std::process::Child) -> io::Result<()> {
        if unsafe { attach_worker_job(self.0, child.as_raw_handle()) } == 0 {
            Err(io::Error::last_os_error())
        } else {
            Ok(())
        }
    }
}
#[cfg(windows)]
impl Drop for WorkerJob {
    fn drop(&mut self) { unsafe { drop_worker_job(self.0) }; }
}
fn convert(input: &Path, output: &Path, q: c_int) -> Result<(), String> {
    let fmt = output
        .extension()
        .and_then(OsStr::to_str)
        .unwrap_or("")
        .to_ascii_lowercase();
    if writer(&fmt).is_none() {
        return Err("output extension must be .webp, .avif, .jp2, .jxr, or .png".into());
    }
    match fs::symlink_metadata(output) {
        Ok(_) => return Err("output already exists; refusing to overwrite".into()),
        Err(e) if e.kind() == io::ErrorKind::NotFound => (),
        Err(e) => return Err(e.to_string()),
    }
    let mut options = OpenOptions::new();
    options.read(true);
    #[cfg(unix)]
    options.custom_flags(unsafe { input_nonblocking_flag() });
    let f = options.open(input).map_err(|e| format!("input: {e}"))?;
    let info = f.metadata().map_err(|e| e.to_string())?;
    if !info.is_file() || info.len() > MAX_INPUT {
        return Err("input must be a regular file of at most 128 MiB".into());
    }
    detect(&f)?;
    if unsafe { watch_interrupts() } == 0 {
        return Err(format!("cannot handle interruption: {}", io::Error::last_os_error()));
    }
    let dir = output.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new("."));
    let (tmp, result, nonce) = create_temp(dir).map_err(|e| format!("output directory: {e}"))?;
    #[cfg(windows)]
    let job = WorkerJob::create(nonce).map_err(|e| format!("cannot set up worker resource limits: {e}"))?;
    #[cfg(target_os = "linux")]
    let exe = PathBuf::from("/proc/self/exe");
    #[cfg(not(target_os = "linux"))]
    let exe = env::current_exe().map_err(|e| e.to_string())?;
    let mut child = Command::new(exe)
        .arg("--codec-worker")
        .arg(&fmt)
        .arg(q.to_string())
        .arg(std::process::id().to_string())
        .arg(nonce.to_string())
        .env_clear()
        .stdin(Stdio::from(f))
        .stdout(Stdio::from(result.try_clone().map_err(|e| e.to_string())?))
        .spawn()
        .map_err(|e| e.to_string())?;
    #[cfg(windows)]
    if let Err(e) = job.attach(&child) {
        let _ = child.kill();
        let _ = child.wait();
        return Err(format!("cannot enforce worker resource limits: {e}"));
    }
    let start = Instant::now();
    let status = loop {
        if unsafe { cancel_signal() } != 0 {
            let _ = child.kill();
            let _ = child.wait();
            return Err("conversion interrupted".into());
        }
        match child.try_wait() {
            Ok(Some(s)) => break s,
            Ok(None) if start.elapsed() < Duration::from_secs(90) => {
                thread::sleep(Duration::from_millis(5))
            }
            other => {
                let _ = child.kill();
                let _ = child.wait();
                return Err(match other {
                    Err(e) => e.to_string(),
                    _ => "conversion timed out".into(),
                });
            }
        }
    };
    if !status.success() {
        #[cfg(unix)]
        if let Some(s) = status.signal() {
            return Err(format!("codec worker stopped (signal {s}); no output saved"));
        }
        #[cfg(windows)]
        if let Some(code) = status.code().filter(|&code| code != 1) {
            return Err(format!("codec worker stopped (status 0x{:08X}); no output saved", code as u32));
        }
        return Err("conversion failed; no output saved".into());
    }
    let len = result.metadata().map_err(|e| e.to_string())?.len();
    if len > MAX_INPUT {
        return Err("output exceeds 128 MiB; no output saved".into());
    }
    if len == 0 || detect(&result)? != fmt {
        return Err("codec did not produce the requested format".into());
    }
    result
        .sync_all()
        .map_err(|e| format!("cannot flush output: {e}"))?;
    if unsafe { cancel_signal() } != 0 {
        return Err("conversion interrupted".into());
    }
    fs::hard_link(&tmp.0, output)
        .map_err(|e| format!("cannot create output without overwriting: {e}"))?;
    Ok(())
}
fn run(a: Vec<OsString>) -> Result<(), String> {
    if a.len() == 1 && (a[0] == "--help" || a[0] == "-h") {
        println!("{HELP}");
        return Ok(());
    }
    if a.len() == 1 && a[0] == "--version" {
        println!("{VERSION}");
        return Ok(());
    }
    if a.len() == 1 && a[0] == "--formats" {
        println!("read: jpeg png webp avif jp2 jxr\nwrite: webp avif jp2 jxr png");
        return Ok(());
    }
    if a.len() == 5 && a[0] == "--codec-worker" {
        let parent = a[3].to_str().and_then(|s| s.parse().ok()).ok_or("invalid parent process")?;
        let nonce = a[4].to_str().and_then(|s| s.parse().ok()).ok_or("invalid worker identifier")?;
        return worker(&a[1], quality(&a[2])?, parent, nonce);
    }
    let mut args = a.iter();
    let mut q = 80;
    let mut files = Vec::new();
    let mut opts = true;
    while let Some(x) = args.next() {
        if opts && x == "--" {
            opts = false;
        } else if opts && x == "--quality" {
            q = quality(args.next().ok_or("--quality needs a value")?)?;
        } else if opts && x.to_string_lossy().starts_with('-') {
            return Err(format!(
                "unknown option: {} (see --help)",
                x.to_string_lossy()
            ));
        } else {
            files.push(x);
        }
    }
    if files.len() != 2 {
        return Err(HELP.into());
    }
    convert(Path::new(files[0]), Path::new(files[1]), q)
}
fn main() -> ExitCode {
    match run(env::args_os().skip(1).collect()) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("ctkimg: {e}");
            match unsafe { cancel_signal() } {
                0 => ExitCode::FAILURE,
                sig => ExitCode::from(128 + sig as u8),
            }
        }
    }
}
