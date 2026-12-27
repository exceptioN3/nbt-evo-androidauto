#!/usr/bin/env python3
"""Universal installer for NBT EVO Android Auto (Linux / macOS / Windows).

Interactive menu if run without arguments, or scriptable via subcommands:
  check      Check prerequisites on this PC
  test       Build + run host tests (no QNX needed)
  build      Cross-build QNX packages (needs QNX SDP 6.5.0)
  probe      Read-only probe of the head unit over SSH
  stage0     Deploy Stage-0 load-proof plugin
  install    Deploy full Android Auto + certificate
  rollback   Remove the plugin from the head unit
  all        Guided: check -> test -> build -> stage0 -> install

Only the Python standard library is used. SSH is done with the system
OpenSSH client (built into Windows 10+, macOS and Linux).
"""
from __future__ import annotations

import argparse
import io
import os
import platform
import shutil
import subprocess
import sys
import tarfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
SSH_OPTS = [
    "-o", "HostKeyAlgorithms=+ssh-rsa",
    "-o", "StrictHostKeyChecking=accept-new",
    "-o", "ConnectTimeout=10",
]
DEFAULT_CERTS = Path.home() / "aa-certs"

PROBE_REMOTE = r'''
echo "=== UNAME / MOUNTS ==="
uname -a
mount
df -h 2>/dev/null || df
echo "=== HMI PATHS ==="
ls -ld /opt/hmi/data/ro /fs/sda0/opt/hmi/ID5/data/ro /fs/sda0/opt/hmi/ID5/data/ro/Plugins /fs/sda0/opt/hmi/ID5/data/ro/PluginsCoded 2>&1
ls -la /var /fs/sda1 2>&1
echo "=== QNET NODES ==="
ls -la /net 2>&1
echo "=== USB STACKS ==="
ls -la /dev/io-usb* /net/*/dev/io-usb* 2>&1
usb -v 2>&1 || true
echo "=== AUDIO DEVICES ==="
ls -la /dev/snd /net/*/dev/snd 2>&1
echo "=== LIBRARIES (OMAP) ==="
ls -la /usr/lib/libdce* /usr/lib/libscreen* /usr/lib/libilm* /usr/lib/libusbdi* /usr/lib/libasound* /opt/hmi/ID5/lib/libAppFramework* /opt/hmi/ID5/lib/libCoreFramework* /opt/hmi/ID5/lib/libdce* 2>&1
echo "=== GENIVI LAYER MANAGER ==="
/opt/sys/bin/LayerManagerControl get scene 2>&1 || true
/opt/sys/bin/LayerManagerControl get layers 2>&1 || true
/opt/sys/bin/LayerManagerControl get surfaces 2>&1 || true
echo "=== PROCESSES ==="
pidin -p HmiMain3D 2>&1 || true
pidin | grep -iE "usb|audio|screen|layer|dce|carplay|hmi" 2>&1 || true
'''

INSTALL_REMOTE = r'''
set -e
DEST="/fs/sda0/opt/hmi/ID5/data/ro/Plugins/AAPlugin"
mount -uw /fs/sda0
mkdir -p "$DEST" /var/nbtevo_aa
cp /tmp/aa_stage/* "$DEST/"
chmod 755 "$DEST/libAAPlugin.so"
for b in nbtevo_aa nbtevo_aa_display nbtevo_aa_audio nbtevo_aa_ctl; do
    [ -f "$DEST/$b" ] && chmod 755 "$DEST/$b"
done
sync
mount -ur /fs/sda0
ls -la "$DEST"
rm -rf /tmp/aa_stage
touch /tmp/aa_pre_reset
LD_LIBRARY_PATH=/opt/car/lib on -d /opt/car/bin/OnOffDSICommander appreset
'''

ROLLBACK_REMOTE = r'''
set -e
slay -f nbtevo_aa nbtevo_aa_display nbtevo_aa_audio 2>/dev/null || true
mount -uw /fs/sda0
PLUG="/fs/sda0/opt/hmi/ID5/data/ro/Plugins/AAPlugin"
OLD="/fs/sda0/opt/hmi/ID5/data/ro/AAPlugin.removed"
rm -rf "$OLD"
if [ -d "$PLUG" ]; then
    mv "$PLUG" "$OLD"
fi
sync
mount -ur /fs/sda0
LD_LIBRARY_PATH=/opt/car/lib on -d /opt/car/bin/OnOffDSICommander appreset
echo "Moved AAPlugin out of Plugins/ and triggered appreset."
'''


