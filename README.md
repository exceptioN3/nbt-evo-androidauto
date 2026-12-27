<img src="assets/icon.svg" width="64" height="64" alt="">

# NBT EVO Android Auto (`HU_NBT2`)

> 📖 **New here? Start with the step-by-step installation tutorial: [INSTALL.md](INSTALL.md).**
>
> Your head unit needs SSH enabled first — you can do that with [nbt-evo-ssh-unlocker](https://github.com/Xayanix/nbt-evo-ssh-unlocker).

Native **Android Auto** port from [`bmw-cic-mmi/aa`](https://github.com/wdijahah/bmw-cic-mmi) (BMW CIC HIGH, SH4 / QNX 6.3.2) to the **BMW NBT EVO** head unit (**TI OMAP5432 ARMv7 + Jacinto, QNX Neutrino 6.5.0 SP1**, ID5/ID6), built against the ABI and LMPC-safe deployment discipline of [`nbt-evo-toolkit`](https://github.com/vandelayautollc/nbt-evo-toolkit).

> **Owner's own vehicle only.** Only deploy or test on a head unit you own (or are explicitly authorized to modify). Ships **no** BMW binaries, keys, or Android Auto head-unit certificates — you supply your own QNX SDP 6.5.0, optional carved framework libraries, and `hu.crt`/`hu.key`. See [LICENSE.md](LICENSE.md) and [NOTICE.md](NOTICE.md).

---

## Status

| Area | State |
|---|---|
| Android Auto protocol core (TLS 1.2, Service Discovery, channels 0–7, video/audio/input/GPS/ByeBye) | ✅ Implemented, host end-to-end test passes |
| Display pipeline (SHM ring → decoder → crop/scale blitter → framebuffer) | ✅ Implemented, host test passes |
| `AAPlugin.cpp` lifecycle, `bmw::Runnable` poller, SHM IPC, i18n, toggles | ✅ Implemented, host test passes |
| Linux host build (`--target host`) | ✅ Builds and runs all tests |
| QNX cross-build (`--target qnx`, ARMv7 / GCC 4.4.2, ABI gate, tarballs) | ⚠️ Implemented, **not yet run** (needs QNX SDP 6.5.0) |
| On-car bring-up (USB node, `libdce` ABI, ILM layer IDs, iDrive input, `/dev/snd`) | ⚠️ **Not yet tested** on a real head unit |
| Wired USB transport (`io-usb` AOA) | ⚠️ Implemented, host-tested logic only, on-car unverified |
| Wireless Android Auto | ⚠️ **Partial** — see [Wireless Android Auto](#wireless-android-auto) |

---

## Architecture

Isolated multi-process design — **no worker threads and no blocking calls inside `HmiMain3D`** ([docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)):

```
                       HmiMain3D (OMAP5432, QNX 6.5.0)
  ┌─────────────────────────────────────────────────────────────────────────┐
  │ libAAPlugin.so  (UI thread ONLY — zero pthreads, zero blocking I/O)     │
  │   - 24-byte pluginAppInfo + 34-slot bmw::PluginApp subclass             │
  │   - posix_spawn("nbtevo_aa") + self-rescheduling bmw::Runnable (250 ms) │
  │   - State focus/visibility events (evt 1 key 4, evt 11 key 23)          │
  │   - Optional RHMI terminalUI keys + vehicle.location + mmi.language     │
  └─────────────────────────┬──────────────────────────▲────────────────────┘
                            │ /nbtevo_aa_ctl (SHM)     │ lock-free SPSC rings
                            ▼                          │ + monotonic status
  ┌─────────────────────────────────────────────────────────────────────────┐
  │ nbtevo_aa  (isolated daemon process)                                    │
  │   - Transport: QNX 6.5.0 libusbdi.so.2 AOA host (OMAP or Jacinto qnet)  │
  │                OR TCP client/server (port 5277)                         │
  │   - AA protocol core (mbedTLS 3.6.7 TLS 1.2 + protobuf channels 0..7)   │
  │   - Video: Annex-B H.264 -> /nbtevo_aa_video (4 MiB SHM ring)           │
  │   - Audio: PCM/AAC       -> /nbtevo_aa_audio (3x 256 KiB SHM rings)     │
  │   - Mic:   ch7 16 kHz mono capture (QNX io-audio, optional)             │
  └───────────────┬─────────────────────────────────────────┬───────────────┘
                  │ /nbtevo_aa_video                        │ /nbtevo_aa_audio
                  ▼                                         ▼
  ┌──────────────────────────────────────────┐  ┌───────────────────────────┐
  │ nbtevo_aa_display                        │  │ nbtevo_aa_audio           │
  │   - H.264 decode:                        │  │   - QNX io-audio PCM      │
  │     1) TI OMAP5432 IVA-HD (libdce.so.1)  │  │     (libasound.so.2)      │
  │     2) OpenH264 SW (libopenh264.so)      │  │   - Default BT Audio mode │
  │     3) Bring-up diagnostic pattern       │  │     keeps BMW A2DP + HFP! │
  │   - QNX Screen (libscreen.so.1)          │  └───────────────────────────┘
  │   - GENIVI ILM (libilmClient.gpp.so.1)   │
  │   - QNX Screen MTOUCH -> disp_in ring    │
  └──────────────────────────────────────────┘
```

### Components

* **`libAAPlugin.so`** ([src/plugin/AAPlugin.cpp](src/plugin/AAPlugin.cpp)): Runs strictly on `HmiMain3D`'s UI thread using a self-rescheduling `bmw::Runnable` poller (`post(this, 250u)`) — zero `pthread_create`, zero blocking syscalls, zero `__umodsi3`/`__udivsi3` libcalls, and clean rollback (loose files under `Plugins/AAPlugin/`, zero stock files modified).
* **`nbtevo_aa`** ([src/daemon/nbtevo_aa.c](src/daemon/nbtevo_aa.c)): Isolated worker spawned via `posix_spawn()` running the Android Auto protocol core (mbedTLS 3.6.7 TLS 1.2 + UTCTime patch, Protobuf channels 0–7, GPS forwarding, ByeBye shutdown) over **QNX 6.5.0 `io-usb` AOA** (auto-probing OMAP & Jacinto qnet) or **TCP** (port 5277).
* **`nbtevo_aa_display`** ([src/display/nbtevo_aa_display.c](src/display/nbtevo_aa_display.c)): Native widescreen (**1280×480** / **1440×540** / **800×480**) compositor using **QNX Screen (`libscreen.so.1`)** + **GENIVI IVI Layer Manager (`libilmClient.gpp.so.1`)**, with pluggable H.264 decoder backends (`dce` TI OMAP5432 IVA-HD hardware decode via `dlopen("libdce.so.1")`, `openh264` software fallback, and `null` bring-up test-pattern renderer) + native QNX Screen **Touchscreen** (`MTOUCH`) forwarding.
* **`nbtevo_aa_audio`** ([src/audio/nbtevo_aa_audio.c](src/audio/nbtevo_aa_audio.c)): Default **BT Audio** mode works immediately via BMW's native Bluetooth A2DP & HFP; optional USB 48 kHz stereo PCM + 16 kHz speech/mic via QNX `io-audio` (`libasound.so.2`).
* **`nbtevo_aa_ctl`** ([tools/nbtevo_aa_ctl.c](tools/nbtevo_aa_ctl.c)): SSH CLI tool to inspect live status and inject rotary/key/touch/GPS/display commands.

---

## Wireless Android Auto

Wireless support is **transport-level only** — the AA protocol core runs identically over TCP, but the Wi-Fi/discovery layer is not implemented yet:

**Present**
* TCP server mode (`tcp-listen:5277`, listens on `0.0.0.0:5277`) and client mode (`tcp:IP:PORT`) in [src/core/aa_tcp.c](src/core/aa_tcp.c), selectable via `transport.txt` or `--transport`.
* Works with the Android Auto Head Unit Server (`adb forward tcp:5277 tcp:5277`) or a manually pointed phone.

**Missing for true wireless AA**
* **Wi-Fi link**: no AP/hotspot, Wi-Fi Direct/P2P, DHCP or IP setup in this project — the head unit must already expose a WLAN the phone can join.
* **Discovery**: no mDNS/NSD responder (`_android-auto._tcp`, port 5277) and no Bluetooth RFCOMM credential handshake (SSID/BSSID/passphrase), so the phone will not find the HU automatically.
* **Test coverage**: `aa_tcp.c` is compiled but not exercised by the automated suite (the protocol test uses `socketpair(AF_UNIX)`).

---

## Building & Testing

### 1. Linux Host Build + Automated Test Suite (No QNX SDP needed)

Compiles `nbtevo_aa`, `nbtevo_aa_display`, `nbtevo_aa_audio`, `nbtevo_aa_ctl`, mbedTLS 3.6.7, and runs end-to-end protocol (real TLS 1.2 + simulated AA phone), display pipeline, and `AAPlugin.cpp` host tests:

```bash
git clone --recursive https://github.com/exceptioN3/nbt-evo-androidauto.git
cd nbt-evo-androidauto
python3 tools/build.py --target host
```

### 2. Cross-Build for BMW NBT EVO (QNX SDP 6.5.0 / ARMv7 / GCC 4.4.2)

Requires your own **QNX SDP 6.5.0** (`ntoarm-gcc` / `ntoarm-g++` GCC 4.4.2). Optionally point `NBTEVO_CARVE` at your carved NBT EVO `opt/hmi/ID5/lib` (if omitted, `build.py` synthesizes ARMv7 link-only stubs from [tools/nbtevo_symbols.json](tools/nbtevo_symbols.json)):

```bash
source /path/to/qnx650/qnxsdp-env.sh
export NBTEVO_CARVE=/path/to/your/carve/opt/hmi/ID5/lib   # optional
python3 tools/build.py --target qnx
```

`build.py` automatically runs the NBT EVO ABI gate (`ARM`, `Version5 EABI`, `soft-float ABI`, 24-byte `pluginAppInfo` OBJECT, zero `__umodsi3`/`__udivsi3`) and produces:
* `out/qnx/nbtevo-aa-stage0.tar` — Stage-0 load-proof plugin (`libAAPlugin_stage0.so`)
* `out/qnx/nbtevo-aa-full.tar` — Full Android Auto plugin + daemon + display + audio + CLI

---

## Staged On-Car Bring-Up (`OPT_DEBUG` SSH)

1. **Probe your head unit (read-only, single SSH session):**
   ```bash
   ./scripts/probe_hu.sh <nbtevo-dev-ip>
   ```
2. **Stage 0 — Prove `HmiMain3D` loads `libAAPlugin.so` safely:**
   ```bash
   ./scripts/deploy_ssh.sh <nbtevo-dev-ip> stage0
   # After ~25s verify /tmp/aaplugin_loaded and /tmp/aaplugin_created exist
   ```
3. **Stage 1 — Deploy full Android Auto + your own `hu.crt` / `hu.key`:**
   ```bash
   ./scripts/deploy_ssh.sh <nbtevo-dev-ip> full /path/to/your/certs
   ```
4. **Rollback at any time (1 command, fully reversible):**
   ```bash
   ./scripts/rollback_ssh.sh <nbtevo-dev-ip>
   ```

### On-Car Items to Confirm

Following `nbt-evo-toolkit`'s evidence discipline ([docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) §3):
1. **Cross-compilation** with QNX SDP 6.5.0 and optionally carved `libAppFramework.A.so` + `libCoreFramework.A.so`.
2. **USB node path** — OMAP (`/dev/io-usb/io-usb`) vs. Jacinto (`/net/hu-jacinto/dev/io-usb/io-usb`); override via `usb_path.txt`.
3. **TI `libdce.so.1` ABI** — if BMW's build differs from GLSDK `VIDDEC3` structs, ship an ARMv7 `libopenh264.so` and set `decoder.txt` to `openh264`.
4. **GENIVI ILM layer ID / render order** — configure `ilm.txt` (`<screen_id> <layer_id> <surface_id>`).
5. **iDrive controller input** on non-touch screens — test `AAPlugin_terminalui.xml` or bridge CAN/DSI events into `nbtevo_aa_ctl`.
6. **USB Audio PCM devices** — BT Audio works out of the box; inspect `/dev/snd` and `/net/hu-jacinto/dev/snd` and set `audio.txt` for USB audio/mic.

---

## Optional Runtime Config (`/var/nbtevo_aa/`)

| File | Format / Purpose |
|---|---|
| `hu.crt`, `hu.key` | Your Android Auto head-unit PEM certificate & private key (required) |
| `screen_mode.txt` | `0`=1280×480 CID, `1`=1440×540 CID, `2`=800×480 Split, `3`=800×480 Compat |
| `video.txt` | `res_enum fps_enum margin_w margin_h dpi [topleft\|center]` |
| `geom.txt` | `sx sy sw sh dx dy dw dh` (custom crop & display rectangle) |
| `usb_path.txt` | Explicit QNX `io-usb` path (e.g. `/net/hu-jacinto/dev/io-usb/io-usb`) |
| `transport.txt` | `usb` (default), `tcp:IP:PORT`, or `tcp-listen:5277` (Wireless AA / ADB) |
| `decoder.txt` | `auto` (default: `dce`→`openh264`→`null`), `dce`, `openh264`, or `null` |
| `ilm.txt` | `screen_id layer_id surface_id` (default `0 43520 43521`) |
| `audio.txt` | `card media_dev voice_dev [mic_dev mic_voices mic_voice_idx]` |
| `driver.txt` | `left` (default) or `right` (RHD) |
| `gps.txt` | `off` to disable forwarding BMW `vehicle.location` |
| `touch.on`, `aaaudio.on`, `logs.on`, `autoconnect.on` | Feature switch flag files (toggled from the iDrive menu) |

---

## Repository Layout

```
src/plugin/    libAAPlugin.so (HMI plugin, Stage-0 loader proof, manifest, XML, i18n, SDK header)
src/daemon/    nbtevo_aa (transport + session orchestration)
src/core/      AA protocol core, mbedTLS config, USB/TCP transports, video/audio/mic rings
src/display/   nbtevo_aa_display + DCE / OpenH264 / null decoders + QNX Screen / host backends
src/audio/     nbtevo_aa_audio (QNX io-audio PCM)
src/common/    SHM IPC, lock-free rings, paths
tools/         build.py, nbtevo_aa_ctl, nbtevo_symbols.json, PSdZData preflight check
scripts/       probe_hu.sh, deploy_ssh.sh, rollback_ssh.sh
tests/         test_aa_protocol, test_display_pipeline, test_plugin_host
patches/       mbedtls-3.6.7-x509-utc-offset.patch
docs/          ARCHITECTURE.md
bmw-cic-mmi/   upstream submodule (AA reference implementation + mbedTLS 3.6.7)
nbt-evo-toolkit/ upstream submodule (NBT EVO ABI/RE documentation)
```

---

## License & Credits

* Port code: **PolyForm Noncommercial License 1.0.0** — see [LICENSE.md](LICENSE.md).
* Derived from **AAPlugin** (`bmw-cic-mmi/aa`) © 2026 josemalm32 (PolyForm Noncommercial 1.0.0).
* Built on **nbt-evo-toolkit** (MIT License).
* **mbedTLS 3.6.7** (Apache License 2.0), patched at build time via `patches/`.
* Full notices in [NOTICE.md](NOTICE.md). Not included: BMW firmware/OEM libraries, QNX SDP, Android Auto head-unit certificates.
