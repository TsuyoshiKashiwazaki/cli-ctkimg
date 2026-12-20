import concurrent.futures
import hashlib
import os
from pathlib import Path
import shutil
import signal
import time
import struct
import subprocess
import sys
import tempfile
import zlib
from PIL import Image

exe = str(Path(sys.argv[1]).resolve())
formats = ('avif', 'webp', 'jp2', 'jxr')

def run(*args, good=True):
    p = subprocess.run([exe, *map(str, args)], env={'PATH': '/nonexistent'}, capture_output=True, timeout=100)
    assert (p.returncode == 0) == good, (args, p.returncode, p.stderr.decode(errors='replace'))
    return p

def pixels(path):
    with Image.open(path) as im:
        im.load()
        return im.convert('RGBA')

def image_close(a, b, max_mean=8):
    assert a.size == b.size
    assert a.getchannel('A').tobytes() == b.getchannel('A').tobytes(), 'alpha mismatch'
    weighted = [0, 0]
    samples = [0, 0]
    for x, y in zip(a.getdata(), b.getdata()):
        if x[3] == 0:
            continue
        group = int(x[3] >= 128)
        weighted[group] += sum(abs(p-q) for p, q in zip(x[:3], y[:3])) * x[3]
        samples[group] += 3
    for total, count in zip(weighted, samples):
        if count:
            error = total / (count * 255)
            assert error <= max_mean, (error, max_mean)


def must_fail(check, *args):
    try:
        check(*args)
    except AssertionError:
        return
    raise AssertionError(f'{check.__name__} accepted a failing control')


def check_low_alpha_color():
    reference = Image.new('RGBA', (2, 1))
    reference.putdata([(80, 155, 70, 96), (80, 155, 70, 255)])
    changed = reference.copy()
    changed.putpixel((0, 0), (255, 0, 255, 96))
    must_fail(image_close, reference, changed)
    image_close(reference, reference)
    image_close(Image.new('RGBA', (1, 1), (64, 15, 27, 0)), Image.new('RGBA', (1, 1)))
    print('PASS: low alpha RGB comparison detects color errors and permits all-transparent pixels')


def chunk(tag, data):
    return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data))

def digest(path):
    return hashlib.sha256(path.read_bytes()).digest()

def check_input_metadata(d, png):
    source = png.read_bytes()
    srgb = (31270,32900,64000,33000,30000,60000,15000,6000)
    p3 = (31270,32900,68000,32000,26500,69000,15000,6000)
    def tagged(name, *parts):
        path = d/(name+'.png')
        path.write_bytes(source[:33]+b''.join(chunk(t, data) for t,data in parts)+source[33:])
        return path
    gamma = (b'gAMA',struct.pack('>I',45455))
    control = tagged('srgb-primaries',(b'cHRM',struct.pack('>8I',*srgb)),gamma)
    run(control,d/'srgb-copy.png')
    assert pixels(d/'srgb-copy.png').tobytes()==pixels(png).tobytes()
    wide = tagged('p3',(b'cHRM',struct.pack('>8I',*p3)),gamma)
    mdcv = tagged('mastering',(b'mDCV',struct.pack('>8H2I',34000,16000,13250,34500,7500,3000,15635,16450,10000000,50)))
    clli = tagged('light',(b'cLLI',struct.pack('>2I',10000000,4000000)))
    mpo = d/'photos.jpg'
    Image.new('RGB',(16,16),'red').save(mpo,format='MPO',save_all=True,append_images=[Image.new('RGB',(16,16),'blue')])
    with Image.open(mpo) as im: assert im.n_frames==2
    for path,reason in ((wide,b'chromaticities'),(mdcv,b'HDR'),(clli,b'HDR'),(mpo,b'MPO')):
        before = digest(path)
        for fmt in (*formats,'png'):
            out = d/('unsupported.'+fmt)
            response = run(path,out,good=False)
            assert reason in response.stderr and not out.exists(), (path,fmt,response.stderr)
        assert digest(path)==before
    print('PASS: sRGB PNG preserved; P3, mDCV, cLLI and two-picture MPO rejected without output')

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

