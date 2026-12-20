//! Carries the metadata embedded in the input image (EXIF and XMP, plus the
//! legacy IPTC record and PNG text chunks converted to XMP) to the output.
//!
//! Everything here works on byte slices with explicit bounds; a container
//! that cannot be parsed is reported as an error instead of dropping data.

use std::os::raw::{c_int, c_ulong};

/// Upper bound for one metadata block. Larger blocks are refused.
pub const MAX_BLOCK: usize = 16 * 1024 * 1024;
const MAX_TEXT: usize = 65_536;

extern "C" {
    fn uncompress(dest: *mut u8, dest_len: *mut c_ulong, source: *const u8, source_len: c_ulong) -> c_int;
}

/// Reads `len` bytes at `offset` from the input image.
pub type ReadAt<'a> = &'a mut dyn FnMut(u64, usize) -> Option<Vec<u8>>;

#[derive(Default)]
pub struct Raw {
    pub exif: Vec<u8>,
    pub xmp: Vec<u8>,
    pub iim: Vec<u8>,
    pub text: Vec<(String, String)>,
}

#[derive(Default)]
pub struct Meta {
    pub exif: Vec<u8>,
    pub xmp: Vec<u8>,
}

fn be16(b: &[u8]) -> usize {
    (usize::from(b[0]) << 8) | usize::from(b[1])
}
fn be32(b: &[u8]) -> u64 {
    u64::from(u32::from_be_bytes([b[0], b[1], b[2], b[3]]))
}
fn le32(b: &[u8]) -> u64 {
    u64::from(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}
fn too_large() -> String {
    "embedded metadata block exceeds 16 MiB".into()
}
fn block(read: ReadAt, offset: u64, len: u64, what: &str) -> Result<Vec<u8>, String> {
    if len > MAX_BLOCK as u64 {
        return Err(too_large());
    }
    read(offset, len as usize).ok_or_else(|| format!("{what}: truncated metadata"))
}

/// Collects the raw metadata blocks of a JPEG, PNG, WebP or JP2 input.
pub fn collect(format: &str, size: u64, read: ReadAt) -> Result<Raw, String> {
    match format {
        "jpeg" => jpeg(size, read),
        "png" => png(size, read),
        "webp" => webp(size, read),
        "jp2" => jp2(size, read),
        "jxr" => jxr(size, read),
        _ => Ok(Raw::default()),
    }
}

fn jpeg(size: u64, read: ReadAt) -> Result<Raw, String> {
    const XMP: &[u8] = b"http://ns.adobe.com/xap/1.0/\0";
    const IRB: &[u8] = b"Photoshop 3.0\0";
    let mut raw = Raw::default();
    let mut irb = Vec::new();
    let mut pos = 2u64;
    for _ in 0..4096 {
        if pos + 4 > size {
            break;
        }
        let head = match read(pos, 4) {
            Some(h) => h,
            None => break,
        };
        if head[0] != 0xff {
            break;
        }
        let marker = head[1];
        if marker == 0xff {
            pos += 1;
            continue;
        }
        if marker == 0xd8 || marker == 0x01 || (0xd0..=0xd7).contains(&marker) {
            pos += 2;
            continue;
        }
        if marker == 0xda || marker == 0xd9 {
            break;
        }
        let len = be16(&head[2..]) as u64;
        if len < 2 || pos + 2 + len > size {
            break;
        }
        let body = len - 2;
        if marker == 0xe1 || marker == 0xed {
            let data = block(read, pos + 4, body, "JPEG")?;
            if marker == 0xe1 && data.starts_with(b"Exif\0\0") {
                if raw.exif.is_empty() {
                    raw.exif = data[6..].to_vec();
                }
            } else if marker == 0xe1 && data.starts_with(XMP) {
                if raw.xmp.is_empty() {
                    raw.xmp = data[XMP.len()..].to_vec();
                }
            } else if marker == 0xed && data.starts_with(IRB) {
                if irb.len() + data.len() > MAX_BLOCK {
                    return Err(too_large());
                }
                irb.extend_from_slice(&data[IRB.len()..]);
            }
        }
        pos += 2 + len;
    }
    raw.iim = photoshop_iim(&irb);
    Ok(raw)
}

/// Finds the IPTC record (resource 0x0404) in Photoshop image resources.
fn photoshop_iim(d: &[u8]) -> Vec<u8> {
    let mut pos = 0usize;
    while pos + 12 <= d.len() && &d[pos..pos + 4] == b"8BIM" {
        let id = be16(&d[pos + 4..]);
        let name = usize::from(d[pos + 6]);
        let mut p = pos + 7 + name;
        if (1 + name) % 2 == 1 {
            p += 1;
        }
        if p + 4 > d.len() {
            break;
        }
        let len = be32(&d[p..]) as usize;
        p += 4;
        if len > d.len() - p {
            break;
        }
        if id == 0x0404 {
            return d[p..p + len].to_vec();
        }
        pos = p + len + (len % 2);
    }
    Vec::new()
}

fn inflate(data: &[u8]) -> Option<Vec<u8>> {
    let mut cap = (data.len().saturating_mul(8)).clamp(4096, MAX_BLOCK);
    loop {
        let mut out = vec![0u8; cap];
        let mut n = cap as c_ulong;
        let r = unsafe { uncompress(out.as_mut_ptr(), &mut n, data.as_ptr(), data.len() as c_ulong) };
        if r == 0 {
            out.truncate(n as usize);
            return Some(out);
        }
        // Z_BUF_ERROR: the output did not fit.
        if r != -5 || cap >= MAX_BLOCK {
            return None;
        }
        cap = (cap * 4).min(MAX_BLOCK);
    }
}

fn latin1(b: &[u8]) -> String {
    b.iter().map(|&c| char::from(c)).collect()
}

fn png(size: u64, read: ReadAt) -> Result<Raw, String> {
    let mut raw = Raw::default();
    let mut pos = 8u64;
    for _ in 0..1_000_000 {
        if pos + 8 > size {
            break;
        }
        let head = match read(pos, 8) {
            Some(h) => h,
            None => break,
        };
        let len = be32(&head);
        let kind = [head[4], head[5], head[6], head[7]];
        if &kind == b"IEND" || pos + 12 + len > size {
            break;
        }
        if matches!(&kind, b"eXIf" | b"iTXt" | b"tEXt" | b"zTXt") {
            let body = block(read, pos + 8, len, "PNG")?;
            let cut = body.iter().position(|&c| c == 0);
            match (&kind, cut) {
                (b"eXIf", _) => {
                    if raw.exif.is_empty() {
                        raw.exif = body;
                    }
                }
                (b"iTXt", Some(cut)) if body.len() > cut + 3 => {
                    let key = latin1(&body[..cut]);
                    let compressed = body[cut + 1];
                    let rest = &body[cut + 3..];
                    let lang = rest.iter().position(|&c| c == 0);
                    let tr = lang.and_then(|l| rest[l + 1..].iter().position(|&c| c == 0).map(|t| l + 1 + t));
                    if let Some(tr) = tr {
                        let payload = &rest[tr + 1..];
                        let value = if compressed == 1 { inflate(payload) } else { Some(payload.to_vec()) };
                        let value = value.ok_or("PNG: compressed text metadata cannot be read")?;
                        if key == "XML:com.adobe.xmp" {
                            if raw.xmp.is_empty() {
                                raw.xmp = value;
                            }
                        } else if raw.text.len() < 64 {
                            raw.text.push((key, String::from_utf8_lossy(&value).into_owned()));
                        }
                    }
                }
                (b"tEXt", Some(cut)) => {
                    if raw.text.len() < 64 {
                        raw.text.push((latin1(&body[..cut]), latin1(&body[cut + 1..])));
                    }
                }
                (b"zTXt", Some(cut)) if body.len() > cut + 2 => {
                    let value = inflate(&body[cut + 2..]).ok_or("PNG: compressed text metadata cannot be read")?;
                    if raw.text.len() < 64 {
                        raw.text.push((latin1(&body[..cut]), latin1(&value)));
                    }
                }
                _ => (),
            }
        }
        pos += 12 + len;
    }
    Ok(raw)
}

fn webp(size: u64, read: ReadAt) -> Result<Raw, String> {
    let mut raw = Raw::default();
    let mut pos = 12u64;
    for _ in 0..100_000 {
        if pos + 8 > size {
            break;
        }
        let head = match read(pos, 8) {
            Some(h) => h,
            None => break,
        };
        let len = le32(&head[4..]);
        if pos + 8 + len > size {
            break;
        }
        if &head[..4] == b"EXIF" && raw.exif.is_empty() {
            raw.exif = block(read, pos + 8, len, "WebP")?;
        } else if &head[..4] == b"XMP " && raw.xmp.is_empty() {
            raw.xmp = block(read, pos + 8, len, "WebP")?;
        }
        pos += 8 + len + (len & 1);
    }
    Ok(raw)
}

const JP2_XMP: [u8; 16] = [
    0xbe, 0x7a, 0xcf, 0xcb, 0x97, 0xa9, 0x42, 0xe8, 0x9c, 0x71, 0x99, 0x94, 0x91, 0xe3, 0xaf, 0xac,
];
const JP2_EXIF: &[u8; 16] = b"JpgTiffExif->JP2";

fn jp2(size: u64, read: ReadAt) -> Result<Raw, String> {
    let mut raw = Raw::default();
    let mut pos = 0u64;
    for _ in 0..100_000 {
        if pos + 8 > size {
            break;
        }
        let head = match read(pos, 8) {
            Some(h) => h,
            None => break,
        };
        let mut len = be32(&head);
        let mut header = 8u64;
        if len == 1 {
            let large = match read(pos + 8, 8) {
                Some(l) => l,
                None => break,
            };
            len = u64::from_be_bytes([large[0], large[1], large[2], large[3], large[4], large[5], large[6], large[7]]);
            header = 16;
        } else if len == 0 {
            len = size - pos;
        }
        if len < header || pos + len > size {
            break;
        }
        if &head[4..8] == b"uuid" && len >= header + 16 {
            let id = match read(pos + header, 16) {
                Some(i) => i,
                None => break,
            };
            let body = len - header - 16;
            if id == JP2_XMP && raw.xmp.is_empty() {
                raw.xmp = block(read, pos + header + 16, body, "JP2")?;
            } else if id == JP2_EXIF && raw.exif.is_empty() {
                raw.exif = block(read, pos + header + 16, body, "JP2")?;
            }
        }
        pos += len;
    }
    Ok(raw)
}

/// Returns the position and byte order of the Orientation value in IFD0, if any.
fn tiff_orientation(t: &[u8]) -> Result<Option<(usize, bool)>, ()> {
    if t.len() < 14 {
        return Err(());
    }
    let le = match &t[..2] {
        b"II" => true,
        b"MM" => false,
        _ => return Err(()),
    };
    let u16at = |p: usize| if le { u16::from_le_bytes([t[p], t[p + 1]]) } else { u16::from_be_bytes([t[p], t[p + 1]]) };
    let u32at = |p: usize| {
        let b = [t[p], t[p + 1], t[p + 2], t[p + 3]];
        if le { u32::from_le_bytes(b) } else { u32::from_be_bytes(b) }
    };
    if u16at(2) != 42 {
        return Err(());
    }
    let ifd = u32at(4) as usize;
    if ifd < 8 || ifd > t.len() - 2 {
        return Err(());
    }
    let count = usize::from(u16at(ifd));
    if count > (t.len() - ifd - 2) / 12 {
        return Err(());
    }
    for i in 0..count {
        let p = ifd + 2 + 12 * i;
        if u16at(p) == 0x0112 && u16at(p + 2) == 3 && u32at(p + 4) == 1 {
            return Ok(Some((p + 8, le)));
        }
    }
    Ok(None)
}

/// Makes the collected blocks ready for the output image.
///
/// `displays_exif_rotation` is true for inputs whose viewers rotate the image
/// by the EXIF orientation (JPEG, PNG, WebP). Pixels are written as decoded,
/// so such an input is refused unless the orientation is normal.
pub fn normalize(mut raw: Raw, displays_exif_rotation: bool) -> Result<Meta, String> {
    let mut exif = std::mem::take(&mut raw.exif);
    if exif.starts_with(b"Exif\0\0") {
        exif.drain(..6);
    }
    if !exif.is_empty() {
        if exif.len() > MAX_BLOCK {
            return Err(too_large());
        }
        match tiff_orientation(&exif) {
            Err(()) if displays_exif_rotation => return Err("Malformed EXIF is not supported".into()),
            // The container does not use the value: the block is kept as it is.
            Err(()) => (),
            Ok(None) => (),
            Ok(Some((p, le))) => {
                let v = if le { u16::from_le_bytes([exif[p], exif[p + 1]]) } else { u16::from_be_bytes([exif[p], exif[p + 1]]) };
                if v != 1 {
                    if displays_exif_rotation {
                        return Err("Rotated EXIF orientation is not supported".into());
                    }
                    // The container ignores this value; the decoded pixels are upright.
                    let one = if le { 1u16.to_le_bytes() } else { 1u16.to_be_bytes() };
                    exif[p..p + 2].copy_from_slice(&one);
                }
            }
        }
    }
    let mut fields = Fields::default();
    fields.add_iim(&raw.iim);
    fields.add_text(&raw.text);
    let xmp = match xmp_passthrough(&raw.xmp) {
        Some(packet) => fields.supplement(packet).into_bytes(),
        None if raw.xmp.is_empty() => fields.packet().into_bytes(),
        // Not readable as an XMP packet: kept as it is.
        None => std::mem::take(&mut raw.xmp),
    };
    if xmp.len() > MAX_BLOCK {
        return Err(too_large());
    }
    Ok(Meta { exif, xmp })
}

/// Returns the packet with its orientation reset, or None when it cannot be read as XMP.
fn xmp_passthrough(xmp: &[u8]) -> Option<String> {
    let text = std::str::from_utf8(xmp).ok()?.trim_matches(|c: char| c == '\0' || c.is_ascii_whitespace());
    if !text.contains("rdf:RDF") {
        return None;
    }
    // The pixels are written upright: a stored orientation other than 1 would rotate them again.
    let mut out = String::with_capacity(text.len());
    let mut rest = text;
    while let Some(i) = rest.find("tiff:Orientation") {
        let (before, after) = rest.split_at(i + "tiff:Orientation".len());
        out.push_str(before);
        let t = after.trim_start();
        let skipped = after.len() - t.len();
        let b = t.as_bytes();
        if b.len() >= 4 && b[0] == b'=' {
            // attribute form: tiff:Orientation="6"
            let q = t[1..].trim_start();
            let lead = t.len() - q.len();
            let qb = q.as_bytes();
            if qb.len() >= 3 && (qb[0] == b'"' || qb[0] == b'\'') && qb[1].is_ascii_digit() && qb[2] == qb[0] {
                out.push_str(&after[..skipped + lead + 1]);
                out.push('1');
                rest = &after[skipped + lead + 2..];
                continue;
            }
        } else if b.len() >= 3 && b[0] == b'>' {
            // element form: <tiff:Orientation>6</tiff:Orientation>
            let v = t[1..].trim_start();
            let lead = t.len() - v.len();
            if v.as_bytes().first().is_some_and(u8::is_ascii_digit) && v[1..].trim_start().starts_with("</tiff:Orientation>") {
                out.push_str(&after[..skipped + lead]);
                out.push('1');
                rest = &after[skipped + lead + 1..];
                continue;
            }
        }
        rest = after;
    }
    out.push_str(rest);
    Some(out)
}

/// One text property: key, XMP prefix, namespace, name.
const PLAIN: [(&str, &str, &str, &str); 18] = [
    ("credit", "photoshop", NS_PHOTOSHOP, "Credit"),
    ("headline", "photoshop", NS_PHOTOSHOP, "Headline"),
    ("city", "photoshop", NS_PHOTOSHOP, "City"),
    ("state", "photoshop", NS_PHOTOSHOP, "State"),
    ("country", "photoshop", NS_PHOTOSHOP, "Country"),
    ("date_created", "photoshop", NS_PHOTOSHOP, "DateCreated"),
    ("source", "photoshop", NS_PHOTOSHOP, "Source"),
    ("instructions", "photoshop", NS_PHOTOSHOP, "Instructions"),
    ("authors_position", "photoshop", NS_PHOTOSHOP, "AuthorsPosition"),
    ("caption_writer", "photoshop", NS_PHOTOSHOP, "CaptionWriter"),
    ("transmission_reference", "photoshop", NS_PHOTOSHOP, "TransmissionReference"),
    ("category", "photoshop", NS_PHOTOSHOP, "Category"),
    ("urgency", "photoshop", NS_PHOTOSHOP, "Urgency"),
    ("location", "Iptc4xmpCore", NS_IPTC_CORE, "Location"),
    ("country_code", "Iptc4xmpCore", NS_IPTC_CORE, "CountryCode"),
    ("genre", "Iptc4xmpCore", NS_IPTC_CORE, "IntellectualGenre"),
    ("creator_tool", "xmp", NS_XMP, "CreatorTool"),
    ("create_date", "xmp", NS_XMP, "CreateDate"),
];
const NS_RDF: &str = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
const NS_DC: &str = "http://purl.org/dc/elements/1.1/";
const NS_PHOTOSHOP: &str = "http://ns.adobe.com/photoshop/1.0/";
const NS_IPTC_CORE: &str = "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/";
const NS_XMP: &str = "http://ns.adobe.com/xap/1.0/";

/// Values read from places that have no slot in the output containers.
#[derive(Default)]
struct Fields {
    title: String,
    description: String,
    copyright: String,
    creator: Vec<String>,
    keywords: Vec<String>,
    subject_codes: Vec<String>,
    supplemental_categories: Vec<String>,
    plain: Vec<(&'static str, String)>,
}

fn clean(v: &str) -> String {
    let s: String = v.chars().filter(|&c| c == '\n' || c == '\t' || !c.is_control()).collect();
    let s = s.trim();
    let mut end = s.len().min(MAX_TEXT);
    while !s.is_char_boundary(end) {
        end -= 1;
    }
    s[..end].to_string()
}
fn esc(v: &str) -> String {
    let mut out = String::with_capacity(v.len());
    for c in v.chars() {
        match c {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\'' => out.push_str("&apos;"),
            c => out.push(c),
        }
    }
    out
}

impl Fields {
    fn plain_mut(&mut self, key: &'static str) -> Option<&mut String> {
        if self.plain.iter().any(|(k, _)| *k == key) {
            return None;
        }
        self.plain.push((key, String::new()));
        self.plain.last_mut().map(|(_, v)| v)
    }
    fn set_plain(&mut self, key: &'static str, value: String) {
        if let Some(slot) = self.plain_mut(key) {
            *slot = value;
        }
    }

    /// Reads the IPTC record 2 datasets that have an XMP counterpart.
    fn add_iim(&mut self, d: &[u8]) {
        let mut pos = 0usize;
        let mut utf8 = false;
        let mut time = String::new();
        for _ in 0..4096 {
            if pos + 5 > d.len() || d[pos] != 0x1c {
                break;
            }
            let (record, set) = (d[pos + 1], d[pos + 2]);
            let len = be16(&d[pos + 3..]);
            if len & 0x8000 != 0 || pos + 5 + len > d.len() {
                break;
            }
            let value = &d[pos + 5..pos + 5 + len];
            pos += 5 + len;
            if record == 1 && set == 90 {
                utf8 = value == b"\x1b%G";
                continue;
            }
            if record != 2 {
                continue;
            }
            // Without a declared character set the text is UTF-8 when it decodes as such, Latin-1 otherwise.
            let text = match std::str::from_utf8(value) {
                Ok(t) => clean(t),
                Err(_) if utf8 => continue,
                Err(_) => clean(&latin1(value)),
            };
            if text.is_empty() {
                continue;
            }
            match set {
                5 if self.title.is_empty() => self.title = text,
                116 if self.copyright.is_empty() => self.copyright = text,
                120 if self.description.is_empty() => self.description = text,
                80 if self.creator.len() < 64 => self.creator.push(text),
                25 if self.keywords.len() < 64 => self.keywords.push(text),
                55 => {
                    let b = text.as_bytes();
                    if b.len() == 8 && b.iter().all(u8::is_ascii_digit) {
                        self.set_plain("date_created", format!("{}-{}-{}", &text[..4], &text[4..6], &text[6..8]));
                    }
                }
                60 => {
                    let b = text.as_bytes();
                    if time.is_empty() && b.len() >= 6 && b[..6].iter().all(u8::is_ascii_digit) {
                        time = format!("T{}:{}:{}", &text[..2], &text[2..4], &text[4..6]);
                        if b.len() == 11 && (b[6] == b'+' || b[6] == b'-') && b[7..].iter().all(u8::is_ascii_digit) {
                            time.push_str(&format!("{}:{}", &text[6..9], &text[9..11]));
                        }
                    }
                }
                4 => self.set_plain("genre", text),
                12 if self.subject_codes.len() < 64 => {
                    // "IPTC:15000000:Sport" carries the code in its second part.
                    let code = text.split(':').nth(1).filter(|c| c.len() == 8 && c.bytes().all(|b| b.is_ascii_digit()));
                    self.subject_codes.push(code.map_or(text.clone(), str::to_string));
                }
                20 if self.supplemental_categories.len() < 64 => self.supplemental_categories.push(text),
                65 => self.set_plain("creator_tool", text),
                10 => self.set_plain("urgency", text),
                15 => self.set_plain("category", text),
                40 => self.set_plain("instructions", text),
                85 => self.set_plain("authors_position", text),
                90 => self.set_plain("city", text),
                92 => self.set_plain("location", text),
                95 => self.set_plain("state", text),
                100 => self.set_plain("country_code", text),
                101 => self.set_plain("country", text),
                103 => self.set_plain("transmission_reference", text),
                105 => self.set_plain("headline", text),
                110 => self.set_plain("credit", text),
                115 => self.set_plain("source", text),
                122 => self.set_plain("caption_writer", text),
                _ => (),
            }
        }
        if !time.is_empty() {
            if let Some((_, date)) = self.plain.iter_mut().find(|(k, _)| *k == "date_created") {
                date.push_str(&time);
            }
        }
    }

    /// Maps the PNG text keywords defined by the PNG specification.
    fn add_text(&mut self, text: &[(String, String)]) {
        for (key, value) in text {
            let value = clean(value);
            if value.is_empty() {
                continue;
            }
            match key.as_str() {
                "Author" if self.creator.is_empty() => self.creator.push(value),
                "Copyright" if self.copyright.is_empty() => self.copyright = value,
                "Title" if self.title.is_empty() => self.title = value,
                "Description" | "Comment" if self.description.is_empty() => self.description = value,
                "Source" => self.set_plain("source", value),
                "Software" => self.set_plain("creator_tool", value),
                "Creation Time" => {
                    // Free text in PNG; kept when it starts with a calendar date (2026-11-03 or 2026-11-03 10:15:30).
                    let b = value.as_bytes();
                    let date = b.len() >= 10 && b[4] == b'-' && b[7] == b'-' && [0, 1, 2, 3, 5, 6, 8, 9].iter().all(|&i| b[i].is_ascii_digit());
                    let rest = value.get(10..).unwrap_or("");
                    let time = rest.is_empty() || (rest.len() >= 6 && matches!(rest.as_bytes()[0], b' ' | b'T') && rest.as_bytes()[1].is_ascii_digit());
                    if date && time {
                        self.set_plain("create_date", if rest.is_empty() { value } else { format!("{}T{}", &value[..10], &rest[1..]) });
                    }
                }
                _ => (),
            }
        }
    }

    /// Builds one rdf:Description with the properties `skip` does not report as present.
    fn description(&self, skip: &dyn Fn(&str, &str) -> bool) -> String {
        let alt = |v: &str| format!("<rdf:Alt><rdf:li xml:lang=\"x-default\">{}</rdf:li></rdf:Alt>", esc(v));
        let list = |kind: &str, items: &[String]| {
            let li: String = items.iter().map(|v| format!("<rdf:li>{}</rdf:li>", esc(v))).collect();
            format!("<rdf:{kind}>{li}</rdf:{kind}>")
        };
        let mut items: Vec<(&str, &str, &str, String)> = Vec::new();
        if !self.title.is_empty() {
            items.push(("dc", NS_DC, "title", alt(&self.title)));
        }
        if !self.creator.is_empty() {
            items.push(("dc", NS_DC, "creator", list("Seq", &self.creator)));
        }
        if !self.copyright.is_empty() {
            items.push(("dc", NS_DC, "rights", alt(&self.copyright)));
        }
        if !self.description.is_empty() {
            items.push(("dc", NS_DC, "description", alt(&self.description)));
        }
        if !self.keywords.is_empty() {
            items.push(("dc", NS_DC, "subject", list("Bag", &self.keywords)));
        }
        if !self.subject_codes.is_empty() {
            items.push(("Iptc4xmpCore", NS_IPTC_CORE, "SubjectCode", list("Bag", &self.subject_codes)));
        }
        if !self.supplemental_categories.is_empty() {
            items.push(("photoshop", NS_PHOTOSHOP, "SupplementalCategories", list("Bag", &self.supplemental_categories)));
        }
        for (key, prefix, uri, name) in PLAIN {
            if let Some((_, value)) = self.plain.iter().find(|(k, v)| *k == key && !v.is_empty()) {
                items.push((prefix, uri, name, esc(value)));
            }
        }
        let mut ns: Vec<(&str, &str)> = Vec::new();
        let mut body = String::new();
        for (prefix, uri, name, value) in items {
            if skip(prefix, name) {
                continue;
            }
            if !ns.iter().any(|(p, _)| *p == prefix) {
                ns.push((prefix, uri));
            }
            body.push_str(&format!("<{prefix}:{name}>{value}</{prefix}:{name}>\n"));
        }
        if body.is_empty() {
            return String::new();
        }
        let decl: String = ns.iter().map(|(p, u)| format!(" xmlns:{p}=\"{u}\"")).collect();
        format!("<rdf:Description rdf:about=\"\"{decl}>\n{body}</rdf:Description>")
    }

    /// A complete XMP packet, or an empty string when there is nothing to store.
    fn packet(&self) -> String {
        let block = self.description(&|_, _| false);
        if block.is_empty() {
            return String::new();
        }
        format!(
            "<?xpacket begin=\"\u{feff}\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n<rdf:RDF xmlns:rdf=\"{NS_RDF}\">\n{block}\n</rdf:RDF>\n</x:xmpmeta>\n<?xpacket end=\"w\"?>"
        )
    }

    /// Adds the properties the packet does not already carry.
    fn supplement(&self, xmp: String) -> String {
        let present = |prefix: &str, name: &str| {
            xmp.contains(&format!("<{prefix}:{name}")) || xmp.contains(&format!(" {prefix}:{name}="))
        };
        let block = self.description(&present);
        match (block.is_empty(), xmp.rfind("</rdf:RDF>")) {
            (false, Some(at)) => format!("{}{}\n{}", &xmp[..at], block, &xmp[at..]),
            _ => xmp,
        }
    }
}

fn crc32(parts: &[&[u8]]) -> u32 {
    let mut crc = 0xffff_ffffu32;
    for part in parts {
        for &b in *part {
            crc ^= u32::from(b);
            for _ in 0..8 {
                crc = if crc & 1 != 0 { (crc >> 1) ^ 0xedb8_8320 } else { crc >> 1 };
            }
        }
    }
    !crc
}

/// Stores the metadata in a freshly encoded WebP, PNG or JP2 image.
pub fn embed(format: &str, out: Vec<u8>, meta: &Meta, width: u32, height: u32) -> Result<Vec<u8>, String> {
    if meta.exif.is_empty() && meta.xmp.is_empty() {
        return Ok(out);
    }
    match format {
        "webp" => embed_webp(out, meta, width, height),
        "png" => embed_png(out, meta),
        "jp2" => embed_jp2(out, meta),
        "jxr" => embed_jxr(out, meta),
        _ => Some(out),
    }
    .ok_or_else(|| "cannot store metadata in the encoded image".to_string())
}

fn riff_chunk(out: &mut Vec<u8>, kind: &[u8; 4], data: &[u8]) {
    out.extend_from_slice(kind);
    out.extend_from_slice(&(data.len() as u32).to_le_bytes());
    out.extend_from_slice(data);
    if data.len() % 2 == 1 {
        out.push(0);
    }
}

fn embed_webp(src: Vec<u8>, meta: &Meta, width: u32, height: u32) -> Option<Vec<u8>> {
    if src.len() < 20 || &src[..4] != b"RIFF" || &src[8..12] != b"WEBP" || width == 0 || height == 0 || width > 1 << 24 || height > 1 << 24 {
        return None;
    }
    let riff = le32(&src[4..]) as usize;
    if riff % 2 == 1 || riff + 8 != src.len() {
        return None;
    }
    let mut flags = 0u8;
    let mut body_start = 12usize;
    let first = &src[12..16];
    if first == b"VP8X" {
        if src.len() < 30 || le32(&src[16..]) != 10 {
            return None;
        }
        // Animation, or metadata already present: not something this encoder writes.
        if src[20] & 0x0e != 0 {
            return None;
        }
        flags = src[20];
        body_start = 30;
    } else if first == b"VP8L" {
        if src.len() < 25 || src[20] != 0x2f {
            return None;
        }
        if (le32(&src[21..]) >> 28) & 1 == 1 {
            flags |= 0x10;
        }
    } else if first != b"VP8 " {
        return None;
    }
    if !meta.exif.is_empty() {
        flags |= 0x08;
    }
    if !meta.xmp.is_empty() {
        flags |= 0x04;
    }
    let mut out = Vec::with_capacity(src.len() + meta.exif.len() + meta.xmp.len() + 64);
    out.extend_from_slice(b"RIFF\0\0\0\0WEBP");
    let mut vp8x = [0u8; 10];
    vp8x[0] = flags;
    vp8x[4..7].copy_from_slice(&(width - 1).to_le_bytes()[..3]);
    vp8x[7..10].copy_from_slice(&(height - 1).to_le_bytes()[..3]);
    riff_chunk(&mut out, b"VP8X", &vp8x);
    out.extend_from_slice(&src[body_start..]);
    if !meta.exif.is_empty() {
        riff_chunk(&mut out, b"EXIF", &meta.exif);
    }
    if !meta.xmp.is_empty() {
        riff_chunk(&mut out, b"XMP ", &meta.xmp);
    }
    let total = u32::try_from(out.len() - 8).ok()?;
    out[4..8].copy_from_slice(&total.to_le_bytes());
    Some(out)
}

fn png_chunk(out: &mut Vec<u8>, kind: &[u8; 4], data: &[&[u8]]) {
    let len: usize = data.iter().map(|d| d.len()).sum();
    out.extend_from_slice(&(len as u32).to_be_bytes());
    out.extend_from_slice(kind);
    for d in data {
        out.extend_from_slice(d);
    }
    let mut parts: Vec<&[u8]> = vec![kind];
    parts.extend_from_slice(data);
    out.extend_from_slice(&crc32(&parts).to_be_bytes());
}

fn embed_png(src: Vec<u8>, meta: &Meta) -> Option<Vec<u8>> {
    // Signature (8) and the IHDR chunk (4 + 4 + 13 + 4).
    if src.len() < 33 || &src[..8] != b"\x89PNG\r\n\x1a\n" || &src[12..16] != b"IHDR" || be32(&src[8..]) != 13 {
        return None;
    }
    let mut out = Vec::with_capacity(src.len() + meta.exif.len() + meta.xmp.len() + 64);
    out.extend_from_slice(&src[..33]);
    if !meta.exif.is_empty() {
        png_chunk(&mut out, b"eXIf", &[&meta.exif]);
    }
    if !meta.xmp.is_empty() {
        png_chunk(&mut out, b"iTXt", &[b"XML:com.adobe.xmp\0\0\0\0\0", &meta.xmp]);
    }
    out.extend_from_slice(&src[33..]);
    Some(out)
}

fn embed_jp2(src: Vec<u8>, meta: &Meta) -> Option<Vec<u8>> {
    // Find the codestream box among the top-level boxes; nothing in a JP2 file
    // refers to it by absolute position, so boxes can be inserted before it.
    let mut pos = 0usize;
    let at = loop {
        if pos + 8 > src.len() {
            return None;
        }
        let len = be32(&src[pos..]) as usize;
        if &src[pos + 4..pos + 8] == b"jp2c" {
            break pos;
        }
        if len < 8 || len > src.len() - pos {
            return None;
        }
        pos += len;
    };
    let mut out = Vec::with_capacity(src.len() + meta.exif.len() + meta.xmp.len() + 64);
    out.extend_from_slice(&src[..at]);
    let mut uuid = |id: &[u8; 16], data: &[u8]| {
        out.extend_from_slice(&((data.len() + 24) as u32).to_be_bytes());
        out.extend_from_slice(b"uuid");
        out.extend_from_slice(id);
        out.extend_from_slice(data);
    };
    if !meta.xmp.is_empty() {
        uuid(&JP2_XMP, &meta.xmp);
    }
    if !meta.exif.is_empty() {
        uuid(JP2_EXIF, &meta.exif);
    }
    out.extend_from_slice(&src[at..]);
    Some(out)
}

// ---- TIFF-style directories: EXIF blocks and the JPEG XR container ----

/// Bytes per element for TIFF field types 1..=13.
const TYPE_SIZE: [usize; 14] = [0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4];
/// Swap unit per element (a rational is two 4-byte numbers).
const TYPE_UNIT: [usize; 14] = [0, 1, 1, 2, 4, 4, 1, 1, 2, 4, 4, 4, 8, 4];
const TAG_EXIF: u16 = 0x8769;
const TAG_GPS: u16 = 0x8825;
const TAG_INTEROP: u16 = 0xa005;
const TAG_XMP: u16 = 0x02bc;
const TAG_IPTC: u16 = 0x83bb;
/// Text tags that exist both in a TIFF/EXIF primary directory and in a JPEG XR container.
const DESCRIPTIVE_TEXT: [u16; 10] = [0x010d, 0x010e, 0x010f, 0x0110, 0x011d, 0x0131, 0x0132, 0x013b, 0x013c, 0x8298];
/// Rating and rating percentage, one 16-bit number each.
const DESCRIPTIVE_NUMBER: [u16; 2] = [0x4746, 0x4749];

struct Entry {
    tag: u16,
    kind: u16,
    count: u32,
    /// Little-endian value bytes; unused for a sub-directory or a verbatim entry.
    data: Vec<u8>,
    child: Option<Vec<Entry>>,
    /// An existing entry copied as it is (its offsets stay valid).
    verbatim: Option<[u8; 12]>,
}

/// Reads one directory. Values are returned in little-endian order.
fn read_dir(get: ReadAt, le: bool, offset: u64, depth: u8, budget: &mut usize) -> Option<Vec<Entry>> {
    let u16of = |b: &[u8]| if le { u16::from_le_bytes([b[0], b[1]]) } else { u16::from_be_bytes([b[0], b[1]]) };
    let u32of = |b: &[u8]| {
        let a = [b[0], b[1], b[2], b[3]];
        if le { u32::from_le_bytes(a) } else { u32::from_be_bytes(a) }
    };
    let count = usize::from(u16of(&get(offset, 2)?));
    if count > 512 {
        return None;
    }
    let table = get(offset + 2, count * 12)?;
    let mut entries = Vec::new();
    for raw in table.chunks_exact(12) {
        let (tag, kind, n) = (u16of(raw), u16of(&raw[2..]), u32of(&raw[4..]));
        if kind == 0 || usize::from(kind) >= TYPE_SIZE.len() {
            continue;
        }
        let is_dir = matches!(tag, TAG_EXIF | TAG_GPS | TAG_INTEROP);
        if is_dir {
            if (kind == 4 || kind == 13) && n == 1 && depth < 2 {
                if let Some(child) = read_dir(get, le, u64::from(u32of(&raw[8..])), depth + 1, budget) {
                    entries.push(Entry { tag, kind: 4, count: 1, data: Vec::new(), child: Some(child), verbatim: None });
                }
            }
            continue;
        }
        let size = TYPE_SIZE[usize::from(kind)].checked_mul(n as usize)?;
        if size > *budget {
            return None;
        }
        *budget -= size;
        let mut data = if size <= 4 { raw[8..8 + size].to_vec() } else { get(u64::from(u32of(&raw[8..])), size)? };
        let unit = TYPE_UNIT[usize::from(kind)];
        if !le && unit > 1 {
            for element in data.chunks_exact_mut(unit) {
                element.reverse();
            }
        }
        // UserComment: text in the directory's byte order after an 8-byte character code.
        if !le && tag == 0x9286 && kind == 7 && data.starts_with(b"UNICODE\0") {
            for pair in data[8..].chunks_exact_mut(2) {
                pair.reverse();
            }
        }
        entries.push(Entry { tag, kind, count: n, data, child: None, verbatim: None });
    }
    Some(entries)
}

/// Serializes a directory that will sit at absolute position `base`.
fn write_dir(entries: &mut [Entry], base: u32) -> Option<Vec<u8>> {
    entries.sort_by_key(|e| e.tag);
    let head = 2 + 12 * entries.len() + 4;
    let mut out = vec![0u8; head];
    out[..2].copy_from_slice(&u16::try_from(entries.len()).ok()?.to_le_bytes());
    let mut children = Vec::new();
    for (i, e) in entries.iter().enumerate() {
        let at = 2 + 12 * i;
        if let Some(raw) = e.verbatim {
            out[at..at + 12].copy_from_slice(&raw);
            continue;
        }
        out[at..at + 2].copy_from_slice(&e.tag.to_le_bytes());
        out[at + 2..at + 4].copy_from_slice(&e.kind.to_le_bytes());
        out[at + 4..at + 8].copy_from_slice(&e.count.to_le_bytes());
        if e.child.is_some() {
            children.push(i);
        } else if e.data.len() <= 4 {
            out[at + 8..at + 8 + e.data.len()].copy_from_slice(&e.data);
        } else {
            if out.len() % 2 == 1 {
                out.push(0);
            }
            let position = base.checked_add(u32::try_from(out.len()).ok()?)?;
            out[at + 8..at + 12].copy_from_slice(&position.to_le_bytes());
            out.extend_from_slice(&e.data);
        }
    }
    for i in children {
        if out.len() % 2 == 1 {
            out.push(0);
        }
        let position = base.checked_add(u32::try_from(out.len()).ok()?)?;
        let at = 2 + 12 * i;
        out[at + 8..at + 12].copy_from_slice(&position.to_le_bytes());
        let bytes = write_dir(entries[i].child.as_mut()?, position)?;
        out.extend_from_slice(&bytes);
    }
    Some(out)
}

/// Keeps the entries that have a place in both a TIFF primary directory and a JPEG XR container,
/// in the exact form JPEG XR readers expect: terminated text, single 16-bit numbers.
fn portable(entries: Vec<Entry>) -> Vec<Entry> {
    let mut kept: Vec<Entry> = Vec::new();
    for mut e in entries {
        let fits = match e.tag {
            TAG_EXIF | TAG_GPS => e.child.is_some(),
            t if DESCRIPTIVE_NUMBER.contains(&t) => e.kind == 3 && e.count == 1,
            t if DESCRIPTIVE_TEXT.contains(&t) => e.kind == 2 && !e.data.is_empty(),
            _ => false,
        };
        if !fits || kept.iter().any(|k| k.tag == e.tag) {
            continue;
        }
        if e.kind == 2 {
            if e.data.last() != Some(&0) {
                e.data.push(0);
            }
            e.count = e.data.len() as u32;
        }
        kept.push(e);
    }
    kept
}

/// Reads XMP, the IPTC record and the EXIF directories of a JPEG XR container.
pub fn jxr(size: u64, read: ReadAt) -> Result<Raw, String> {
    let mut raw = Raw::default();
    let head = read(0, 8).ok_or("JPEG XR: truncated metadata")?;
    let offset = le32(&head[4..]);
    if offset < 8 || offset >= size {
        return Ok(raw);
    }
    let mut budget = MAX_BLOCK;
    let entries = read_dir(read, true, offset, 0, &mut budget).ok_or("JPEG XR: metadata cannot be read")?;
    let mut tiff = Vec::new();
    for mut e in entries {
        match e.tag {
            TAG_XMP => raw.xmp = std::mem::take(&mut e.data),
            TAG_IPTC => raw.iim = std::mem::take(&mut e.data),
            _ => tiff.push(e),
        }
    }
    let mut tiff = portable(tiff);
    if !tiff.is_empty() {
        let body = write_dir(&mut tiff, 8).ok_or("JPEG XR: metadata cannot be read")?;
        raw.exif = b"II*\0\x08\0\0\0".to_vec();
        raw.exif.extend_from_slice(&body);
    }
    Ok(raw)
}

/// Adds the metadata to a JPEG XR image by appending a new directory that
/// repeats the encoder's entries and points to the appended blocks.
pub fn embed_jxr(mut src: Vec<u8>, meta: &Meta) -> Option<Vec<u8>> {
    if src.len() < 16 || &src[..3] != b"II\xbc" || src[3] > 1 {
        return None;
    }
    let offset = le32(&src[4..]) as usize;
    if offset < 8 || offset > src.len() - 6 {
        return None;
    }
    let count = usize::from(u16::from_le_bytes([src[offset], src[offset + 1]]));
    let end = offset + 2 + 12 * count;
    if count == 0 || count > 512 || end + 4 > src.len() || le32(&src[end..]) != 0 {
        return None;
    }
    let mut entries: Vec<Entry> = src[offset + 2..end]
        .chunks_exact(12)
        .map(|raw| Entry {
            tag: u16::from_le_bytes([raw[0], raw[1]]),
            kind: 0,
            count: 0,
            data: Vec::new(),
            child: None,
            verbatim: raw.try_into().ok(),
        })
        .collect();
    let mut added = Vec::new();
    // A block that cannot be read as TIFF directories has nothing this container can hold.
    if meta.exif.len() >= 8 && (meta.exif.starts_with(b"II") || meta.exif.starts_with(b"MM")) {
        let le = meta.exif.starts_with(b"II");
        let first = if le { le32(&meta.exif[4..]) } else { be32(&meta.exif[4..]) };
        let blob = &meta.exif;
        let mut get = |at: u64, len: usize| -> Option<Vec<u8>> {
            let at = usize::try_from(at).ok()?;
            blob.get(at..at.checked_add(len)?).map(<[u8]>::to_vec)
        };
        let mut budget = MAX_BLOCK;
        if let Some(directory) = read_dir(&mut get, le, first, 0, &mut budget) {
            added = portable(directory);
        }
    }
    if !meta.xmp.is_empty() {
        added.push(Entry { tag: TAG_XMP, kind: 1, count: u32::try_from(meta.xmp.len()).ok()?, data: meta.xmp.clone(), child: None, verbatim: None });
    }
    if added.is_empty() {
        return Some(src);
    }
    // The encoder writes none of these; an image that has them is not one of ours.
    if added.iter().any(|a| entries.iter().any(|e| e.tag == a.tag)) {
        return None;
    }
    entries.append(&mut added);
    if src.len() % 2 == 1 {
        src.push(0);
    }
    let position = u32::try_from(src.len()).ok()?;
    let directory = write_dir(&mut entries, position)?;
    src.extend_from_slice(&directory);
    src[4..8].copy_from_slice(&position.to_le_bytes());
    Some(src)
}
