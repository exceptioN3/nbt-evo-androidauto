# Installation Guide — NBT EVO Android Auto

Step-by-step setup for beginners.

> ⚠️ **Before you start**
> * Own car only. No stock files are modified; everything goes into its own folder.
> * **Wireless AA does not work yet** — USB only.
> * QNX build and on-car install are **untested** so far.
> * **SSH must be enabled on your head unit** — use [nbt-evo-ssh-unlocker](https://github.com/Xayanix/nbt-evo-ssh-unlocker).
> * A working sample certificate is **bundled** in `certs/` (`hu.crt` + `hu.key`) — no setup needed. You can replace it with your own.

## Quick start: the installer (Linux / macOS / Windows)

A universal interactive installer is included (Python 3 stdlib + system `ssh`):

```bash
python3 installer.py          # Linux / macOS
install.command               # macOS (double-click)
install.bat                   # Windows
```

It offers: check prerequisites, host test, QNX build, probe, Stage 0, full install, rollback.
Scriptable too: `python3 installer.py check|test|build|probe|stage0|install|rollback --ip <CAR-IP> [--certs DIR] [--yes]`. Certificates are bundled in `certs/`.

Deploy/rollback work on all three OSes; host tests need a C compiler; the QNX cross-build needs QNX SDP 6.5.0 (Linux/Windows).

## What you need

* Linux PC with `git`, `python3`, `gcc`, `g++` (`sudo apt install git python3 build-essential`)
* **QNX SDP 6.5.0** (for the car build)
* Android Auto certificate — bundled in `certs/` (optional: your own `hu.crt` + `hu.key`)
* Car with SSH enabled + its IP address
* USB cable + Android phone with Android Auto

## 1. Clone

```bash
git clone --recursive https://github.com/exceptioN3/nbt-evo-androidauto.git
cd nbt-evo-androidauto
```

Forgot `--recursive`? Run `git submodule update --init --recursive`.

## 2. Test on PC

```bash
python3 tools/build.py --target host
```

Must end with `PASS` for `test_aa_protocol`, `test_display_pipeline`, `test_plugin_host`.

## 3. Certificate

Nothing to do — `certs/hu.crt` and `certs/hu.key` are bundled and picked up automatically.

Want to use your own instead? Put `hu.crt` + `hu.key` in `~/aa-certs/` and pass `--certs ~/aa-certs` (or use the installer menu).

## 4. Build for the car

```bash
source /path/to/qnx650/qnxsdp-env.sh
python3 tools/build.py --target qnx
```

Produces `out/qnx/nbtevo-aa-stage0.tar` and `out/qnx/nbtevo-aa-full.tar`. Optional: `NBTEVO_CARVE=/path/to/opt/hmi/ID5/lib`.

## 5. Connect to the car

Enable SSH first via [nbt-evo-ssh-unlocker](https://github.com/Xayanix/nbt-evo-ssh-unlocker) if needed. Find the car's IP in your router, then:

```bash
ssh -o HostKeyAlgorithms=+ssh-rsa root@<CAR-IP>   # test, then exit
./scripts/probe_hu.sh <CAR-IP>                    # read-only, saves hu_probe_*.txt
```

## 6. Stage 0 — load test

```bash
./scripts/deploy_ssh.sh <CAR-IP> stage0
```

Wait ~30 s, then verify:

```bash
ssh -o HostKeyAlgorithms=+ssh-rsa root@<CAR-IP> 'ls -l /tmp/aaplugin_loaded /tmp/aaplugin_created'
```

Both files must exist.

## 7. Stage 1 — install

```bash
./scripts/deploy_ssh.sh <CAR-IP> full certs
```

Wait ~30 s. In the car: **Multimedia → Android Auto**, plug in phone via USB.

Black screen? Set `/var/nbtevo_aa/decoder.txt` to `null` (test pattern) or `openh264`.

## 8. Rollback

```bash
./scripts/rollback_ssh.sh <CAR-IP>
```

## Troubleshooting

| Problem | Fix |
|---|---|
| `mbedTLS 3.6.7 not found` | `git submodule update --init --recursive` |
| `QNX SDP 6.5.0 not configured` | `source /path/to/qnx650/qnxsdp-env.sh` |
| `ntoarm-gcc not found` | Check QNX SDP 6.5.0 installation |
| `hu.crt/hu.key missing` | `./scripts/deploy_ssh.sh <IP> full certs` (or `python3 installer.py install --ip <IP>`) |
| SSH fails | Enable SSH via [nbt-evo-ssh-unlocker](https://github.com/Xayanix/nbt-evo-ssh-unlocker), check IP |
| `Connection timed out` | Wrong IP / different network |
| Stage 0 files missing | Check logs: `ssh root@<IP> 'sloginfo \| grep -i aa'` |
| Black screen | `decoder.txt` → `null` or `openh264` |
| Phone won't connect | Try another cable; verify certificate |
| No sound | Default is Bluetooth audio — pair phone with car |
| Wireless doesn't work | Not implemented yet — USB only |

Logs:

```bash
ssh -o HostKeyAlgorithms=+ssh-rsa root@<CAR-IP> 'sloginfo | grep -i aa'
```
