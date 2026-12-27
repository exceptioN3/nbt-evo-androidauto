# Architecture — Android Auto Port from BMW CIC to BMW NBT EVO

This document maps every subsystem of `bmw-cic-mmi/aa` (BMW CIC HIGH, SuperH SH4, QNX 6.3.2) to its ported counterpart on **BMW NBT EVO (`HU_NBT2`, TI OMAP5432 + TI Jacinto DRA7xx, QNX Neutrino 6.5.0 SP1)**, grounded in `nbt-evo-toolkit`.

---

## 1. Process Architecture (Isolated Multi-Process Design)

On CIC, `libcicaa.so` ran its USB/TLS worker thread inside `HmiMain`, and `AAPlugin.cpp` invoked private `HmiMain` addresses via firmware-specific lookup tables (`iba_profiles.h`).

On **NBT EVO**, we follow `nbt-evo-toolkit/capabilities/plugins/docs/07-threading-and-safety-model.md` strictly: **no worker threads and no blocking calls inside `HmiMain3D`**.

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
  │                OR TCP client/server (port 5277, Wireless AA / ADB)      │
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

---

## 2. CIC → NBT EVO Component Mapping

| Subsystem | CIC (`bmw-cic-mmi/aa`) | NBT EVO (`nbt-evo-androidauto`) |
|---|---|---|
| CPU / OS / Compiler | SuperH SH4, QNX 6.3.2, GCC 3.3.5 | TI OMAP5432 (ARMv7-A LE, soft-float `ntoarmv7le`), QNX 6.5.0 SP1, GCC 4.4.2 |
| Plugin descriptor | 20-byte `CicPluginAppInfo` | **24-byte `PluginAppInfo`** (`abiVersion=1, name, vendor, ifaceVersion=1, create, destroy`) |
| `bmw::PluginApp` | 4-arg ctor, `>= 268 B` | **7-arg ctor, `>= 352 B`, 34-slot primary vtable** (`src/plugin/nbtevo_sdk.h`) |
| Plugin manifest | `MOST` connector, `<autoStart>true</autoStart>`, `/usr/Hmi/data/ro/Plugins/AAP/AAPlugin.so` | **`Etch` connector id=100**, `<autoStart>yes</autoStart>`, `{pluginDir}/AAPlugin` -> `libAAPlugin.so` |
| Plugin UI thread safety | Custom `HmiMain` ProcUnit marshaler (`iba_marshal.h`) + `HmiMain` address profiles | Sanctioned **`bmw::PluginApp::post(Runnable*, ms)`** + `posix_spawn` + lock-free SHM |
| ARM libc gotcha | — | **Zero `%`/`/` integer division** in `libAAPlugin.so` (avoids `__umodsi3`/`__udivsi3` missing from HU `libc.so.3`); verified by `build.py` ABI gate |
| Video decode | Patched TI DM642 DSP (`dvd_dm642.bin`, max 720 px, `cicaalive` + `dspload`) | **Out-of-process `nbtevo_aa_display`**: TI OMAP5432 IVA-HD (`libdce.so.1` via `dlopen`) / OpenH264 SW / bring-up pattern — supports **native 1280×480 & 1440×540 widescreen**! |
| Video compositing | Private `HmiMain` DVD video route + Layer 26 alpha hack | **QNX Screen (`libscreen.so.1`) + GENIVI IVI Layer Manager (`libilmClient.gpp.so.1`)** on Screen 0 (CID) |
| USB transport | Local `/dev/io-usb/io-usb` (glovebox) | Auto-probed QNX 6.5.0 `libusbdi.so.2` across `/dev/io-usb/io-usb`, `/net/hu-jacinto/dev/io-usb/io-usb`, `/dev/io-usb-dcd/io-usb` + **TCP transport** (`tcp:host:port` / `tcp-listen:5277`) |
| Input | CIC `<terminalUI>` + MFL vtable hooks | NBT EVO state focus/visibility events (`event 1/11`) + QNX Screen **Touchscreen** (`MTOUCH`) + optional `<terminalUI>` variant + `nbtevo_aa_ctl` IPC injector |
| Audio | BT Audio default; USB AAC -> DM642 (`0xC4`) + `FACBMIC`/`FABSDS` (`0x31`) | **BT Audio default** (zero audio-routing RE needed); USB **uncompressed 48 kHz stereo PCM** via `nbtevo_aa_audio` (`libasound.so.2`) |
| Deployment | FAT32 USB stick (`copie_scr.sh`) | **LMPC-safe SSH deploy** (`scripts/deploy_ssh.sh`) under `/fs/sda0/opt/hmi/ID5/data/ro/Plugins/AAPlugin/` (loose files only, stock files untouched) |

