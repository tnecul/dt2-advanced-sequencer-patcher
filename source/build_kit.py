#!/usr/bin/env python3
"""Shared helpers for firmware module build scripts.

This file is the canonical copy. Generated projects carry an identical
`build/build_kit.py` next to their build script so the build stays
self-contained inside the Modwerk container. Do not edit a project copy;
update this file and copy it to every project that uses it.

The kit deliberately knows nothing about a module's hook sites. It only
provides the fixed interface, stock verification, staging, packaging,
patching and manifest steps shared by the reference build.
"""
from __future__ import annotations

import hashlib
import json
import pathlib
import shutil
import subprocess
import sys
from dataclasses import dataclass
from typing import Iterable, Mapping, Sequence

CROSS_PREFIX = "m68k-elf-"


@dataclass(frozen=True)
class BuildArguments:
    repo: pathlib.Path
    work: pathlib.Path
    upstream: pathlib.Path
    version: str
    stock: pathlib.Path


def parse_arguments(argv: Sequence[str]) -> BuildArguments:
    """Validate the fixed five-argument interface and return its values."""
    if len(argv) != 6:
        raise SystemExit(
            "usage: python3 build/build_<slug>.py "
            "<repo> <work> <upstream> <version> <stock>"
        )
    return BuildArguments(
        repo=pathlib.Path(argv[1]),
        work=pathlib.Path(argv[2]),
        upstream=pathlib.Path(argv[3]),
        version=argv[4],
        stock=pathlib.Path(argv[5]),
    )


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def verify_stock(
    stock: pathlib.Path,
    expected_sha256: str,
    expected_bytes: int | None = None,
) -> str:
    """Check that the stock image exists and matches its pinned values."""
    if not stock.is_file():
        raise SystemExit("stock image not found: %s" % stock)
    actual = sha256_file(stock)
    if actual != expected_sha256:
        raise SystemExit(
            "stock image hash mismatch: expected %s, got %s"
            % (expected_sha256, actual)
        )
    if expected_bytes is not None and stock.stat().st_size != expected_bytes:
        raise SystemExit(
            "stock image size mismatch: expected %d, got %d"
            % (expected_bytes, stock.stat().st_size)
        )
    return actual


def reset_work(work: pathlib.Path) -> tuple[pathlib.Path, pathlib.Path]:
    """Remove the previous work tree and create `mods/` and `out/`."""
    if work.exists():
        shutil.rmtree(work)
    mods = work / "mods"
    out = work / "out"
    mods.mkdir(parents=True)
    out.mkdir()
    return mods, out


def copy_tree(source: pathlib.Path, destination: pathlib.Path) -> None:
    shutil.copytree(source, destination)


def snapshot_source(
    snapshot: pathlib.Path, entries: Mapping[str, pathlib.Path]
) -> None:
    """Write the exact staged source record into `snapshot`."""
    if snapshot.exists():
        shutil.rmtree(snapshot)
    snapshot.mkdir(parents=True)
    for name, source in entries.items():
        if not source.exists():
            raise SystemExit("source record entry is missing: %s" % source)
        target = snapshot / name
        if source.is_dir():
            shutil.copytree(source, target)
        else:
            shutil.copy2(source, target)


def build_module(
    module: pathlib.Path,
    stock: pathlib.Path,
    out: pathlib.Path,
    upstream: pathlib.Path,
    cross_prefix: str = CROSS_PREFIX,
) -> None:
    """Build one Elekloader module package from a staged module tree."""
    env = {
        "PYTHONPATH": str(upstream),
        "PATH": "/usr/local/bin:/usr/bin:/bin",
        "ELEKLOADER_CROSS": cross_prefix,
    }
    subprocess.run(
        [
            sys.executable,
            "-B",
            "-m",
            "elekloader.sdk.build",
            str(module),
            "--stock",
            str(stock),
            "--out",
            str(out),
        ],
        check=True,
        env=env,
    )


def patch_image(
    stock: pathlib.Path,
    packages: Iterable[pathlib.Path],
    image: pathlib.Path,
    version: str,
    upstream: pathlib.Path,
    cross_prefix: str = CROSS_PREFIX,
) -> None:
    """Patch the stock image with one or more built packages."""
    env = {
        "PYTHONPATH": str(upstream),
        "PATH": "/usr/local/bin:/usr/bin:/bin",
        "ELEKLOADER_CROSS": cross_prefix,
    }
    command = [
        sys.executable,
        "-B",
        "-m",
        "elekloader.patch",
        "--stock",
        str(stock),
    ]
    for package in packages:
        command += ["--mod", str(package)]
    command += ["--out", str(image), "--version", version]
    subprocess.run(command, check=True, env=env)


def copy_packages(
    artifacts: pathlib.Path, packages: Iterable[pathlib.Path]
) -> list[pathlib.Path]:
    """Copy package files into the artifact directory and return the copies."""
    copied: list[pathlib.Path] = []
    for package in packages:
        target = artifacts / package.name
        shutil.copy2(package, target)
        copied.append(target)
    return copied


def write_manifest(
    artifacts: pathlib.Path,
    version: str,
    stock: pathlib.Path,
    stock_sha256: str,
    image: pathlib.Path,
    packages: Iterable[pathlib.Path],
    source_record: str = "src",
) -> dict[str, object]:
    """Write the artifact manifest and return the recorded object."""
    manifest: dict[str, object] = {
        "version": version,
        "stock": {
            "path": str(stock),
            "sha256": stock_sha256,
        },
        "image": {
            "file": image.name,
            "sha256": sha256_file(image),
            "bytes": image.stat().st_size,
        },
        "packages": [
            {
                "file": package.name,
                "sha256": sha256_file(package),
                "bytes": package.stat().st_size,
            }
            for package in packages
        ],
        "source_record": source_record,
    }
    (artifacts / "manifest.json").write_text(
        json.dumps(manifest, indent=1) + "\n"
    )
    return manifest


def report(
    base_package: pathlib.Path,
    module_package: pathlib.Path,
    image: pathlib.Path,
    artifacts: pathlib.Path,
) -> None:
    print("base", base_package.name, base_package.stat().st_size)
    print("module", module_package.name, module_package.stat().st_size)
    print("image", image.name, image.stat().st_size)
    print("sha256", sha256_file(image))
    print("artifacts", artifacts)