def check_metadata(d):
    outputs = (*formats, 'png')
    Image.new('RGB', (64, 48)).save(d/'bare.jpg', quality=92)
    picture = Image.new('RGB', (64, 48))
    picture.putdata([((x*4) % 256, (y*5) % 256, (x+y) % 256) for y in range(48) for x in range(64)])
    picture.save(d/'plain.jpg', quality=92)
    plain = (d/'plain.jpg').read_bytes()
    app1 = lambda exif, xmp=XMP: ((0xe1, b'Exif\0\0'+exif), (0xe1, b'http://ns.adobe.com/xap/1.0/\0'+xmp))
    for order, e in (('little', '<'), ('big', '>')):
        exif = exif_block(e)
        src = d/f'meta-{order}.jpg'
        src.write_bytes(jpeg_segments(plain, *app1(exif)))
        for fmt in outputs:
            out, bare = d/f'meta-{order}.{fmt}', d/f'meta-none-{order}.{fmt}'
            run(src, out)
            run(d/'plain.jpg', bare)
            stored = out.read_bytes()
            assert carried(stored, None if fmt == 'jxr' else exif), (order, fmt)
            assert not carried(bare.read_bytes()) and XMP not in bare.read_bytes(), fmt
            run(out, d/'meta-a.png')
            run(bare, d/'meta-b.png')
            assert pixels(d/'meta-a.png').tobytes() == pixels(d/'meta-b.png').tobytes(), (order, fmt)
            for again in outputs:
                second = d/f'meta-{order}-{fmt}.{again}'
                run(out, second)
                assert carried(second.read_bytes()), (order, fmt, again)
                second.unlink()
            (d/'meta-a.png').unlink(); (d/'meta-b.png').unlink()
    print('PASS: EXIF and XMP carried from JPEG to 5 formats and across 25 format pairs, both byte orders; pixels unchanged')

    # Viewers rotate JPEG, PNG and WebP by the EXIF orientation: such inputs are refused.
    # AVIF and JP2 viewers ignore it, so the value is reset for the upright pixels.
    upright, turned = exif_block('<'), exif_block('<', 6)
    assert len(upright) == len(turned)
    png = (d/'meta-little.png').read_bytes()
    assert png.count(upright) == 1
    cases = {'png': png[:33] + chunk(b'eXIf', turned) + png[33:].replace(chunk(b'eXIf', upright), b''),
             'webp': (d/'meta-little.webp').read_bytes().replace(upright, turned)}
    for fmt, data in cases.items():
        src = d/f'turned.{fmt}'
        src.write_bytes(data)
        response = run(src, d/'turned-out.avif', good=False)
        assert b'Rotated EXIF orientation' in response.stderr and not (d/'turned-out.avif').exists(), (fmt, response.stderr)
    for fmt in ('avif', 'jp2'):
        src = d/f'turned.{fmt}'
        data = (d/f'meta-little.{fmt}').read_bytes()
        assert data.count(upright) == 1
        src.write_bytes(data.replace(upright, turned))
        out = d/f'turned-{fmt}.webp'
        run(src, out)
        assert carried(out.read_bytes(), upright) and turned not in out.read_bytes(), fmt
    src = d/'xmp-turned.jpg'
    src.write_bytes(jpeg_segments(plain, (0xe1, b'http://ns.adobe.com/xap/1.0/\0' + XMP.replace(b'Orientation="1"', b'Orientation="6"'))))
    run(src, d/'xmp-turned.webp')
    assert XMP in (d/'xmp-turned.webp').read_bytes()
    # Text without its terminator is completed, so that JPEG XR readers accept the image.
    (d/'open-text.jpg').write_bytes(jpeg_segments(plain, (0xe1, b'Exif\0\0' + upright.replace(EXIF_TEXT[0], b'CTK WorksX'))))
    run(d/'open-text.jpg', d/'open-text.jxr')
    assert b'CTK WorksX\0' in (d/'open-text.jxr').read_bytes()
    run(d/'open-text.jxr', d/'open-text.webp')
    assert b'CTK WorksX\0' in (d/'open-text.webp').read_bytes() and EXIF_TEXT[4] in (d/'open-text.webp').read_bytes()
    broken = d/'broken-exif.png'
    broken.write_bytes(png[:33] + chunk(b'eXIf', b'not a TIFF header') + png[33:].replace(chunk(b'eXIf', upright), b''))
    response = run(broken, d/'broken-exif.webp', good=False)
    assert b'Malformed EXIF' in response.stderr and not (d/'broken-exif.webp').exists()
    # JP2 viewers do not read the orientation, so an unreadable block is kept as it is.
    unreadable = b'XX' + upright[2:]
    (d/'unreadable-exif.jp2').write_bytes((d/'meta-little.jp2').read_bytes().replace(upright, unreadable))
    run(d/'unreadable-exif.jp2', d/'unreadable-exif.webp')
    assert unreadable in (d/'unreadable-exif.webp').read_bytes() and XMP in (d/'unreadable-exif.webp').read_bytes()
    run(d/'unreadable-exif.jp2', d/'unreadable-exif.jxr')
    run(d/'unreadable-exif.jxr', d/'unreadable-exif.png')
    assert XMP in (d/'unreadable-exif.png').read_bytes()
    odd = b'<?xpacket begin=""?>not an RDF packet<?xpacket end="w"?>'
    (d/'odd-xmp.jpg').write_bytes(jpeg_segments(plain, (0xe1, b'http://ns.adobe.com/xap/1.0/\0' + odd)))
    for fmt in outputs:
        run(d/'odd-xmp.jpg', d/f'odd-xmp.{fmt}')
        assert odd in (d/f'odd-xmp.{fmt}').read_bytes(), fmt
    print('PASS: rotated PNG and WebP refused; AVIF, JP2 and XMP orientation reset; malformed EXIF refused without output')

    # IPTC records and PNG text have no place in the output formats; they are stored as XMP.
    dataset = lambda record, number, value: b'\x1c' + bytes([record, number]) + struct.pack('>H', len(value)) + value
    title, city = '祭りの写真'.encode(), '新潟市'.encode()
    iim = (dataset(1, 90, b'\x1b%G') + dataset(2, 5, title) + dataset(2, 80, b'IIM Creator') + dataset(2, 90, city) + dataset(2, 116, b'IIM rights') +
           dataset(2, 4, b'Feature') + dataset(2, 12, b'IPTC:15000000:Sport') + dataset(2, 20, b'Extra category') + dataset(2, 65, b'CTK Program'))
    resource = b'Photoshop 3.0\0' + b'8BIM\x04\x04\0\0' + struct.pack('>I', len(iim)) + iim + b'\0'*(len(iim) % 2)
    (d/'iim.jpg').write_bytes(jpeg_segments(plain, (0xed, resource)))
    (d/'iim-xmp.jpg').write_bytes(jpeg_segments(plain, app1(b'')[1], (0xed, resource)))
    for fmt in outputs:
        run(d/'iim.jpg', d/f'iim.{fmt}')
        stored = (d/f'iim.{fmt}').read_bytes()
        for value in (b'<dc:title>', title, b'IIM Creator', b'<photoshop:City>' + city, b'IIM rights', b'<Iptc4xmpCore:IntellectualGenre>Feature',
                      b'<rdf:li>15000000</rdf:li>', b'<rdf:li>Extra category</rdf:li>', b'<xmp:CreatorTool>CTK Program'):
            assert value in stored, (fmt, value)
        run(d/'iim-xmp.jpg', d/f'iim-xmp.{fmt}')
        stored = (d/f'iim-xmp.{fmt}').read_bytes()
        assert b'CTK rights marker' in stored and title in stored and b'IIM rights' not in stored, fmt
    source = (d/'meta-none-little.png').read_bytes()
    text = (chunk(b'tEXt', b'Author\0CTK Author') + chunk(b'iTXt', b'Title\0\0\0\0\0' + title) +
            chunk(b'zTXt', b'Copyright\0\0' + zlib.compress(b'CTK text rights')) +
            chunk(b'tEXt', b'Software\0CTK Paint') + chunk(b'tEXt', b'Creation Time\x002026-11-03 10:15:30'))
    (d/'text.png').write_bytes(source[:33] + text + source[33:])
    for fmt in outputs:
        run(d/'text.png', d/f'text-out.{fmt}')
        stored = (d/f'text-out.{fmt}').read_bytes()
        for value in (b'<dc:creator>', b'CTK Author', title, b'CTK text rights', b'<xmp:CreatorTool>CTK Paint', b'<xmp:CreateDate>2026-11-03T10:15:30'):
            assert value in stored, (fmt, value)
    print('PASS: IPTC records and PNG text stored as XMP in 5 formats; existing XMP values kept')

