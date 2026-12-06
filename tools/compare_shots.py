#!/usr/bin/env python3
"""Compare two folders of editor snapshots (`vst3_host_test --shots <dir>`: page1.png, page2.png, ...):

    compare_shots.py <a> <b> [--diff <dir>]

Without --diff the folders must hold the same pages at the same sizes with identical pixels: one line per page, exit 1 on
any difference. For two builds in the same container (before vs after a refactor), where rendering is deterministic.

With --diff <dir>, it writes <dir>/pageN.png for every page in both folders: <a> | <b> | the difference (<a> dimmed to
grey, each pixel that differs in red, brighter the larger the difference); pages of different sizes are padded with black.
It prints the same lines and always exits 0. For builds whose cairo, FreeType or hinting differ (Linux vs macOS), to be
looked over by eye: there is no threshold.

Needs Pillow.
"""
import argparse
import os
import re
import sys

from PIL import Image, ImageChops

PAGE = re.compile(r"page(\d+)\.png$")


def pages(folder):
    """{page number: path} of the pageN.png files in folder."""
    found = {}
    for name in os.listdir(folder):
        m = PAGE.match(name)
        if m:
            found[int(m.group(1))] = os.path.join(folder, name)
    return found


def load(path):
    with Image.open(path) as im:
        return im.convert("RGB")


def padded(im, size):
    if im.size == size:
        return im
    out = Image.new("RGB", size)
    out.paste(im, (0, 0))
    return out


def channel_max(a, b):
    """Per pixel, the largest channel difference of two same-size RGB images ("L")."""
    r, g, b_ = ImageChops.difference(a, b).split()
    return ImageChops.lighter(ImageChops.lighter(r, g), b_)


def diff_image(a, b):
    """<a> | <b> | <a> in dimmed grey with differing pixels in red."""
    size = (max(a.width, b.width), max(a.height, b.height))
    a, b = padded(a, size), padded(b, size)
    delta = channel_max(a, b)
    # Any difference shows: 1 -> 64, then linear up to 255.
    red = delta.point(lambda v: 0 if v == 0 else min(255, 64 + v * 3))
    grey = a.convert("L").point(lambda v: v // 3)
    mask = delta.point(lambda v: 255 if v else 0)
    marked = Image.merge("RGB", (grey, grey, grey))
    marked.paste(Image.merge("RGB", (red, Image.new("L", size), Image.new("L", size))), (0, 0), mask)
    out = Image.new("RGB", (size[0] * 3, size[1]))
    for i, im in enumerate((a, b, marked)):
        out.paste(im, (i * size[0], 0))
    return out


def compare(a, b):
    """(differing pixel count, largest channel difference) of two same-size RGB images."""
    delta = channel_max(a, b)
    return a.width * a.height - delta.histogram()[0], delta.getextrema()[1]


def main():
    ap = argparse.ArgumentParser(description="Compare two folders of editor snapshots (pageN.png).")
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--diff", metavar="DIR", help="write side-by-side diff images there; always exit 0")
    args = ap.parse_args()

    pa, pb = pages(args.a), pages(args.b)
    ok = bool(pa) and pa.keys() == pb.keys()
    if not pa:
        print(f"no pageN.png in {args.a}")
    if not pb:
        print(f"no pageN.png in {args.b}")
    for n in sorted(pa.keys() - pb.keys()):
        print(f"page{n}: only in {args.a}")
    for n in sorted(pb.keys() - pa.keys()):
        print(f"page{n}: only in {args.b}")
    if args.diff:
        os.makedirs(args.diff, exist_ok=True)

    for n in sorted(pa.keys() & pb.keys()):
        a, b = load(pa[n]), load(pb[n])
        if a.size != b.size:
            ok = False
            print(f"page{n}: size {a.width}x{a.height} vs {b.width}x{b.height}")
        else:
            changed, peak = compare(a, b)
            if changed:
                ok = False
                share = 100.0 * changed / (a.width * a.height)
                print(f"page{n}: {changed} pixels differ ({share:.2f}%), largest channel difference {peak}")
            else:
                print(f"page{n}: identical")
        if args.diff:
            path = os.path.join(args.diff, f"page{n}.png")
            diff_image(a, b).save(path)
            print(f"  -> {path}")

    if args.diff:
        return 0
    print("identical" if ok else "DIFFERENT")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
