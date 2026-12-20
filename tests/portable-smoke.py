import argparse
import concurrent.futures
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

from PIL import Image

FORMATS = ('avif', 'webp', 'jp2', 'jxr')


def checked_pixels(path, reference):
    with Image.open(path) as image:
        converted = image.convert('RGBA')
    assert converted.size == reference.size, path
    assert converted.getchannel('A').tobytes() == reference.getchannel('A').tobytes(), path
    errors, samples = [0, 0], [0, 0]
    for first, second in zip(reference.getdata(), converted.getdata()):
        alpha = first[3]
        if alpha:
            group = int(alpha >= 128)
            errors[group] += sum(abs(x-y) for x, y in zip(first[:3], second[:3])) * alpha
            samples[group] += 3
    for err, count in zip(errors, samples):
        assert count and err / (count * 255) <= 8, path


XMP = (b'<?xpacket begin="\xef\xbb\xbf" id="W5M0MpCehiHzreSzNTczkc9d"?><x:xmpmeta xmlns:x="adobe:ns:meta/">'
       b'<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description rdf:about="" '
       b'xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:tiff="http://ns.adobe.com/tiff/1.0/" tiff:Orientation="1">'
       b'<dc:rights><rdf:Alt><rdf:li xml:lang="x-default">CTK rights marker</rdf:li></rdf:Alt></dc:rights>'
       b'</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end="w"?>')
EXIF_TEXT = (b'CTK Works\0', b'CTK Model 7\0', b'Taro Yamada\0', b'(c) CTK\0', b'2026:11:03 10:15:30\0')
GPS = (35, 1, 39, 1, 3096, 100)

def exif_block(e, orientation=1):
    def table(entries, base):
        entries = sorted(entries)
        size = 2 + 12*len(entries) + 4
        out, extra = struct.pack(e+'H', len(entries)), b''
        for tag, kind, count, data in entries:
            if len(data) > 4:
                field = struct.pack(e+'I', base + size + len(extra))
                extra += data + b'\0'*(len(data) % 2)
            else:
                field = data.ljust(4, b'\0')
            out += struct.pack(e+'HHI', tag, kind, count) + field
        return out + struct.pack(e+'I', 0) + extra
    text = lambda tag, value: (tag, 2, len(value), value)
    short = lambda tag, value: (tag, 3, 1, struct.pack(e+'H', value))
    link = lambda tag, offset: (tag, 4, 1, struct.pack(e+'I', offset))
    first = [text(0x010f, EXIF_TEXT[0]), text(0x0110, EXIF_TEXT[1]), short(0x0112, orientation),
             text(0x013b, EXIF_TEXT[2]), text(0x8298, EXIF_TEXT[3])]
    photo_at = 8 + len(table(first + [link(0x8769, 0), link(0x8825, 0)], 8))
    photo = table([text(0x9003, EXIF_TEXT[4]), short(0xa001, 1)], photo_at)
    place_at = photo_at + len(photo)
    place = table([text(1, b'N\0'), (2, 5, 3, struct.pack(e+'6I', *GPS))], place_at)
    head = (b'II' if e == '<' else b'MM') + struct.pack(e+'HI', 42, 8)
    return head + table(first + [link(0x8769, photo_at), link(0x8825, place_at)], 8) + photo + place

def jpeg_segments(jpeg, *segments):
    return jpeg[:2] + b''.join(b'\xff' + bytes([marker]) + struct.pack('>H', len(body)+2) + body
                               for marker, body in segments) + jpeg[2:]

def carried(data, exif=None):
    """True when the XMP packet and the EXIF values are stored in an image."""
    if XMP not in data:
        return False
    if exif is not None:
        return exif in data
    return all(value in data for value in EXIF_TEXT) and any(struct.pack(e+'6I', *GPS) in data for e in '<>')


def windows_tmp():
    result = subprocess.check_output([
        'powershell.exe', '-NoProfile', '-NonInteractive', '-Command',
        '[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false); [IO.Path]::GetTempPath()',
    ], timeout=10).decode('utf-8').strip()
    return Path(subprocess.check_output(['wslpath', '-u', result], timeout=5, text=True).strip())


