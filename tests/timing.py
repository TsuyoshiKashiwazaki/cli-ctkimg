"""One-image smoke timing, not a comparative codec benchmark."""
import hashlib
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile
import time
from PIL import Image

exe = Path(sys.argv[1]).resolve()
w, h = 1280, 720
with tempfile.TemporaryDirectory(prefix='ctkimg-timing-') as tmp:
    root = Path(tmp)
    data = bytearray(w * h * 3)
    for y in range(h):
        for x in range(w):
            v = (x ^ (y * 31)) & 15
            at = (y * w + x) * 3
            data[at:at + 3] = bytes(((x // 6 + v) % 256, (y // 3 + v) % 256, ((x + y) // 9 + v) % 256))
    src = root/'sample.png'
    Image.frombytes('RGB', (w, h), bytes(data)).save(src)
    print(f'input: synthetic RGB {w}x{h}; quality 80; binary sha256 {hashlib.sha256(exe.read_bytes()).hexdigest()}')
    for fmt in ('webp', 'avif', 'jp2', 'jxr'):
        times = []
        for i in range(3):
            dest = root/f'{i}.{fmt}'
            start = time.monotonic()
            subprocess.run([exe, '--quality', '80', src, dest], check=True, timeout=100)
            times.append(time.monotonic() - start)
        print(f'{fmt}: median {statistics.median(times):.3f}s, {dest.stat().st_size} bytes')
