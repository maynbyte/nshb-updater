# Third-Party Notices & Dependency Versions

NSHB Updater's platform-independent core (`source/core/`) implements FIPS 180-4 SHA-256 and RFC 8259 JSON parsing directly in C++17 with no external runtime libraries.

## Switch Target Toolchain & Portlibs

Pinned CI toolchain container: `devkitpro/devkita64:20260219`

| Dependency | Purpose | License |
| --- | --- | --- |
| [devkitA64](https://devkitpro.org/) | AArch64 Nintendo Switch cross-compiler toolchain | GPL / LGPL / MIT |
| [libnx](https://github.com/switchbrew/libnx) | Nintendo Switch homebrew system library (FS, NRO/NACP, RomFS, sockets, HID) | ISC |
| [switch-sdl2](https://github.com/devkitPro/pacman-packages) (SDL2) | Controller-driven handheld & docked 2D UI rendering | zlib |
| [switch-sdl2_ttf](https://github.com/devkitPro/pacman-packages) (SDL2_ttf + FreeType) | Anti-aliased Horizon OS shared TrueType font rendering | zlib / FTL |
| [switch-sdl2_image](https://github.com/devkitPro/pacman-packages) (SDL2_image + libjpeg-turbo) | Embedded `.nro` ASET JPEG icon decoding | zlib / IJG |
| [switch-curl](https://github.com/devkitPro/pacman-packages) (libcurl) | Verified HTTPS client (`CURLOPT_SSL_VERIFYPEER=1`, `CURLOPT_SSL_VERIFYHOST=2`) | curl (MIT-like) |
| [switch-mbedtls](https://github.com/devkitPro/pacman-packages) (Mbed TLS) | TLS backend for `switch-curl` | Apache-2.0 / GPL-2.0-or-later |
| [switch-zlib](https://github.com/devkitPro/pacman-packages) (zlib) | Compression dependency for `switch-curl` | zlib |

## Embedded Assets

- `source/ui/bitmap_font.hpp`: 8x8 monochrome ASCII bitmap glyph table derived from public-domain IBM VGA / `font8x8_basic` glyph patterns.

## Pilot Catalog References

The pilot entries in `romfs/catalog.json` reference public third-party Switch homebrew repositories for testing catalog matching and release metadata parsing. NSHB Updater does not redistribute third-party binaries or claim affiliation with their authors.
