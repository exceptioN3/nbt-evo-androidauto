# Installation Guide (for Beginners) — NBT EVO Android Auto

This guide explains **step by step**, with no prior knowledge assumed, how to build, test, and install the project on your own BMW NBT EVO. If a term is unclear, see the [Glossary](#glossary).

> ⚠️ **Read this first**
> * Only use this on **your own car** (or with explicit permission).
> * **No** stock files on the car are modified or deleted — everything is installed as new files in its own folder. Still: **read everything first**, take your time, and don't do this while driving.
> * **Wireless Android Auto does not work yet** (see [README](README.md#wireless-android-auto)). Currently only **wired (USB)** works.
> * The QNX build and on-car installation have **not been tested yet** — this is a port that provably runs on a PC but still needs confirmation on a real head unit. You are a pioneer here.

---

## 1. What is this?

A plugin for the BMW infotainment head unit (**NBT EVO** with ID5/ID6) that shows **Android Auto** on the screen. The phone is connected via USB; the car displays Android Auto and forwards controls (iDrive) and audio.

**What you need (checklist):**

| You need | Why | Where to get it |
|---|---|---|
| A Linux PC (Ubuntu/Debian or similar) | Building and testing | — |
| `git`, `python3`, `gcc`, `g++` | Downloading and building | Package manager: `sudo apt install git python3 build-essential` |
| **QNX SDP 6.5.0** (only for the car build) | Translates the programs for the car (ARM/QNX) | BlackBerry QNX (free download after registration) |
| An **Android Auto certificate** (`hu.crt` + `hu.key`) | The phone uses it to verify the head unit is trusted | Not included in the project — see [Step 4](#4-get-a-certificate) |
| Your car with **SSH enabled** (IP address) | To copy files onto the car | Enable it with [nbt-evo-ssh-unlocker](https://github.com/Xayanix/nbt-evo-ssh-unlocker) (see below) |
| USB cable + Android phone with Android Auto | For testing | — |

**What you do NOT need:** BMW firmware, PSdZData, special cables, or a laptop inside the car.

---

## 2. Download the project

Open a terminal and type:

```bash
git clone --recursive https://github.com/exceptioN3/nbt-evo-androidauto.git
cd nbt-evo-androidauto
```

`--recursive` is important: it also downloads the two subprojects (`bmw-cic-mmi` with mbedTLS and `nbt-evo-toolkit`).

**Common mistake:** If you forgot `--recursive`, you'll later see "mbedTLS 3.6.7 not found". Just fix it with:

```bash
git submodule update --init --recursive
```

---

## 3. Test on your PC first (no car, no QNX needed)

This always works and shows whether everything builds and passes tests:

```bash
python3 tools/build.py --target host
```

At the end you must see:

```
PASS: test_aa_protocol
PASS: test_display_pipeline
PASS: test_plugin_host
```

If it looks like that, the code is fine. The first run takes 1–2 minutes (mbedTLS is compiled); later runs are faster.

---

## 4. Get a certificate

The phone rejects the connection if no valid head-unit certificate is present. The project cannot ship one for licensing reasons.

Create a folder, e.g.:

```bash
mkdir -p ~/aa-certs
```

It must contain **exactly two files**:

```
~/aa-certs/hu.crt   (certificate, PEM format, starts with -----BEGIN CERTIFICATE-----)
~/aa-certs/hu.key   (private key, PEM format, starts with -----BEGIN ... PRIVATE KEY-----)
```

**Where to get it:**
* You already have your own AA head-unit certificate → copy it in and rename it.
* You don't → the upstream project `bmw-cic-mmi` ships sample certificates in `bmw-cic-mmi/aa/certs/` (`AAHU.CRT`, `AAHU.KEY`). You can copy them for testing:

  ```bash
  cp bmw-cic-mmi/aa/certs/AAHU.CRT ~/aa-certs/hu.crt
  cp bmw-cic-mmi/aa/certs/AAHU.KEY ~/aa-certs/hu.key
  chmod 600 ~/aa-certs/hu.key
  ```

  (For your own testing only — these are third-party certificates.)

---

## 5. Build for the car (QNX SDP 6.5.0)

This step requires QNX SDP 6.5.0. After installing QNX SDP you'll have a file called `qnxsdp-env.sh` somewhere. In the terminal:

```bash
source /path/to/qnx650/qnxsdp-env.sh
python3 tools/build.py --target qnx
```

If everything works, two packages are created:

```
out/qnx/nbtevo-aa-stage0.tar   ← test plugin (only proves the car loads it)
out/qnx/nbtevo-aa-full.tar     ← the actual Android Auto
```

**Note:** The QNX build has never been run by the developer. If you see errors, that's expected — write down the error message. You can point `NBTEVO_CARVE=/path/to/your/carve/opt/hmi/ID5/lib` at real BMW libraries; without it, placeholder libraries are generated (link-only).

---

## 6. Prepare the car: find the IP address

**SSH must be enabled on your head unit.** If it isn't, you can enable it with [nbt-evo-ssh-unlocker](https://github.com/Xayanix/nbt-evo-ssh-unlocker) — follow the instructions in that repository.

Once SSH is enabled, your car must be reachable on the network and allow SSH (user `root`). Find the IP address e.g. in your router (Fritzbox → devices) or with:

```bash
ip neigh | grep -i 192.168
```

**Test the connection** (you'll be asked for a password or get in directly):

```bash
ssh -o HostKeyAlgorithms=+ssh-rsa root@<CAR-IP>
```

If that works, type `exit` to leave.

---

## 7. Read the car's details (read-only, changes nothing)

```bash
./scripts/probe_hu.sh <CAR-IP>
```

This creates a file `hu_probe_....txt` containing your car's USB paths, display layers, and audio devices. Keep it — useful if something doesn't work.

---

## 8. Stage 0: prove the plugin loads

```bash
./scripts/deploy_ssh.sh <CAR-IP> stage0
```

This copies the test plugin to the car and restarts the UI. **Wait about 30 seconds**, then check:

```bash
ssh -o HostKeyAlgorithms=+ssh-rsa root@<CAR-IP> \
  'ls -l /tmp/aaplugin_loaded /tmp/aaplugin_created'
```

If both files exist, Stage 0 succeeded. If not, see [Troubleshooting](#troubleshooting).

---

## 9. Stage 1: install Android Auto

```bash
./scripts/deploy_ssh.sh <CAR-IP> full ~/aa-certs
```

This copies the full program and your certificate (`hu.crt`/`hu.key` go to `/var/nbtevo_aa/`). The car restarts the UI. Wait ~30 seconds again.

**How to use it in the car:**
1. Open **Multimedia → Android Auto** in the iDrive menu.
2. Connect the phone via USB (the phone must have Android Auto installed/enabled).
3. After a few seconds Android Auto appears on the screen.

**Tip:** If the screen stays black, try `/var/nbtevo_aa/decoder.txt` containing `null` (test pattern) or `openh264` — see [README](README.md#optional-runtime-config-varnbtevo_aa).

---

## 10. Undo everything (rollback)

One command, any time:

```bash
./scripts/rollback_ssh.sh <CAR-IP>
```

This moves the plugin folder out of the active path and restarts the UI — the car is back to how it was.

---

## Troubleshooting

| Problem / message | Cause | Fix |
|---|---|---|
| `mbedTLS 3.6.7 not found` | Subprojects missing | `git submodule update --init --recursive` |
| `QNX SDP 6.5.0 not configured` | QNX environment not loaded | `source /path/to/qnx650/qnxsdp-env.sh` |
| `ntoarm-gcc not found` | Wrong QNX version / path | Check that QNX SDP 6.5.0 is installed |
| `hu.crt/hu.key missing` | Certificate missing on the car | `./scripts/deploy_ssh.sh <IP> full ~/aa-certs` |
| `Permission denied (publickey)` / SSH fails | SSH not enabled on the car | Enable SSH with [nbt-evo-ssh-unlocker](https://github.com/Xayanix/nbt-evo-ssh-unlocker), check IP |
| `Connection timed out` | Wrong IP / different network | Check IP in router, same Wi-Fi |
| Stage 0: `/tmp/aaplugin_loaded` missing | Plugin was not loaded | Inspect probe file; logs: `ssh root@<IP> 'sloginfo \| grep -i aa'` |
| Screen stays black | Decoder issue | Set `/var/nbtevo_aa/decoder.txt` → `null` (test pattern) or `openh264` |
| Phone won't connect | Invalid certificate or cable | Try another cable; verify certificate |
| No sound | Audio configuration | Default is Bluetooth audio (pair phone with car); otherwise `audio.txt` |
| Wireless doesn't work | Not implemented yet | USB cable only for now; details in README |

View logs:

```bash
ssh -o HostKeyAlgorithms=+ssh-rsa root@<CAR-IP> 'sloginfo | grep -i aa'
```

---

## Glossary

* **Head unit (HU)** – the car's radio/infotainment control unit (here: BMW NBT EVO).
* **SSH** – encrypted remote control via terminal; used to copy files onto the car.
* **IP address** – the car's "house number" on the network (e.g. `192.168.1.50`).
* **QNX SDP** – the development environment for QNX, the operating system running in the car. Needed to compile programs for the car.
* **Cross-build** – building programs on a Linux PC for a different device (ARM/QNX).
* **mbedTLS** – crypto library for the encrypted connection to the phone.
* **Stage 0 / Stage 1** – first a minimal test plugin (proves the car loads it), then the full program.
* **Rollback** – restore everything to its original state.
* **Tarball** – a `.tar` file (like a ZIP file), here the finished installation package.
