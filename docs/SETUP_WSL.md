# WSL Ubuntu Development & Build Setup

This guide covers setting up **Ubuntu on WSL2** (or native Ubuntu 24.04) to run the desktop test suite and cross-compile `NSHB-Updater.nro` for Nintendo Switch 1 using **devkitPro / devkitA64 / libnx**.

## 1. Install Desktop Build Tools

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake git pkg-config ca-certificates
```

Verify desktop compilation and tests (no Switch toolchain required):

```bash
cmake -S . -B build-desktop -DCMAKE_BUILD_TYPE=Debug
cmake --build build-desktop -j$(nproc)
ctest --test-dir build-desktop --output-on-failure -V
```

## 2. Install devkitPro Pacman & Switch Toolchain

Follow the official devkitPro Linux/WSL installation script:

```bash
wget https://apt.devkitpro.org/install-devkitpro-pacman
chmod +x ./install-devkitpro-pacman
sudo ./install-devkitpro-pacman
```

Reload your shell environment (or add to `~/.bashrc`):

```bash
export DEVKITPRO=/opt/devkitpro
export DEVKITARM=${DEVKITPRO}/devkitARM
export DEVKITPPC=${DEVKITPRO}/devkitPPC
export PATH=${DEVKITPRO}/tools/bin:${DEVKITPRO}/devkitA64/bin:$PATH
```

Install the Switch development group and required portlibs:

```bash
sudo dkp-pacman -Syu --noconfirm
sudo dkp-pacman -S --noconfirm switch-dev switch-sdl2 switch-sdl2_ttf switch-sdl2_image switch-curl switch-mbedtls switch-zlib
```

## 3. Cross-Compile `NSHB-Updater.nro`

From the repository root:

```bash
make clean
make -j$(nproc)
```

Output artifact:

- `./NSHB-Updater.nro` (with `romfs/catalog.json` embedded in RomFS and NACP metadata set to `NSHB Updater` v`0.1.0`)

### Console-Only Build (Optional)

If `switch-sdl2` or `switch-curl` are not installed, the `Makefile` automatically falls back to `ConsoleRenderer` (libnx console) and `OfflineHttpClient`, producing a read-only offline inventory NRO.

### Optional: Building with Docker (Matches GitHub Actions CI)

```bash
docker run --rm -v "$PWD:/work" -w /work devkitpro/devkita64:20260219 bash -lc "
  dkp-pacman -Sy --noconfirm --needed switch-sdl2 switch-sdl2_ttf switch-sdl2_image switch-curl switch-mbedtls switch-zlib &&
  make clean &&
  make -j\$(nproc)
"
```

## 4. Installing on a Spare SD Card (Milestone M6 Testing)

Copy `NSHB-Updater.nro` to:

```text
sdmc:/switch/NSHB-Updater/NSHB-Updater.nro
```

Launch via **Sphaira** or **hbmenu** using title override (full RAM mode recommended). Record hardware verification results in [`HARDWARE_RESULTS.md`](HARDWARE_RESULTS.md).