# ---------------------------------------------------------------- terminal ---
class C:
    on = sys.stdout.isatty() and os.environ.get("NO_COLOR") is None
    if os.name == "nt":
        try:
            import ctypes
            k = ctypes.windll.kernel32
            k.SetConsoleMode(k.GetStdHandle(-11), 7)
        except Exception:
            on = False
    R = "\033[0m" if on else ""
    B = "\033[1m" if on else ""
    G = "\033[32m" if on else ""
    Y = "\033[33m" if on else ""
    E = "\033[31m" if on else ""
    CY = "\033[36m" if on else ""


def say(msg=""):
    print(msg, flush=True)


def ok(msg):
    say(f"  {C.G}[ OK ]{C.R} {msg}")


def warn(msg):
    say(f"  {C.Y}[WARN]{C.R} {msg}")


def fail(msg):
    say(f"  {C.E}[FAIL]{C.R} {msg}")


def info(msg):
    say(f"  {C.CY}[INFO]{C.R} {msg}")


def banner():
    say()
    say(f"{C.B}NBT EVO Android Auto — Installer{C.R}")
    say(f"  OS: {platform.system()} {platform.release()} | Python {platform.python_version()}")
    say()


def ask(prompt, default=""):
    try:
        v = input(f"{prompt}{f' [{default}]' if default else ''}: ").strip()
    except (EOFError, KeyboardInterrupt):
        say()
        return default
    return v or default


def confirm(prompt):
    return ask(f"{prompt} (y/N)", "n").lower() in ("y", "yes", "j", "ja")


def run(cmd, **kw):
    return subprocess.run(cmd, **kw)


# ------------------------------------------------------------------ checks ---
def find_qnx():
    """Return (kind, path) for a QNX SDP environment, or None."""
    if os.environ.get("QNX_HOST") and os.environ.get("QNX_TARGET"):
        return ("env", "")
    for var in ("QNX_SDP_ENV", "QNX_ENV"):
        p = os.environ.get(var)
        if p and Path(p).is_file():
            return ("envfile", p)
    candidates = [
        Path("/opt/qnx650/qnxsdp-env.sh"),
        Path("/opt/qnx700/qnxsdp-env.sh"),
        Path.home() / "qnx650" / "qnxsdp-env.sh",
        Path("C:/qnx650/qnxsdp-env.bat"),
        Path("C:/qnx700/qnxsdp-env.bat"),
    ]
    for p in candidates:
        if p.is_file():
            return ("envfile", p)
    if shutil.which("ntoarm-gcc") or shutil.which("ntoarmv7-gcc"):
        return ("path", "")
    return None


def check_env(verbose=True):
    """Print a checklist and return True if the PC can at least deploy."""
    say(f"{C.B}Prerequisites{C.R}")
    if verbose:
        ok(f"Python {platform.python_version()}")
    else:
        say(f"  {C.G}[ OK ]{C.R} Python {platform.python_version()}")

    git = shutil.which("git")
    ssh = shutil.which("ssh")
    cc = shutil.which("gcc") or shutil.which("cc")
    cxx = shutil.which("g++") or shutil.which("c++")
    qnx = find_qnx()
    mbed = ROOT / "bmw-cic-mmi/aa/third_party/mbedtls/library/ssl_tls.c"
    have_sub = mbed.is_file()
    tarballs = (ROOT / "out/qnx/nbtevo-aa-full.tar").is_file()

    def line(good, label, hint=""):
        if good:
            ok(label)
        else:
            warn(f"{label} — {hint}" if hint else label)

    line(bool(git), "git found", "install git")
    line(bool(ssh), "ssh client found", "OpenSSH (built into Windows 10+, macOS, Linux)")
    line(bool(cc and cxx), "C compiler found (host build/tests)", "install gcc/g++ (Linux) or Xcode CLT (macOS)")
    line(have_sub, "submodules present", "run: git submodule update --init --recursive")
    line(bool(qnx), "QNX SDP 6.5.0 found", "needed only for --target qnx build")
    line(tarballs, "QNX packages already built", "run the QNX build first (or use prebuilt out/qnx/*.tar)")
    certs = DEFAULT_CERTS / "hu.crt"
    line(certs.is_file(), f"certificate in {DEFAULT_CERTS}", "put hu.crt + hu.key there (needed for install)")

    say()
    say("  Deploy/rollback work on any OS with an ssh client.")
    say("  Host tests need a C compiler. QNX cross-build needs QNX SDP 6.5.0 (Linux/Windows).")
    return bool(git or tarballs)


def ensure_submodules():
    mbed = ROOT / "bmw-cic-mmi/aa/third_party/mbedtls/library/ssl_tls.c"
    if mbed.is_file():
        return True
    say("Submodules missing — fetching (git submodule update --init --recursive)...")
    r = run(["git", "-C", str(ROOT), "submodule", "update", "--init", "--recursive"])
    return r.returncode == 0