def check_interrupt(d):
    src = d/'interrupt.png'
    Image.new('RGB',(1536,1024),(127,64,31)).save(src)
    before = digest(src)
    for sig,group in ((signal.SIGINT,True),(signal.SIGTERM,False)):
        out = d/'interrupted.avif'
        with subprocess.Popen([exe,str(src),str(out)],start_new_session=True,stderr=subprocess.PIPE) as p:
            try:
                deadline = time.monotonic()+5
                while not list(d.glob('.ctkimg-*.tmp')):
                    assert p.poll() is None and time.monotonic()<deadline, 'conversion not observed'
                    time.sleep(0.001)
                if group: os.killpg(p.pid,sig)
                else: p.send_signal(sig)
                assert p.wait(timeout=5)!=0, 'interruption ignored'
            finally:
                if p.poll() is None: p.kill()
        assert not out.exists() and not list(d.glob('.ctkimg-*.tmp')) and digest(src)==before
    print('PASS: Ctrl+C and parent termination preserve input and clean temporary output')

def jpeg_exif(endian, color=None, index=None, orientation=1):
    def entry(tag, kind, count, value):
        return struct.pack(endian+'HHI', tag, kind, count) + value.ljust(4, b'\0')

    def ifd(entries):
        return struct.pack(endian+'H', len(entries)) + b''.join(entries) + b'\0'*4

    def short(tag, value):
        return entry(tag, 3, 1, struct.pack(endian+'H', value))

    def link(tag, offset):
        return entry(tag, 4, 1, struct.pack(endian+'I', offset))

    header = b'Exif\0\0' + (b'II' if endian == '<' else b'MM') + struct.pack(endian+'HI', 42, 8)
    first = [short(0x0112, orientation)]
    if color is None and index is None:
        return header + ifd(first)
    exif_start = 8 + len(ifd(first)) + 12
    first.append(link(0x8769, exif_start))
    exif = [short(0xa001, color)] if color is not None else []
    interop = b''
    if index is not None:
        exif.append(link(0xa005, exif_start + len(ifd(exif)) + 12))
        interop = ifd([entry(1, 2, 4, index+b'\0')])
    return header + ifd(first) + ifd(exif) + interop


