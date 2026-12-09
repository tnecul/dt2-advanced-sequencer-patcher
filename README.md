# Digitakt II EN9T stock firmware patcher

Standalone patcher for the Digitakt II **EN9T** Playhead build. It applies
the pinned EN9T `.elemod` packages to a stock Digitakt II OS 1.17 firmware
and verifies the resulting image.

This repository is independent of the Modwerk build environment, Docker, the
Digitakt II research workspace and an installed Elekloader package. The
minimal Elekloader patch path is vendored. The stock firmware is **not**
included.

## Requirements

- Python 3.10 or newer (standard library only).
- Your own legally obtained `Digitakt_II_OS1.17.syx`.

The stock image must match:

```text
SHA-256  26c22f6652625ac2cfd47f7ee970d388ed8b6427dae3563c0a6a2f2d334350d5
size     1,882,016 bytes
```

The EN9T packages are included:

```text
packages/core-1.1.elemod
packages/advanced-sequencer-engine-0.1.0-experimental.elemod
```

## Usage

From this repository:

```text
python patch_en9t.py --stock Digitakt_II_OS1.17.syx
```

Choose the output path explicitly:

```text
python patch_en9t.py --stock Digitakt_II_OS1.17.syx --out dt2-advanced-EN9T.syx
```

Verify the stock and package combination without writing an image:

```text
python patch_en9t.py --stock Digitakt_II_OS1.17.syx --check
```

The patcher verifies the stock hash, both package hashes, applies the packages
through the vendored Elekloader patch path, and verifies the result.

Expected output:

```text
file     dt2-advanced-EN9T.syx
SHA-256  3c8cc2b413684bf99d7acc5bc3a657757f4ac7de2a61dbd0536605cfce4def08
size     1,953,952 bytes
```

A successful run writes the image and its `.json` manifest and linked symbol
map beside it.

## Bundle contents

```text
patch_en9t.py           standalone patcher
packages/               the two EN9T .elemod files and their manifest
vendor/elekloader/      minimal vendored Elekloader patch path
source/                 exact EN9T build source record
SHA256SUMS              checksums for the release files
LICENSE                 GNU GPL version 2
NOTICE                  Elekloader attribution and third-party notices
```

The stock firmware and a prebuilt EN9T image are not part of this repository.

## How it works

`patch_en9t.py` checks the stock SHA-256 and size, checks the two included
packages against their pinned hashes, and loads the EN9T package pair. The
vendored Elekloader code links the base and enabler packages, applies the
combined image to the stock MAIN OS, repacks the OS file, and verifies every
output section. The patcher then checks the final image SHA-256 and size.

The `packages/manifest.json` records the stock hash, expected image hash and
package hashes. `SHA256SUMS` covers the release files. To check the bundle:

```text
sha256sum -c SHA256SUMS
```

## Licensing and source

The patcher and the EN9T modules are released under the GNU General Public
License, version 2 or later. See `LICENSE` and `NOTICE`. The EN9T module
source is included under `source/`. The vendored Elekloader code is
GPL-2.0-or-later and carries its own notices.

The Digitakt II stock OS is Elektron's firmware. It is not included and is not
covered by this repository's license. Modified firmware is not an official
Elektron update; flashing is at your own risk and may affect warranty or
support.

## Hardware status

EN9T is the Playhead `P.RST`/REV boundary-fix build. The project records the
DSP boundary trace and image hash under the `build/EN9T` tag; the formal
hardware result remains pending. Validate the patched image on your unit
before relying on it.
