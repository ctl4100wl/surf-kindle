# Surf Browser for Kindle Paperwhite 5 (5.19.x / FBInk)

A native C99 **FBInk** port of [`seg6/surf`](https://github.com/seg6/surf) built specifically for **Jailbroken Kindle Paperwhite 5 (11th Gen, 5.16.3–5.19.x `armhf`)**.

Your PC runs modern Chromium via the official `seg6/surf` Go host, and streams the browser over pinned TLS + WebSocket to your Kindle Paperwhite 5 with an **Android Chrome-style E-Ink UI bar**, tab switcher, overflow menu, built-in QWERTY keyboard, and ultra-optimized grayscale H.264 decoding.

## Why It's Ultra-Optimized for PW5 (2× Cortex-A53 @ 1 GHz, 512 MB LPDDR4)

1. **Zero-Color-Conversion Grayscale H.264 (`AV_CODEC_FLAG_GRAY`)**:
   - Decodes only the H.264 luminance (`Y`) plane using ARM NEON (`-mcpu=cortex-a53 -mfpu=neon-fp-armv8`), skipping U/V chroma decoding completely (~25–30% faster) and feeding the 8-bit grayscale plane straight into the Carta 1200 framebuffer.
2. **Smart E-Ink Refresh Engine (FBInk)**:
   - Scans dirty bounding boxes in memory — **zero EPDC refresh** when the page is static.
   - Uses **`WFM_A2`** (fast non-flashing ~100 ms) while actively scrolling or typing.
   - Automatically snaps to **`WFM_GC16`** (16-level grayscale) ~360 ms after motion settles for razor-sharp 300 PPI text.
   - Periodic & manual full-screen de-ghosting sweep.
3. **Dual Resolution Modes**:
   - **Fast 2× Mode (Default)**: Requests `618×760` from Surf and integer-upscales 2× to `1236×1520` — ultra-low CPU & instant scrolling.
   - **Crisp 300 PPI Mode**: Requests native `1236×1520` with `scale=2.0` HiDPI for book-quality web reading.
4. **100% Official `seg6/surf` Protocol Compatibility**:
   - Vendors `seg6/surf/client/core` directly (`surf_core`, `surf_protocol`, `surf_frame`, `surf_media`, `surf_input`, `surf_session`).
   - Full RSA-2048 device identity, SHA-256 leaf TLS certificate pinning, 6-digit pairing + 6-word verification phrase, and `RBR1` binary media framing.
   - Disables audio streaming (`{"t":"audio","on":false}`) automatically since the PW5 has no speaker.

## Android Chrome-Style UI

- **Top Toolbar**: `[ ⌂ Home/New Tab ]` · `[ 🔒 Rounded Pill Omnibox ]` · `[ N ]` Tab Switcher · `[ ⋮ ]` 3-Dot Menu + loading progress bar.
- **Tab Switcher**: 2-column Android Chrome tab card grid with `+ New Tab` and `×` close buttons.
- **3-Dot Menu**: Back / Forward / Reload / Bookmark row + Mobile Site toggle, Dark Mode toggle, Fast 2× / Crisp 300ppi switch, Pause/Resume Stream (Reading Freeze), Reader Mode, Full E-Ink Refresh, Host Pairing, and Exit to Kindle.
- **Built-In QWERTY Keyboard**: Auto-opens on web form inputs (`SURF_EFFECT_SHOW_KEYBOARD`) or Omnibox taps, with Shift, `?123` symbols, `/`, `.`, `.com`, and `GO`.

---

## 1. Building the Kindle `armhf` Package

Using Docker (Windows / macOS / Linux):

```sh
docker build -f Dockerfile.kindle-armhf -o out .
```

This produces `out/surf-kindle-pw5-5.19.zip`, containing:
- `documents/Surf Browser.sh` (KindleModding Scriptlet — appears directly in your Kindle library!)
- `documents/Surf Browser (No Framework).sh` (Stops Amazon's UI framework to free ~200 MB RAM, and restarts it on exit)
- `extensions/surf/` (`bin/surf-kindle`, `lib/libssl.so.3`, `lib/libcrypto.so.3`, `start.sh`, `menu.json`, `config.xml`, `icon.png`)

## 2. Installing on Jailbroken Kindle Paperwhite 5 (5.19.x)

1. Connect your Kindle Paperwhite 5 to your PC via USB.
2. Extract `surf-kindle-pw5-5.19.zip` directly into the root of the Kindle USB drive (`/mnt/us/`), so that:
   - `/mnt/us/documents/Surf Browser.sh`
   - `/mnt/us/documents/Surf Browser (No Framework).sh`
   - `/mnt/us/extensions/surf/...`
   are in place.
3. Safely eject your Kindle. **Surf Browser** will appear in your Kindle Library automatically via `SH_Integration` (Scriptlets) and in KUAL!

## 3. Running the Surf Host on Your PC & Pairing

1. Install and start the official [`seg6/surf`](https://github.com/seg6/surf) backend on your PC (listening on port `18080` by default).
   - Tip: Set `SURF_ADAPTIVE_VIDEO=1` on the PC host so it adapts cleanly to e-ink frame rates.
2. On your PC, start a pairing session:
   ```sh
   surf pair
   ```
   Note your PC's local IP address and the **6-digit pairing code**.
3. On your Kindle PW5, tap **Surf Browser** in your library.
4. Enter your PC's IP, Port (`18080`), and 6-digit code, then tap **Pair & Connect**.
5. Verify the **6-word phrase** matches your PC, tap **Confirm Pair**, and you're browsing with full modern Chromium on E-Ink!