def check_jpeg_metadata(d):
    color_reason = b'JPEG EXIF color space is not sRGB'
    cases = ((None, None, 1, None), (1, None, 1, None), (None, b'R98', 1, None),
             (1, b'R98', 1, None), (65535, b'R03', 1, color_reason),
             (None, b'R03', 1, color_reason), (2, None, 1, color_reason),
             (1, b'R03', 1, color_reason), (65535, None, 1, color_reason),
             (1, None, 6, b'Rotated JPEG EXIF'))
    sample = Image.new('RGB', (16, 16), (80, 155, 70))
    for order, endian in enumerate(('<', '>')):
        for case, (color, index, orientation, reason) in enumerate(cases):
            src = d/f'exif-{order}-{case}.jpg'
            sample.save(src, quality=100, exif=jpeg_exif(endian, color, index, orientation))
            with Image.open(src) as im:
                tags = im.getexif()
                assert tags.get(0x0112) == orientation
                exif = tags.get_ifd(0x8769) if 0x8769 in tags else {}
                assert exif.get(0xa001) == color
                if index is not None:
                    assert tags.get_ifd(0xa005).get(1) == index.decode('ascii')
            before = digest(src)
            if reason is not None:
                for fmt in (*formats, 'png'):
                    out = d/f'exif-rejected.{fmt}'
                    result = run(src, out, good=False)
                    assert result.returncode > 0 and reason in result.stderr, result.stderr
                    assert not out.exists(), (src, fmt)
            else:
                out = d/f'exif-{order}-{case}.png'
                run(src, out)
                image_close(pixels(src), pixels(out), 1)
            assert digest(src) == before
    print('PASS: JPEG EXIF color and orientation, both byte orders; rejected inputs preserved')


