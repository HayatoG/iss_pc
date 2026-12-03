# SPDX-License-Identifier: GPL-2.0-or-later
"""Route checkpoint pictures: the runtime dumps a frame every TLG_PAD_CHECKPOINT_MS of the route
(raw 32-bit pixels, vk_presenter.cpp DumpRaw); here they become PNGs, a contact sheet, and a
difference score against the route's reference pictures, which tells a run that followed the
route from one that strayed (stuck on a wall, fell, another time of day).

Needs Pillow (pip install pillow); without it the checks are skipped, the benchmark still runs.
"""
import re
import shutil
from pathlib import Path

try:
    from PIL import Image, ImageChops, ImageStat
except ImportError:  # optional
    Image = None

RAW = re.compile(r'(.+)_(\d+)_(\d+)x(\d+)\.raw$')
# Mean absolute difference (0-255) of the small greyscale pictures above which a checkpoint does
# not show the same place. Camera paths repeat to within ~2 (city_flythrough, 2026-11-29); input
# routes stray (20-50), so their limit is looser.
DEVIATION = 8.0
DEVIATION_ROUTE = 40.0


def convert(folder, kind='present'):
    """Raw dumps -> checkpoint-NN.png (the presented image; the guest buffer if none)."""
    folder = Path(folder)
    if Image is None or not folder.is_dir():
        return []
    raws = {}
    for f in folder.glob('*.raw'):
        if m := RAW.match(f.name):
            raws.setdefault(m.group(1), []).append((int(m.group(2)), f, int(m.group(3)), int(m.group(4))))
    if not raws:
        return []
    name = next((k for k in raws if kind in k), sorted(raws)[0])
    out = []
    for n, (_, f, w, h) in enumerate(sorted(raws[name])):
        data = f.read_bytes()
        if len(data) < w * h * 4:
            continue
        img = Image.frombuffer('RGBA', (w, h), data[:w * h * 4], 'raw', 'BGRA', 0, 1).convert('RGB')
        png = folder / f'checkpoint-{n:02d}.png'
        img.save(png)
        out.append(png.name)
    for f in folder.glob('*.raw'):
        f.unlink()
    sheet(folder, out)
    return out


def collect_png(source, folder, since=0.0):
    """Renderer v2: the game-only screenshots the route's checkpoints requested (TLG_FRAME_DUMP_TRIGGER) are PNGs named
    *_game_*.png in the user folder's gpu-N folder (where the bench harness finds them too), or in <user>/screenshots; the
    ones written after `since` (time.time()) become checkpoint-NN.png in `folder`, oldest first."""
    source, folder = Path(source), Path(folder)
    if Image is None or not source.is_dir():
        return []
    found = [*source.glob('gpu-*/*_game_*.png'), *source.glob('gpu-*/screenshots/*_game_*.png'), *source.glob('screenshots/*.png')]
    pngs = sorted((f for f in found if f.stat().st_mtime >= since), key=lambda f: (f.stat().st_mtime, f.name))
    folder.mkdir(parents=True, exist_ok=True)
    out = []
    for n, f in enumerate(pngs):
        png = folder / f'checkpoint-{n:02d}.png'
        Image.open(f).convert('RGB').save(png)
        out.append(png.name)
    sheet(folder, out)
    return out


def sheet(folder, names, columns=4, width=320):
    if not names:
        return
    imgs = [Image.open(Path(folder) / n) for n in names]
    h = int(width * imgs[0].height / imgs[0].width)
    s = Image.new('RGB', (width * columns, h * ((len(imgs) + columns - 1) // columns)))
    for i, img in enumerate(imgs):
        s.paste(img.resize((width, h)), ((i % columns) * width, (i // columns) * h))
    s.save(Path(folder) / 'sheet.jpg', quality=85)


def _small(path):
    return Image.open(path).convert('L').resize((96, 54))


def compare(reference, folder):
    """Per checkpoint score (0 = identical), against the reference folder's pictures."""
    if Image is None:
        return None
    reference, folder = Path(reference), Path(folder)
    scores = []
    for ref in sorted(reference.glob('checkpoint-*.png')):
        mine = folder / ref.name
        if not mine.exists():
            scores.append(None)
            continue
        diff = ImageChops.difference(_small(ref), _small(mine))
        scores.append(round(ImageStat.Stat(diff).mean[0], 1))
    return scores


def save_reference(folder, reference):
    reference = Path(reference)
    shutil.rmtree(reference, ignore_errors=True)
    reference.mkdir(parents=True)
    for f in Path(folder).glob('checkpoint-*.png'):
        shutil.copy(f, reference / f.name)
    if (Path(folder) / 'sheet.jpg').exists():
        shutil.copy(Path(folder) / 'sheet.jpg', reference / 'sheet.jpg')
