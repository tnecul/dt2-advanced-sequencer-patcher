#!/usr/bin/env python3
"""Apply the EN9T Playhead build to a stock Digitakt II OS 1.17 image.

This is the independent patcher: it uses the two EN9T .elemod packages and a
vendored, minimal Elekloader patch path. It does not need Modwerk, Docker, the
project source tree or an installed Elekloader package.

    python patch_en9t.py --stock Digitakt_II_OS1.17.syx
    python patch_en9t.py --stock Digitakt_II_OS1.17.syx --out EN9T.syx
    python patch_en9t.py --stock Digitakt_II_OS1.17.syx --check

The stock firmware is not included. Use your own legally obtained
Digitakt_II_OS1.17.syx; its SHA-256 must be the pinned value below.
"""
from __future__ import annotations

import argparse
import hashlib
import pathlib
import sys

sys.dont_write_bytecode = True

HERE = pathlib.Path(__file__).resolve().parent
VENDOR = HERE / "vendor"
if not VENDOR.is_dir():
    raise SystemExit("patcher bundle is incomplete: %s is missing" % VENDOR)
sys.path.insert(0, str(VENDOR))

from elekloader import patch as elepatch  # noqa: E402

STOCK_SHA256 = "26c22f6652625ac2cfd47f7ee970d388ed8b6427dae3563c0a6a2f2d334350d5"
STOCK_BYTES = 1_882_016

PACKAGE_FILES = (
    (
        "core-1.1.elemod",
        "a3eb4ae5c75bd336885963591009ffcb32c30dbc6b3386fb8b66a002cf9e2187",
        219_636,
    ),
    (
        "advanced-sequencer-engine-0.1.0-experimental.elemod",
        "0aa3bf7dc46c8e9f2e083a1c36769906ec0d33a488bf5e57f477150657062234",
        3_348,
    ),
)
VERSION = "EN9T"
OUTPUT_NAME = "dt2-advanced-EN9T.syx"
OUTPUT_SHA256 = "3c8cc2b413684bf99d7acc5bc3a657757f4ac7de2a61dbd0536605cfce4def08"
OUTPUT_BYTES = 1_953_952


def sha256_file(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def require_file(path: pathlib.Path, label: str) -> None:
    if not path.is_file():
        raise SystemExit("%s not found: %s" % (label, path))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Patch stock Digitakt II OS 1.17 to EN9T"
    )
    parser.add_argument(
        "--stock",
        required=True,
        type=pathlib.Path,
        help="stock Digitakt_II_OS1.17.syx",
    )
    parser.add_argument(
        "--out",
        type=pathlib.Path,
        default=pathlib.Path.cwd() / OUTPUT_NAME,
        help="output .syx (default: ./%s)" % OUTPUT_NAME,
    )
    parser.add_argument(
        "--packages",
        type=pathlib.Path,
        default=HERE / "packages",
        help="folder with the two EN9T .elemod packages",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="verify the stock/packages combine without writing the image",
    )
    args = parser.parse_args(argv)

    stock = args.stock.expanduser().resolve()
    packages_dir = args.packages.expanduser().resolve()
    require_file(stock, "stock firmware")
    stock_sha = sha256_file(stock)
    if stock_sha != STOCK_SHA256 or stock.stat().st_size != STOCK_BYTES:
        raise SystemExit(
            "stock firmware is not Digitakt II OS 1.17\n"
            "  expected sha256=%s bytes=%d\n"
            "  actual   sha256=%s bytes=%d"
            % (STOCK_SHA256, STOCK_BYTES, stock_sha, stock.stat().st_size)
        )

    package_paths: list[pathlib.Path] = []
    for name, expected_sha, expected_bytes in PACKAGE_FILES:
        path = packages_dir / name
        require_file(path, "EN9T package")
        actual_sha = sha256_file(path)
        if actual_sha != expected_sha or path.stat().st_size != expected_bytes:
            raise SystemExit(
                "EN9T package is not the pinned file: %s\n"
                "  expected sha256=%s bytes=%d\n"
                "  actual   sha256=%s bytes=%d"
                % (
                    path,
                    expected_sha,
                    expected_bytes,
                    actual_sha,
                    path.stat().st_size,
                )
            )
        package_paths.append(path)

    print("EN9T stock patcher")
    print("stock    %s" % stock)
    print("sha256   %s" % stock_sha)
    print("packages %s" % packages_dir)
    for path, (name, expected_sha, expected_bytes) in zip(
        package_paths, PACKAGE_FILES
    ):
        print("  %-46s %d bytes  %s" % (name, expected_bytes, expected_sha))

    try:
        if args.check:
            elepatch.build(
                str(stock),
                [str(path) for path in package_paths],
                version=VERSION,
                check_only=True,
            )
            print("check OK: stock + packages combine")
            return 0

        outputs, manifest = elepatch.build(
            str(stock),
            [str(path) for path in package_paths],
            version=VERSION,
        )
        data = outputs.get("syx")
        if not isinstance(data, (bytes, bytearray)):
            raise SystemExit("patcher produced no .syx output")
        output_sha = hashlib.sha256(data).hexdigest()
        if len(data) != OUTPUT_BYTES or output_sha != OUTPUT_SHA256:
            raise SystemExit(
                "patched image does not match EN9T\n"
                "  expected sha256=%s bytes=%d\n"
                "  actual   sha256=%s bytes=%d"
                % (OUTPUT_SHA256, OUTPUT_BYTES, output_sha, len(data))
            )

        out = args.out.expanduser().resolve()
        out.parent.mkdir(parents=True, exist_ok=True)
        elepatch.save(outputs, manifest, str(out))
        if sha256_file(out) != OUTPUT_SHA256 or out.stat().st_size != OUTPUT_BYTES:
            raise SystemExit("written image failed final verification: %s" % out)
        print("wrote    %s" % out)
        print("sha256   %s" % OUTPUT_SHA256)
        print("bytes    %d" % OUTPUT_BYTES)
        print("manifest %s.json" % out)
        return 0
    except elepatch.PatchError as exc:
        raise SystemExit("patch failed: %s" % exc) from exc


if __name__ == "__main__":
    raise SystemExit(main())