def suite(d):
    check_low_alpha_color()
    check_jpeg_metadata(d)
    if len(sys.argv) > 2:
        test = Path(sys.argv[2]).resolve(strict=True)
        subprocess.run([test, d/'close-test.jp2'], check=True, timeout=10)
    image = Image.new('RGBA', (49, 37))
    image.putdata([((x*4+y)%240, (y*6)%225, (x*2+y*2)%220, (x*3+y*5)%256) for y in range(37) for x in range(49)])
    png = d/'sample with spaces.png'
    image.save(png)
    orig = digest(png)
    check_input_metadata(d, png)
    check_metadata(d)
    check_interrupt(d)
    files = {fmt: d/f'first.{fmt}' for fmt in formats}
    for fmt, path in files.items():
        run('--quality', 97, png, path)
        back = d/f'back-{fmt}.png'
        run(path, back)
        image_close(image, pixels(back))
    for a, first in files.items():
        for b in formats:
            out = d/f'{a}-to-{b}.{b}'
            run(first, out, '--quality', 97)
            back = d/f'back-{a}-{b}.png'
            run(out, back)
            image_close(image, pixels(back), 12)
    print('PASS: 4 encoders and decoders, 16 format pairs, alpha and RGB checks')
    jpeg = d/'original.jpg'
    image.convert('RGB').save(jpeg, quality=95)
    for fmt in formats:
        out = d/f'jpeg.{fmt}'
        run(jpeg, out)
        other = d/f'check-jpeg-{fmt}.png'
        run(out, other)
        assert pixels(other).size == image.size and pixels(other).getchannel('A').getextrema()==(255,255)
    print('PASS: JPEG to all 4 formats')
    for fmt in ('webp','jp2'):
        image_close(image, pixels(files[fmt]))
    if shutil.which('ffmpeg'):
        raster = d/'ffmpeg-avif.png'
        subprocess.run(['ffmpeg','-nostdin','-v','error','-threads','1','-i',str(files['avif']),'-frames:v','1',str(raster)],check=True,timeout=15)
        assert pixels(raster).size == image.size
    if shutil.which('JxrDecApp'):
        raster = d/'external.tif'
        subprocess.run(['JxrDecApp','-i',str(files['jxr']),'-o',str(raster)], capture_output=True,check=True,timeout=15)
        assert pixels(raster).size == image.size
    print('PASS: external readers:', ', '.join(['Pillow (WebP, JP2)']+[x for x in ('ffmpeg','JxrDecApp') if shutil.which(x)]))
    if shutil.which('JxrEncApp'):
        for name, header, sample, code in [('gray8', b'P5\n12 9\n255\n', b'\x25', '2'), ('gray16', b'P5\n12 9\n65535\n', b'\x10\x00', '3')]:
            src=d/(name+'.pnm'); src.write_bytes(header+sample*108)
            jxr=d/(name+'.jxr'); out=d/(name+'.png')
            subprocess.run(['JxrEncApp','-i',str(src),'-o',str(jxr),'-c',code,'-q','1.0'],capture_output=True,check=True,timeout=15)
            run(jxr,out,good=(code=='2'))
            if code=='2': assert pixels(out).getpixel((0,0))==(37,37,37,255)
            else: assert not out.exists()
        print('PASS: independently generated JPEG XR grayscale; 16-bit rejected without output')
    target=d/'untouched.webp'
    target.write_bytes(b'keep-me')
    run(png,target,good=False)
    assert target.read_bytes()==b'keep-me'
    link=d/'link.avif'; link.symlink_to(png)
    run(png,link,good=False); assert link.is_symlink() and digest(png)==orig
    for fmt, path in files.items():
        cut=d/f'{fmt}-cut'; cut.write_bytes(path.read_bytes()[:14]); out=d/f'{fmt}-bad.png'
        run(cut,out,good=False); assert not out.exists()
    bad = d/'unknown'; bad.write_bytes(b'not an image'); out=d/'unknown.webp'
    run(bad,out,good=False); assert not out.exists()
    huge = d/'huge.png'; p=png.read_bytes(); huge.write_bytes(p[:8]+chunk(b'IHDR',struct.pack('>II',32769,1)+p[24:29])+p[33:])
    run(huge,out,good=False); assert not out.exists()
    animated=d/'animated.webp'; image.save(animated,save_all=True,append_images=[image.transpose(Image.Transpose.FLIP_LEFT_RIGHT)],duration=35,loop=0)
    run(animated,out,good=False); assert not out.exists()
    deep=d/'16.png'; Image.new('I;16',(4,4)).save(deep)
    run(deep,out,good=False); assert not out.exists()
    fifo=d/'fifo'; os.mkfifo(fifo); run(fifo,out,good=False); assert not out.exists()
    for q in ('0','101','NaN'):
        run('--quality',q,png,out,good=False); assert not out.exists()
    odd = d/'not-an-extension'; odd.write_bytes(png.read_bytes()); run(odd,d/'detected.WEBP')
    raced=d/'race.webp'
    def launch(_):
        return subprocess.run([exe, str(png), str(raced)], capture_output=True, timeout=15).returncode
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        assert sorted(pool.map(launch, range(2))) == [0,1]
    assert pixels(raced).size == image.size and not list(d.glob('.ctkimg-*.tmp'))
    assert digest(png)==orig
    if shutil.which('php'):
        script='$p=proc_open(array_slice($argv,1),[0=>["file","/dev/null","r"],1=>STDOUT,2=>STDERR],$pipes);exit(is_resource($p)?proc_close($p):1);'
        via=d/'via-php.avif'
        subprocess.run(['php','-r',script,'--',exe,str(png),str(via)],check=True,timeout=30)
        run(via,d/'from-php.png'); assert pixels(d/'from-php.png').size==image.size
        print('PASS: PHP proc_open argument-array execution')
    print('PASS: source preservation, existing output, symlink, concurrent writes, unsupported/damaged images, dimension and argument limits')

if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='ctkimg-test-') as tmp:
        suite(Path(tmp))