def suite(binary, root):
    run_path = root / binary.name
    shutil.copy2(binary, run_path)

    def invoke(*args):
        return subprocess.run([str(run_path), *map(str, args)], cwd=root, capture_output=True, timeout=30)

    def success(*args):
        result = invoke(*args)
        assert result.returncode == 0, (args, result.returncode, result.stderr)
        return result.stdout

    assert success('--version').strip() == b'ctkimg 1.0.1'
    assert success('--formats').splitlines() == [b'read: jpeg png webp avif jp2 jxr', b'write: webp avif jp2 jxr png']
    source = '原本 変換テスト.png'
    reference = Image.new('RGBA', (49, 37))
    reference.putdata([(20+3*x, 25+4*y, 40+2*x+2*y, (3*x+5*y)%256)
                       for y in range(37) for x in range(49)])
    reference.save(root / source)
    before = (root / source).read_bytes()
    reference.convert('RGB').save(root / 'test.jpg', quality=94)
    for fmt in FORMATS:
        success('--quality', '97', source, 'source.'+fmt)
        success('test.jpg', 'jpeg.'+fmt)
        for dst in FORMATS:
            name = f'再変換 {fmt}-{dst}'
            success('--quality', '97', 'source.'+fmt, f'{name}.{dst}')
            success(f'{name}.{dst}', f'{name}.png')
            checked_pixels(root / f'{name}.png', reference)
    print('PASS: 16 format pairs, RGB and alpha; JPEG to all four; Unicode/space paths')

    reference.convert('RGB').save(root / 'meta-plain.jpg', quality=92)
    plain = (root / 'meta-plain.jpg').read_bytes()
    for order, e in (('little', '<'), ('big', '>')):
        (root / f'meta-{order}.jpg').write_bytes(jpeg_segments(
            plain, (0xe1, b'Exif\0\0' + exif_block(e)), (0xe1, b'http://ns.adobe.com/xap/1.0/\0' + XMP)))
        for fmt in (*FORMATS, 'png'):
            success(f'meta-{order}.jpg', f'meta-{order}.{fmt}')
            success('meta-plain.jpg', f'meta-none-{order}.{fmt}')
            assert carried((root / f'meta-{order}.{fmt}').read_bytes(), None if fmt == 'jxr' else exif_block(e)), (order, fmt)
            assert XMP not in (root / f'meta-none-{order}.{fmt}').read_bytes(), fmt
            for dst in (*FORMATS, 'png'):
                success(f'meta-{order}.{fmt}', f'meta-{order}-{fmt}.{dst}')
                assert carried((root / f'meta-{order}-{fmt}.{dst}').read_bytes()), (order, fmt, dst)
    print('PASS: EXIF and XMP carried from JPEG to 5 formats and across 25 format pairs, both byte orders')

    existing = root / 'existing.webp'
    existing.write_bytes(b'preserve existing output')
    ret = invoke(source, existing.name)
    assert ret.returncode != 0 and b'overwrite' in ret.stderr and existing.read_bytes() == b'preserve existing output'
    ret = invoke('does-not-exist.png', 'no-output.avif')
    assert ret.returncode != 0 and not (root / 'no-output.avif').exists()
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        results = list(pool.map(lambda _: invoke(source, 'race.webp'), range(2)))
    assert sum(result.returncode == 0 for result in results) == 1, [p.stderr for p in results]
    success('race.webp', 'race.png')
    checked_pixels(root / 'race.png', reference)
    assert (root / source).read_bytes() == before
    assert not list(root.glob('.ctkimg-*.tmp'))
    print('PASS: original and existing output kept; one concurrent writer wins; temporary files cleaned')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('binary', type=Path)
    parser.add_argument('--windows-wsl', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='ctkimg-port-test-', dir=windows_tmp() if args.windows_wsl else None) as folder:
        suite(args.binary.resolve(strict=True), Path(folder))


if __name__ == '__main__':
    main()
