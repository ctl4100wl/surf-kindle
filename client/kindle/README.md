# Surf Browser for Kindle Paperwhite 5 (5.16.3–5.19.x / FBInk)

A native C99 **FBInk** client for [`seg6/surf`](https://github.com/seg6/surf) built specifically for **Jailbroken Kindle Paperwhite 5 (11th Gen, 5.16.3–5.19.x `armhf`)**.

Your PC runs modern Chromium via the Surf Go host and streams the browser over pinned TLS + WebSocket to your Kindle with an **Android Chrome-style E-Ink UI**, tab switcher, dedicated Refresh Mode popup, built-in QWERTY keyboard, and ultra-optimized grayscale H.264 decoding.

## E-Ink & Hardware Optimizations (2× Cortex-A53 @ 1 GHz, 512 MB LPDDR4)

- **Grayscale H.264 + Full-Range LUT (`AV_CODEC_FLAG_GRAY`)**: Skips U/V chroma decoding completely, uses ARM NEON, and expands MPEG limited range (`16–235`) to full E-Ink range (`0–255`) so bright pages like Wikipedia are crisp paper white with pitch-black text.
- **Dedicated E-Ink Refresh Mode Popup (`⋮` → `Refresh: <mode> >`)**:
  - **Fast 2× (Browse)**: `618×760` 2× upscale, `WFM_A2` during motion + `WFM_GC16` settle when still.
  - **Crisp 300ppi (Read)**: Native `1236×1520` HiDPI, flashing `WFM_GC16` on every change so text never ghosts/sticks.
  - **YouTube / Video (A2 Max)**: Zero-throttle `WFM_A2` max FPS + **Bayer 4×4 halftone dithering** + configurable periodic auto-flash (`5s / 10s / 15s / 30s / OFF`) + automatic `WFM_GC16` static settle once playback pauses.
- **Opaque Full-Refresh UI**: Toolbar, overflow menu, Refresh Mode popup, tab switcher, pairing modal, and QWERTY keyboard always render on an opaque composited canvas with full `WFM_GC16` refreshes.
- **Self-Contained `GLIBC_2.17` Binary**: Statically links FBInk, OpenSSL 3.0.15, and minimal H.264 FFmpeg 6.1.2 using KOReader's `koxtoolchain` (`kindlehf`).

---

## 1. Reproducible Build

### Option A: Native Linux / WSL2 (No Docker or `sudo` needed)
```sh
git clone https://github.com/ctl4100wl/surf-kindle.git
cd surf-kindle
./client/kindle/build-pw5.sh
```

### Option B: Docker (Windows / macOS / Linux)
Run from the repository root:
```sh
docker build -f client/kindle/Dockerfile.kindle-armhf -o out .
```

Both methods produce `client/kindle/out/surf-kindle-pw5-5.19.zip` (and `out/surf-kindle-pw5-5.19.zip` in Docker).

## 2. Installing on Jailbroken Kindle Paperwhite 5 (5.19.x)

1. Connect your Kindle via USB and extract `surf-kindle-pw5-5.19.zip` directly to the root of `/mnt/us/`:
   - `/mnt/us/documents/Surf Browser.sh` (KindleModding Scriptlet)
   - `/mnt/us/documents/Surf Update.sh` (Wi-Fi Auto-Updater Scriptlet)
   - `/mnt/us/extensions/surf/` (`bin/surf-kindle`, `start.sh`, `update.sh`, `menu.json`, `config.xml`, `icon.png`)
2. Eject your Kindle. **Surf Browser** appears in your Library and KUAL.

## 3. Pairing & Wi-Fi Auto-Updater

1. Start the Surf backend on your PC (`SURF_ADAPTIVE_VIDEO=1` recommended) and run `surf pair`.
2. Open **Surf Browser** on your Kindle, enter your PC IP, Port (`18080`), and 6-digit code, then confirm the 6-word phrase.
3. **One-tap Wi-Fi updates (no USB cable needed after first install)**:
   Start the zero-dependency Node.js updater server on your PC:
   ```sh
   node client/kindle/updater-server/server.js
   ```
   Then tap **`⋮` → `Update from PC (Wi-Fi)`** inside Surf (or **Surf Update** in your Kindle library) to pull any rebuilt files automatically.