# ------------------------------------------------------------------ actions ---
def do_test():
    say(f"\n{C.B}Host build + tests{C.R}")
    if not ensure_submodules():
        fail("could not fetch submodules")
        return False
    r = run([sys.executable, str(ROOT / "tools/build.py"), "--target", "host"])
    if r.returncode == 0:
        ok("host build + all tests passed")
        return True
    fail("host build/tests failed")
    return False


def do_build():
    say(f"\n{C.B}QNX cross-build{C.R}")
    if not ensure_submodules():
        fail("could not fetch submodules")
        return False
    qnx = find_qnx()
    if not qnx:
        fail("QNX SDP 6.5.0 not found")
        say("  Install QNX SDP 6.5.0, then either:")
        say("    - source /path/to/qnx650/qnxsdp-env.sh   (Linux/macOS shell), or")
        say("    - call C:\\qnx650\\qnxsdp-env.bat          (Windows), or")
        say("    - set QNX_SDP_ENV=/path/to/qnxsdp-env.sh")
        return False
    kind, path = qnx
    if kind == "envfile":
        if path.suffix.lower() == ".bat":
            cmd = ["cmd", "/c", f'call "{path}" && "{sys.executable}" "{ROOT / "tools/build.py"}" --target qnx']
        else:
            cmd = ["bash", "-c", f'source "{path}" && "{sys.executable}" "{ROOT / "tools/build.py"}" --target qnx']
    else:
        cmd = [sys.executable, str(ROOT / "tools/build.py"), "--target", "qnx"]
    r = run(cmd)
    if r.returncode == 0:
        ok("QNX packages built in out/qnx/")
        return True
    fail("QNX build failed")
    return False


def ssh_run(ip, remote, stdin_bytes=None):
    cmd = ["ssh"] + SSH_OPTS + [f"root@{ip}", remote]
    return run(cmd, input=stdin_bytes)


def do_probe(ip):
    say(f"\n{C.B}Probe head unit {ip} (read-only){C.R}")
    if not shutil.which("ssh"):
        fail("ssh client not found")
        return False
    r = ssh_run(ip, PROBE_REMOTE)
    out = ROOT / f"hu_probe_{time.strftime('%Y%m%d_%H%M%S')}.txt"
    out.write_bytes(r.stdout or b"")
    if r.returncode == 0:
        ok(f"saved probe output to {out.name}")
        return True
    fail(f"probe failed (ssh exit {r.returncode}) — check IP and SSH access")
    return False


def _tar_bytes(files):
    """files: list of (path, arcname). Returns tar bytes."""
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w") as tf:
        for p, arc in files:
            tf.add(str(p), arcname=arc)
    return buf.getvalue()


def _check_certs(certs_dir):
    certs_dir = Path(certs_dir).expanduser()
    crt, key = certs_dir / "hu.crt", certs_dir / "hu.key"
    if crt.is_file() and key.is_file():
        return certs_dir
    return None


def do_deploy(ip, mode, certs_dir=None):
    say(f"\n{C.B}Deploy {mode} to {ip}{C.R}")
    if not shutil.which("ssh"):
        fail("ssh client not found")
        return False
    name = "nbtevo-aa-stage0.tar" if mode == "stage0" else "nbtevo-aa-full.tar"
    tarball = ROOT / "out/qnx" / name
    if not tarball.is_file():
        fail(f"{tarball.relative_to(ROOT)} not found — run the QNX build first")
        return False

    if mode == "full":
        if certs_dir is None:
            certs_dir = DEFAULT_CERTS
        certs_dir = _check_certs(certs_dir)
        if not certs_dir:
            sample = ROOT / "bmw-cic-mmi/aa/certs"
            if (sample / "AAHU.CRT").is_file():
                say(f"  No hu.crt/hu.key in {DEFAULT_CERTS}.")
                if confirm(f"Copy sample certs from {sample.relative_to(ROOT)} for testing?"):
                    certs_dir = DEFAULT_CERTS
                    certs_dir.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(sample / "AAHU.CRT", certs_dir / "hu.crt")
                    shutil.copyfile(sample / "AAHU.KEY", certs_dir / "hu.key")
                    try:
                        os.chmod(certs_dir / "hu.key", 0o600)
                    except OSError:
                        pass
                    certs_dir = _check_certs(certs_dir)
            if not certs_dir:
                fail("hu.crt / hu.key missing — put them in ~/aa-certs (see INSTALL.md)")
                return False

    say("  1) Streaming package to car...")
    r = ssh_run(ip, "rm -rf /tmp/aa_stage && mkdir -p /tmp/aa_stage && cd /tmp/aa_stage && bsdtar -xf -",
                tarball.read_bytes())
    if r.returncode != 0:
        fail("upload failed — check IP, network and SSH access")
        return False

    if mode == "full":
        say("  2) Uploading hu.crt / hu.key...")
        data = _tar_bytes([(certs_dir / "hu.crt", "hu.crt"), (certs_dir / "hu.key", "hu.key")])
        r = ssh_run(ip, "mkdir -p /var/nbtevo_aa && cd /var/nbtevo_aa && bsdtar -xf - && chmod 600 hu.key", data)
        if r.returncode != 0:
            fail("certificate upload failed")
            return False

    say("  3) Installing files + restarting HMI...")
    r = ssh_run(ip, INSTALL_REMOTE)
    if r.returncode != 0:
        fail("remote install failed")
        return False
    ok(f"{mode} deployed. Wait ~30 s for the HMI to restart.")
    if mode == "stage0":
        say("  Verify with:")
        say(f"    ssh {' '.join(SSH_OPTS)} root@{ip} 'ls -l /tmp/aaplugin_loaded /tmp/aaplugin_created'")
    else:
        say("  In the car: Multimedia -> Android Auto -> Connect, then plug in the phone via USB.")
    return True


