<img src="assets/icon.svg" width="64" height="64" alt="">

# NBT EVO Android Auto (`HU_NBT2`)

> 📖 **New here? Start with the step-by-step installation tutorial: [INSTALL.md](INSTALL.md).**
> Your head unit needs SSH enabled first — use [nbt-evo-ssh-unlocker](https://github.com/Xayanix/nbt-evo-ssh-unlocker).

Native Android Auto port from [`bmw-cic-mmi/aa`](https://github.com/wdijahah/bmw-cic-mmi) (CIC HIGH, SH4 / QNX 6.3.2) to BMW NBT EVO (TI OMAP5432 ARMv7 + Jacinto, QNX 6.5.0 SP1, ID5/ID6), following [`nbt-evo-toolkit`](https://github.com/vandelayautollc/nbt-evo-toolkit).

> **Own vehicle only.** Ships no BMW binaries or keys — you supply QNX SDP 6.5.0 and optional carved framework libs. A sample AA certificate is bundled in `certs/` (`hu.crt`/`hu.key`); replace with your own if you have one. See [LICENSE.md](LICENSE.md) and [NOTICE.md](NOTICE.md).

## Status

| Area | State |
|---|---|
| AA protocol core, display pipeline, plugin lifecycle | ✅ Host tests pass |
| Linux host build (`--target host`) | ✅ Works |
| QNX cross-build (`--target qnx`, ABI gate, tarballs) | ⚠️ Implemented, not yet run (needs QNX SDP 6.5.0) |
| On-car bring-up (USB, `libdce`, ILM, iDrive, `/dev/snd`) | ⚠️ Not yet tested on a head unit |
| Wireless Android Auto | ⚠️ Partial — TCP transport only |

## Architecture

Isolated multi-process design — no threads or blocking calls in `HmiMain3D` ([docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)):

```
HmiMain3D ── libAAPlugin.so (UI thread, bmw::Runnable poller, SHM IPC)
                │ posix_spawn
                ▼
           nbtevo_aa (AA protocol: mbedTLS 3.6.7 TLS 1.2, channels 0–7)
                │ USB io-usb AOA  OR  TCP :5277
                ├── /nbtevo_aa_video ──► nbtevo_aa_display (DCE / OpenH264 / null, QNX Screen + ILM)
                └── /nbtevo_aa_audio ──► nbtevo_aa_audio (BT A2DP default, optional io-audio PCM)
```

* **`libAAPlugin.so`** ([src/plugin/AAPlugin.cpp](src/plugin/AAPlugin.cpp)) — UI-thread plugin, zero `pthread_create`, zero `__umodsi3`/`__udivsi3`, loose files under `Plugins/AAPlugin/`.
* **`nbtevo_aa`** ([src/daemon/nbtevo_aa.c](src/daemon/nbtevo_aa.c)) — protocol daemon over USB or TCP.
* **`nbtevo_aa_display`** ([src/display/nbtevo_aa_display.c](src/display/nbtevo_aa_display.c)) — 1280×480 / 1440×540 / 800×480 compositor, pluggable decoders, touch forwarding.
* **`nbtevo_aa_audio`** ([src/audio/nbtevo_aa_audio.c](src/audio/nbtevo_aa_audio.c)) — BT audio by default, optional USB PCM/mic.
* **`nbtevo_aa_ctl`** ([tools/nbtevo_aa_ctl.c](tools/nbtevo_aa_ctl.c)) — SSH CLI for status and input injection.

## Wireless Android Auto

Only the TCP transport exists (`tcp-listen:5277` / `tcp:IP:PORT` in [src/core/aa_tcp.c](src/core/aa_tcp.c)); the protocol core runs unchanged over it.

Missing for real wireless AA:
* Wi-Fi AP/hotspot, DHCP, IP setup
* mDNS/NSD (`_android-auto._tcp`) and Bluetooth credential handshake
* Test coverage — `aa_tcp.c` is compiled but not exercised by the test suite

## Installer

Universal interactive installer (Linux / macOS / Windows, Python 3 stdlib + `ssh`):

```bash
python3 installer.py          # or install.bat on Windows, install.command on macOS
```

Menu: prerequisites, host tests, QNX build, probe, Stage 0, full install, rollback. Also scriptable: `python3 installer.py <check|test|build|probe|stage0|install|rollback> --ip <CAR-IP> [--certs DIR] [--yes]`.

## Building

```bash
git clone --recursive https://github.com/exceptioN3/nbt-evo-androidauto.git
cd nbt-evo-androidauto

# Host build + tests (no QNX needed)
python3 tools/build.py --target host

# QNX cross-build (needs QNX SDP 6.5.0)
source /path/to/qnx650/qnxsdp-env.sh
python3 tools/build.py --target qnx
```

QNX outputs: `out/qnx/nbtevo-aa-stage0.tar` (load proof) and `out/qnx/nbtevo-aa-full.tar`. Optional `NBTEVO_CARVE=/path/to/opt/hmi/ID5/lib`; otherwise link-only stubs from [tools/nbtevo_symbols.json](tools/nbtevo_symbols.json).

## On-Car Deploy

```bash
./scripts/probe_hu.sh <hu-ip>                       # read-only probe
./scripts/deploy_ssh.sh <hu-ip> stage0              # verify /tmp/aaplugin_loaded + /tmp/aaplugin_created after ~30s
./scripts/deploy_ssh.sh <hu-ip> full certs          # full install + bundled hu.crt/hu.key
./scripts/rollback_ssh.sh <hu-ip>                   # undo
```

On-car items to confirm: USB node path (OMAP vs. Jacinto), `libdce.so.1` ABI, ILM layer IDs, iDrive input, `/dev/snd`. Details in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) §3.

## Runtime Config (`/var/nbtevo_aa/`)

| File | Purpose |
|---|---|
| `hu.crt`, `hu.key` | AA head-unit certificate + key (bundled sample; required) |
| `screen_mode.txt` | `0`=1280×480, `1`=1440×540, `2`=800×480 Split, `3`=800×480 Compat |
| `video.txt` | `res_enum fps_enum margin_w margin_h dpi [topleft\|center]` |
| `geom.txt` | `sx sy sw sh dx dy dw dh` |
| `usb_path.txt` | Explicit QNX `io-usb` path |
| `transport.txt` | `usb` (default), `tcp:IP:PORT`, `tcp-listen:5277` |
| `decoder.txt` | `auto` (default), `dce`, `openh264`, `null` |
| `ilm.txt` | `screen_id layer_id surface_id` (default `0 43520 43521`) |
| `audio.txt` | `card media_dev voice_dev [mic_dev mic_voices mic_voice_idx]` |
| `driver.txt` | `left` (default) or `right` |
| `gps.txt` | `off` disables GPS forwarding |
| `touch.on`, `aaaudio.on`, `logs.on`, `autoconnect.on` | Feature flags (iDrive menu) |

## Layout

```
src/plugin/   libAAPlugin.so, manifest, XML, i18n, SDK header
src/daemon/   nbtevo_aa
src/core/     AA protocol, transports, video/audio/mic rings
src/display/  nbtevo_aa_display + decoders + screen backends
src/audio/    nbtevo_aa_audio
src/common/   SHM IPC, rings, paths
tools/        build.py, nbtevo_aa_ctl, symbol list, PSdZData check
scripts/      probe_hu.sh, deploy_ssh.sh, rollback_ssh.sh
tests/        test_aa_protocol, test_display_pipeline, test_plugin_host
patches/      mbedtls-3.6.7-x509-utc-offset.patch
docs/         ARCHITECTURE.md
bmw-cic-mmi/  submodule (upstream AA + mbedTLS 3.6.7)
nbt-evo-toolkit/ submodule (NBT EVO ABI docs)
```

## License & Credits

PolyForm Noncommercial 1.0.0 ([LICENSE.md](LICENSE.md)). Derived from AAPlugin (`bmw-cic-mmi/aa`) © 2026 josemalm32; built on nbt-evo-toolkit (MIT); mbedTLS 3.6.7 (Apache 2.0). Full notices: [NOTICE.md](NOTICE.md).
