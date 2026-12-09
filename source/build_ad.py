#!/usr/bin/env python3
"""Stage, build and patch an Advanced Sequencer development image.

Runs inside the Modwerk toolchain container:

    python3 build_ad.py <repo> <work> <upstream> <version> <stock>

<repo>      the advanced-sequencer repository root (contains modwerk/,
            module-engine/ and artifacts/)
<work>      a writable staging directory outside the repository
<upstream>  an Elekloader checkout at the kit commit
<version>   the four-character OS version string
<stock>     the shared stock Digitakt II 1.17 .syx
"""
from __future__ import annotations

import json
import pathlib
import sys

from elekloader import formats

import build_kit


STOCK_SHA256 = "26c22f6652625ac2cfd47f7ee970d388ed8b6427dae3563c0a6a2f2d334350d5"


def main() -> None:
    args = build_kit.parse_arguments(sys.argv)
    repo = args.repo
    work = args.work
    upstream = args.upstream
    version = args.version
    stock = args.stock
    actual = build_kit.verify_stock(stock, STOCK_SHA256)

    mods, out = build_kit.reset_work(work)
    base_dir = repo / "modwerk/sdk/machines/digitakt-ii/elekloader"
    module_engine = repo / "module-engine"
    config = json.loads((base_dir / "base.json").read_text())

    for name in ("core", "core-dt2", "modwerk"):
        build_kit.copy_tree(base_dir / name, mods / name)
    build_kit.copy_tree(
        repo / "modwerk/sdk/machines/digitakt-ii/include/mk2",
        mods / "core-dt2/mk2",
    )

    add = config["add"]
    mod_path = mods / "core-dt2/mod.json"
    mod = json.loads(mod_path.read_text())
    mod["sources"] += add["sources"]
    mod["collections"] = dict(mod.get("collections", {}), **add["collections"])
    if add.get("subscribe"):
        mod["subscribe"] += add["subscribe"]

    parsed, dev, _ = formats.load(str(stock))
    image = formats.main_image(parsed, dev)
    sites = []
    for site in add["sites"]:
        at = int(site["addr"], 16) - dev.main_load
        data = bytes(image[at:at + site["len"]])
        if len(data) != site["len"] or (
            build_kit.sha256_bytes(data) != site["stockSha256"]
        ):
            raise SystemExit("site %s does not match the stock OS" % site["addr"])
        sites.append(
            {
                **{
                    key: value
                    for key, value in site.items()
                    if key not in ("len", "stockSha256")
                },
                "stock": data.hex(),
            }
        )
    mod["sites"] += sites
    mod_path.write_text(json.dumps(mod, indent=1) + "\n")

    artifacts = repo / "artifacts" / version
    build_kit.snapshot_source(
        artifacts / "src",
        {
            "mods": mods,
            "module-engine": module_engine,
            "base.json": base_dir / "base.json",
            "build_ad.py": pathlib.Path(__file__).resolve(),
            "build_kit.py": pathlib.Path(__file__).with_name("build_kit.py"),
        },
    )

    build_kit.build_module(mods / "core-dt2", stock, out, upstream)
    module = work / "module-engine"
    build_kit.copy_tree(module_engine, module)
    build_kit.build_module(module, stock, out, upstream)

    base_pkg = next(out.glob("core-*.elemod"))
    module_pkg = next(out.glob("advanced-sequencer-engine-*.elemod"))
    packages = build_kit.copy_packages(artifacts, [base_pkg, module_pkg])

    image_path = artifacts / ("dt2-advanced-%s.syx" % version)
    build_kit.patch_image(
        stock, [base_pkg, module_pkg], image_path, version, upstream
    )
    build_kit.write_manifest(
        artifacts, version, stock, actual, image_path, packages
    )
    build_kit.report(base_pkg, module_pkg, image_path, artifacts)


if __name__ == "__main__":
    main()
