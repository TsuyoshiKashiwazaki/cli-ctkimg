import argparse
import concurrent.futures
from pathlib import Path
import shutil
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

    assert success('--version').strip() == b'ctkimg 1.0.0'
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