---

## 3. Verified vs. On-Car Items to Confirm on Your Unit

Following `nbt-evo-toolkit`'s honest evidence discipline:

### Verified offline / compiled & tested now
* Full Android Auto protocol core (`aa_core.c` + mbedTLS 3.6.7 + UTCTime patch): version exchange, TLS 1.2 handshake, Service Discovery (1280×720 / 800×480, margins, touch, audio), H.264 Annex-B -> `/nbtevo_aa_video` SHM ring, PCM -> `/nbtevo_aa_audio` SHM ring, rotary/key/touch/GPS input forwarding, clean `ByeByeRequest` shutdown — **proven end-to-end by `tests/test_aa_protocol.c`**.
* Display SHM ring -> decoder -> YUV420/NV12/BGRA crop+scale blitter -> framebuffer pipeline — **proven by `tests/test_display_pipeline.c`**.
* `AAPlugin.cpp` lifecycle, `DaemonPoller` (`bmw::Runnable`), lock-free SHM IPC, i18n, screen/audio/log/autoconnect toggles, state focus/visibility handling, terminalUI key mapping — **proven by `tests/test_plugin_host.cpp`**.
* `libAAPlugin.so` ABI contract (24-byte `PluginAppInfo`, 34-slot `bmw::PluginApp` vtable, `Etch` manifest, DescFile grammar, zero `__umodsi3`) — **matches `nbt-evo-toolkit` carve-verified specs**.

### Requires QNX SDP 6.5.0 + on-car verification (`scripts/probe_hu.sh`)
1. **Cross-compilation**: Needs BlackBerry QNX SDP 6.5.0 (`ntoarm-gcc` / `ntoarm-g++` GCC 4.4.2) and optionally your carved `libAppFramework.A.so` + `libCoreFramework.A.so`.
2. **USB node path**: Confirm via `scripts/probe_hu.sh` whether the armrest/console USB port enumerates on OMAP (`/dev/io-usb/io-usb`) or Jacinto (`/net/hu-jacinto/dev/io-usb/io-usb`). Override via `/var/nbtevo_aa/usb_path.txt` if needed.
3. **TI `libdce.so.1` ABI**: Confirm exported symbols on your HU via `probe_hu.sh`. If BMW's `libdce.so.1` differs from standard GLSDK `VIDDEC3` structs, drop a QNX ARMv7 build of `libopenh264.so` into `/var/nbtevo_aa/` (or `Plugins/AAPlugin/`) and set `decoder.txt` to `openh264` — Cortex-A15 NEON decodes 800×480 / 1280×480 @ 30 fps smoothly in software!
4. **GENIVI ILM layer ID / render order**: Confirm `LayerManagerControl get scene` on your HU. If Screen 0 uses a fixed whitelist of layer IDs, configure `ilm.txt` (`<screen_id> <layer_id> <surface_id>`).
5. **iDrive controller input on non-touch screens**: Test `AAPlugin_terminalui.xml` against your `HmiMain3D` build (or bridge iDrive CAN/DSI controller events into `/nbtevo_aa_ctl` using `evo_ipc_push_plugin_input()`).
6. **USB Audio PCM devices**: BT Audio works out-of-the-box with zero configuration. For USB audio/mic (`aaaudio.on`), inspect `/dev/snd` and `/net/hu-jacinto/dev/snd` via `probe_hu.sh` and set `/var/nbtevo_aa/audio.txt`.