def do_rollback(ip):
    say(f"\n{C.B}Rollback on {ip}{C.R}")
    if not shutil.which("ssh"):
        fail("ssh client not found")
        return False
    r = ssh_run(ip, ROLLBACK_REMOTE)
    if r.returncode == 0:
        ok("plugin removed and HMI restarted")
        return True
    fail("rollback failed — check IP and SSH access")
    return False


# -------------------------------------------------------------------- menu ---
def menu():
    ip = ""
    while True:
        banner()
        say(f"{C.B}What do you want to do?{C.R}")
        say("  1) Check prerequisites")
        say("  2) Build + test on this PC (host)")
        say("  3) Build for the car (QNX)")
        say("  4) Probe head unit (read-only)")
        say("  5) Deploy Stage 0 (load test)")
        say("  6) Install full Android Auto")
        say("  7) Rollback")
        say("  0) Exit")
        say()
        choice = ask("Choice", "0")
        if choice == "0":
            return 0
        if choice == "1":
            check_env()
        elif choice == "2":
            do_test()
        elif choice == "3":
            do_build()
        elif choice in ("4", "5", "6", "7"):
            ip = ask("Head unit IP", ip)
            if not ip:
                continue
            if choice == "4":
                do_probe(ip)
            elif choice == "5":
                if confirm("Deploy Stage 0 now?"):
                    do_deploy(ip, "stage0")
            elif choice == "6":
                certs = ask("Certificate folder", str(DEFAULT_CERTS))
                if confirm("Install full Android Auto now?"):
                    do_deploy(ip, "full", certs)
            elif choice == "7":
                if confirm("Remove AAPlugin from the head unit?"):
                    do_rollback(ip)
        else:
            warn("Invalid choice")
        if choice != "1":
            ask("Press Enter to continue")


def main():
    ap = argparse.ArgumentParser(
        description="Universal installer for NBT EVO Android Auto (Linux/macOS/Windows)")
    ap.add_argument("command", nargs="?", default=None,
                    choices=("check", "test", "build", "probe", "stage0", "install", "rollback", "all"))
    ap.add_argument("--ip", help="head unit IP address")
    ap.add_argument("--certs", default=str(DEFAULT_CERTS), help="folder with hu.crt + hu.key")
    ap.add_argument("--yes", action="store_true", help="skip confirmations")
    args = ap.parse_args()

    if args.command is None:
        return menu()

    banner()
    if args.command == "check":
        return 0 if check_env() else 1
    if args.command == "test":
        return 0 if do_test() else 1
    if args.command == "build":
        return 0 if do_build() else 1

    ip = args.ip or ask("Head unit IP")
    if not ip:
        fail("no IP given (use --ip)")
        return 1
    if args.command == "probe":
        return 0 if do_probe(ip) else 1
    if args.command == "stage0":
        return 0 if do_deploy(ip, "stage0") else 1
    if args.command == "install":
        if not args.yes and not confirm("Install full Android Auto now?"):
            return 0
        return 0 if do_deploy(ip, "full", args.certs) else 1
    if args.command == "rollback":
        if not args.yes and not confirm("Remove AAPlugin from the head unit?"):
            return 0
        return 0 if do_rollback(ip) else 1
    if args.command == "all":
        if not check_env():
            return 1
        if not do_test():
            return 1
        if find_qnx() and not do_build():
            return 1
        if not do_deploy(ip, "stage0"):
            return 1
        if not args.yes and not confirm("Stage 0 deployed. Continue with full install?"):
            return 0
        return 0 if do_deploy(ip, "full", args.certs) else 1
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        say("\nAborted.")
        sys.exit(130)
