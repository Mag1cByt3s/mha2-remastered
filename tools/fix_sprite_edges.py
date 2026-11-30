#!/usr/bin/env python3
"""Repair HD sprites whose opaque image borders were faded by the upscaler.

Up to v5.7.0, `tools/upscale_transformer.py --apply-sprites` and `tools/upscale_alpha_sprites.py
--non-tbl2` padded the alpha mask of 1-bit-transparency sprites with zeros before upscaling and
blurred it after cropping. Where the original sprite is opaque up to its image border, the last
~6 HD pixels (1.5 game pixels) of that border became 5-20 % transparent. Wherever such a sprite
is placed edge to edge with another layer (split outdoor rooms: `mskBg` over the clouds above
`objBgU`; foreground frame pieces `objVL`/`objVR`/`objOL`/...), whatever lies behind shows
through as a thin bright or dark line.

The repair needs no GPU and no re-upscale: on each border where the original 1x pixel is opaque,
the HD alpha of the outer DEPTH pixels is raised to the value just inside the faded band (what
edge padding produces). Alpha is only ever raised, RGB is untouched, unaffected files are not
rewritten. Originals of changed files go to --backup; the sprite index cache is invalidated.

Usage:  python3 tools/fix_sprite_edges.py [--dry-run] [--dat game_files/mha2.dat] [--hd hd_assets]
"""
import argparse
import os
import shutil
import struct
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from extract_assets import Mha2Archive  # noqa: E402
from upscale_alpha_sprites import composite_frame  # noqa: E402

DEPTH = 8  # HD pixels repaired per border; the measured fade is 6 deep (2 game px at 4x)


def iter_sprite_frames(arc):
    """Yield (rel_stem, rgba) for every transparent 1-bit-alpha (non-tbl2) IT3 frame."""
    for e in arc.entries:
        path = e["path"]
        if not path.endswith("._img"):
            continue
        low = path.lower()
        if "/fnt" in low or low.endswith("/objfont._img"):
            continue
        raw = arc.read_entry(e)
        if len(raw) < 0x50 or struct.unpack_from("<I", raw, 0)[0] != 1:
            continue
        pal_off, pal_cnt = struct.unpack_from("<II", raw, 0x28)
        palette = list(struct.unpack_from(f"<{pal_cnt}I", raw, pal_off)) \
            if (pal_off and pal_cnt and pal_off + pal_cnt * 4 <= len(raw)) else []
        t = struct.unpack_from("<6I", raw, 0x38)
        if t[4] and t[5]:
            continue  # tbl2 soft-alpha sprites were never zero-padded
        n = max(t[3], t[5])
        for fi in range(n):
            rgba = composite_frame(raw, palette, fi, *t)
            if rgba is None or rgba.shape[0] < 16 or rgba.shape[1] < 16:
                continue
            if (rgba[:, :, 3] == 255).all():
                continue  # fully opaque sprites are upscaled without an alpha mask
            yield path[:-5] + ("" if n == 1 else f"_f{fi:03d}"), rgba


def repair_alpha(alpha_1x, hd_alpha):
    """Return the repaired HD alpha, or None if nothing changes."""
    h, w = alpha_1x.shape
    s = hd_alpha.shape[0] // h
    if s < 2 or hd_alpha.shape != (h * s, w * s) or min(h, w) * s <= 2 * DEPTH + 1:
        return None
    out = hd_alpha.copy()
    # (opaque mask along the edge in HD pixels, view of the outer DEPTH lines, reference line)
    edges = (
        (np.repeat(alpha_1x[0] == 255, s), lambda a: a[:DEPTH, :], lambda a: a[DEPTH, :]),
        (np.repeat(alpha_1x[-1] == 255, s), lambda a: a[-DEPTH:, :], lambda a: a[-DEPTH - 1, :]),
        (np.repeat(alpha_1x[:, 0] == 255, s), lambda a: a[:, :DEPTH].T, lambda a: a[:, DEPTH]),
        (np.repeat(alpha_1x[:, -1] == 255, s), lambda a: a[:, -DEPTH:].T, lambda a: a[:, -DEPTH - 1]),
    )
    # Corners belong to two edges; repeat until stable so a second run changes nothing.
    for _ in range(4):
        before = out.copy()
        for opaque, band_of, ref_of in edges:
            if not opaque.any():
                continue
            band = band_of(out)                # view: (DEPTH, edge_len)
            raised = np.maximum(band, ref_of(out)[None, :])
            band[:, opaque] = raised[:, opaque]
        if np.array_equal(out, before):
            break
    return None if np.array_equal(out, hd_alpha) else out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--dat", default="game_files/mha2.dat")
    ap.add_argument("--hd", default="hd_assets")
    ap.add_argument("--backup", default="work/sprite_edges_backup")
    ap.add_argument("--dry-run", action="store_true", help="only report which sprites would change")
    args = ap.parse_args()

    spr_root = os.path.join(args.hd, "sprites")
    arc = Mha2Archive(args.dat)
    checked = changed = 0
    try:
        for rel_stem, rgba in iter_sprite_frames(arc):
            dst = os.path.join(spr_root, rel_stem + ".webp")
            if not os.path.exists(dst):
                continue
            checked += 1
            img = Image.open(dst).convert("RGBA")
            hd = np.array(img)
            fixed = repair_alpha(rgba[:, :, 3], hd[:, :, 3])
            if fixed is None:
                continue
            changed += 1
            if args.dry_run:
                print(f"  would repair {rel_stem}")
                continue
            bk = os.path.join(args.backup, rel_stem + ".webp")
            if not os.path.exists(bk):
                os.makedirs(os.path.dirname(bk), exist_ok=True)
                shutil.copy2(dst, bk)
            hd[:, :, 3] = fixed
            tmp = dst + ".tmp"
            Image.fromarray(hd, "RGBA").save(tmp, "WEBP", lossless=True, exact=True, method=4)
            os.replace(tmp, dst)
    finally:
        arc.close()

    verb = "would repair" if args.dry_run else "repaired"
    print(f"[edges] {checked} transparent 1-bit-alpha HD sprites checked, {changed} {verb}.")
    if changed and not args.dry_run:
        print(f"[edges] originals backed up to '{args.backup}'")
        cache = os.path.join(args.hd, ".hd_sprite_index.cache")
        if os.path.exists(cache):
            os.remove(cache)
            print("[edges] sprite index cache cleared (rebuilt on the next start)")


if __name__ == "__main__":
    main()
