#!/usr/bin/env python3
"""Unified build system for NBT EVO Android Auto (QNX 6.5.0 ARMv7 + Linux host).

Targets:
  --target host   Build daemon, display, audio, CLI ctl, and full automated test suite
                  on Linux using native gcc/g++ + mbedTLS 3.6.7 (no QNX SDP required).
  --target qnx    Cross-build for BMW NBT EVO (QNX Neutrino 6.5.0 SP1, ARMv7-A LE,
                  EABI5 soft-float AAPCS, GCC 4.4.2):
                    - libAAPlugin_stage0.so  (Stage-0 loader proof)
                    - libAAPlugin.so         (Full HMI RA plugin)
                    - nbtevo_aa              (AA USB/TCP + TLS protocol daemon)
                    - nbtevo_aa_display      (QNX Screen + GENIVI ILM + DCE/OpenH264/Null)
                    - nbtevo_aa_audio        (QNX io-audio PCM playback)
                    - nbtevo_aa_ctl          (SSH CLI diagnostics & input injector)
                  Runs the nbt-evo-toolkit ABI gate checks (EABI5 soft-float, 24-byte
                  pluginAppInfo, zero __umodsi3/__udivsi3) and packages deployable
                  tarballs in out/qnx/.

Environment variables (QNX target):
  QNX_HOST        Path to QNX SDP 6.5.0 host dir (e.g. /opt/qnx650/host/linux/x86)
  QNX_TARGET      Path to QNX SDP 6.5.0 target dir (e.g. /opt/qnx650/target/qnx6)
  NBTEVO_CARVE    Optional: extracted NBT EVO HMI tree containing opt/hmi/ID5/lib/
                  (if unset, link-only ARM stubs are synthesized from tools/nbtevo_symbols.json)
  MBEDTLS_DIR     Default: bmw-cic-mmi/aa/third_party/mbedtls (v3.6.7)
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC  = ROOT / "src"
DEFAULT_MBEDTLS = ROOT / "bmw-cic-mmi/aa/third_party/mbedtls"


def run_cmd(cmd, env=None, quiet=False):
    r = subprocess.run([str(c) for c in cmd], env=env, capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit(f"FAILED: {' '.join(str(c) for c in cmd)}\n{r.stdout}{r.stderr}")
    if r.stderr and not quiet:
        print(r.stderr, end="")
    return r.stdout


def apply_patch(text, patch):
    hunks, cur = [], None
    for line in patch.splitlines():
        if line.startswith("@@"):
            cur = ([], [])
            hunks.append(cur)
        elif cur is not None and line[:1] in (" ", "-", "+", ""):
            tag, body = (line[:1] or " "), line[1:]
            if tag in " -":
                cur[0].append(body)
            if tag in " +":
                cur[1].append(body)
    for old, new in hunks:
        o, n = "\n".join(old) + "\n", "\n".join(new) + "\n"
        if text.count(o) != 1:
            raise SystemExit("mbedTLS patch failed to apply (expected mbedTLS v3.6.7)")
        text = text.replace(o, n)
    return text


def prepare_patched_mbedtls(build_dir, mbedtls_dir):
    out = {}
    for pf in sorted((ROOT / "patches").glob("mbedtls-*.patch")):
        patch = pf.read_text()
        rel = patch.splitlines()[0].split()[1][2:]
        src = (mbedtls_dir / rel).read_bytes().decode("latin-1").replace("\r\n", "\n")
        dst = build_dir / "patched" / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(apply_patch(src, patch).encode("latin-1"))
        out[Path(rel).name] = dst
    return out


def compile_mbedtls(cc, base_flags, build_dir, mbedtls_dir, env):
    obj_dir = build_dir / "mbedtls_obj"
    obj_dir.mkdir(parents=True, exist_ok=True)
    patched = prepare_patched_mbedtls(build_dir, mbedtls_dir)
    cfg_mtime = (SRC / "core/aa_config.h").stat().st_mtime
    inc = [
        "-I" + str(SRC / "core"),
        "-I" + str(mbedtls_dir / "include"),
        "-I" + str(mbedtls_dir / "library"),
    ]
    flags = base_flags + ["-DMBEDTLS_CONFIG_FILE=<aa_config.h>"] + inc
    objs = []
    for f in sorted((mbedtls_dir / "library").glob("*.c")):
        if f.name in ("net_sockets.c", "timing.c"):
            continue
        src = patched.get(f.name, f)
        o = obj_dir / (f.stem + ".o")
        if not o.exists() or o.stat().st_mtime < max(src.stat().st_mtime, cfg_mtime):
            run_cmd([cc] + flags + ["-c", src, "-o", o], env=env, quiet=True)
        objs.append(o)
    return objs


def check_utf8_no_bom(path):
    raw = path.read_bytes()
    if raw.startswith(b"\xef\xbb\xbf"):
        raise SystemExit(f"{path}: contains UTF-8 BOM; save without BOM")
    raw.decode("utf-8")


def build_host(out_root, mbedtls_dir, run_tests):
    b = out_root / "host"
    b.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get("CC", "gcc")
    cxx = os.environ.get("CXX", "g++")
    env = os.environ.copy()

    cflags = ["-std=gnu99", "-O2", "-Wall", "-Wextra", "-DEVO_HOST_TEST"]
    inc = [
        "-I" + str(SRC / "common"),
        "-I" + str(SRC / "core"),
        "-I" + str(SRC / "display"),
        "-I" + str(mbedtls_dir / "include"),
        "-I" + str(mbedtls_dir / "library"),
    ]

    print("[host] Compiling mbedTLS 3.6.7 (patched copy)...")
    mbed_objs = compile_mbedtls(cc, ["-std=gnu99", "-O2", "-DEVO_HOST_TEST"], b, mbedtls_dir, env)

    core_srcs = [
        SRC / "core/aa_core.c",
        SRC / "core/aa_video.c",
        SRC / "core/aa_usb_qnx.c",
        SRC / "core/aa_tcp.c",
    ]
    core_objs = []
    for f in core_srcs:
        o = b / (f.stem + ".o")
        run_cmd([cc] + cflags + ["-DMBEDTLS_CONFIG_FILE=<aa_config.h>"] + inc + ["-c", f, "-o", o], env=env)
        core_objs.append(o)

    print("[host] Linking nbtevo_aa daemon...")
    daemon_o = b / "nbtevo_aa.o"
    run_cmd([cc] + cflags + inc + ["-c", SRC / "daemon/nbtevo_aa.c", "-o", daemon_o], env=env)
    run_cmd([cc, "-o", b / "nbtevo_aa", daemon_o] + core_objs + mbed_objs + ["-lpthread", "-lrt"], env=env)

    print("[host] Linking nbtevo_aa_display...")
    disp_srcs = [
        SRC / "display/dec_dce.c",
        SRC / "display/dec_openh264.c",
        SRC / "display/dec_null.c",
        SRC / "display/evo_screen_host.c",
        SRC / "display/nbtevo_aa_display.c",
    ]
    disp_objs = []
    for f in disp_srcs:
        o = b / (f.stem + ".o")
        run_cmd([cc] + cflags + inc + ["-c", f, "-o", o], env=env)
        disp_objs.append(o)
    run_cmd([cc, "-o", b / "nbtevo_aa_display"] + disp_objs + ["-ldl", "-lrt", "-lpthread"], env=env)

    print("[host] Linking nbtevo_aa_audio & nbtevo_aa_ctl...")
    run_cmd([cc] + cflags + inc + [SRC / "audio/nbtevo_aa_audio.c", "-o", b / "nbtevo_aa_audio", "-lrt", "-lpthread"], env=env)
    run_cmd([cc] + cflags + inc + [ROOT / "tools/nbtevo_aa_ctl.c", "-o", b / "nbtevo_aa_ctl", "-lrt"], env=env)

    check_utf8_no_bom(SRC / "plugin/aa_i18n.h")

    # Build automated host test binaries
    print("[host] Building test suite...")
    test_proto = b / "test_aa_protocol"
    run_cmd([cc] + cflags + ["-DMBEDTLS_CONFIG_FILE=<aa_config.h>"] + inc +
            [ROOT / "tests/test_aa_protocol.c"] + core_objs + mbed_objs +
            ["-o", test_proto, "-lpthread", "-lrt"], env=env)

    test_disp = b / "test_display_pipeline"
    run_cmd([cc] + cflags + inc +
            [ROOT / "tests/test_display_pipeline.c",
             b / "dec_null.o", b / "evo_screen_host.o", b / "aa_video.o",
             "-o", test_disp, "-lrt", "-lpthread"], env=env)

    test_plug = b / "test_plugin_host"
    run_cmd([cxx, "-O2", "-Wall", "-Wextra", "-fno-strict-aliasing", "-fno-exceptions",
             "-DEVO_HOST_TEST", "-I" + str(SRC / "common"), "-I" + str(SRC / "plugin"),
             ROOT / "tests/test_plugin_host.cpp", "-o", test_plug, "-ldl", "-lrt"], env=env)

    print("[host] Build succeeded:", b)
    if run_tests:
        for t in (test_proto, test_disp, test_plug):
            print(f"\n=== Running {t.name} ===")
            out = run_cmd([t], env=env)
            print(out, end="")


def make_arm_stub_lib(as_bin, ld_bin, stub_dir, soname, symbols, env):
    s_file = stub_dir / (soname + ".S")
    o_file = stub_dir / (soname + ".o")
    so_file = stub_dir / soname
    lines = [".syntax unified", ".arm", ".text", ".align 2"]
    for sym in sorted(symbols):
        if sym.startswith("_ZTV") or sym.startswith("_ZTI"):
            lines += [f".data", f".align 2", f".global {sym}", f".type {sym}, %object", f"{sym}:", "  .space 160", ".text"]
        else:
            lines += [f".global {sym}", f".type {sym}, %function", f"{sym}:", "  bx lr"]
    s_file.write_text("\n".join(lines) + "\n")
    run_cmd([as_bin, "-EL", "-march=armv7-a", "-mfpu=vfpv3", "-mfloat-abi=soft", "-o", o_file, s_file], env=env)
    run_cmd([ld_bin, "-EL", "-shared", "-soname", soname, "-o", so_file, o_file], env=env)
    return so_file


def verify_qnx_elf(elf_path, readelf_bin, nm_bin, is_plugin=False, env=None):
    hdr = run_cmd([readelf_bin, "-h", elf_path], env=env)
    if "ARM" not in hdr or "Version5 EABI" not in hdr or "soft-float ABI" not in hdr:
        raise SystemExit(f"ABI GATE FAILED on {elf_path}:\n{hdr}")
    if is_plugin:
        syms = run_cmd([readelf_bin, "-sW", elf_path], env=env)
        if "pluginAppInfo" not in syms or " 24 OBJECT " not in syms:
            raise SystemExit(f"ABI GATE FAILED: {elf_path} missing 24-byte OBJECT pluginAppInfo")
        undef = run_cmd([nm_bin, "-u", elf_path], env=env)
        for bad in ("__umodsi3", "__udivsi3", "__modsi3", "__divsi3", "__aeabi_uidiv", "__aeabi_idiv"):
            if bad in undef:
                raise SystemExit(f"ABI GATE FAILED: {elf_path} references {bad} (absent in HU libc.so.3!)")
    print(f"  [ABI OK] {elf_path.name}")


def build_qnx(out_root, mbedtls_dir, with_asound):
    qnx_host = os.environ.get("QNX_HOST")
    qnx_target = os.environ.get("QNX_TARGET")
    if not qnx_host or not qnx_target:
        raise SystemExit(
            "QNX SDP 6.5.0 not configured. Source qnxsdp-env.sh or set QNX_HOST and QNX_TARGET.\n"
            "Example:\n"
            "  export QNX_HOST=/opt/qnx650/host/linux/x86\n"
            "  export QNX_TARGET=/opt/qnx650/target/qnx6\n"
            "  python3 tools/build.py --target qnx"
        )

    env = os.environ.copy()
    qbin = Path(qnx_host) / "usr/bin"
    env["PATH"] = str(qbin) + os.pathsep + env.get("PATH", "")

    cc      = shutil.which("ntoarm-gcc", path=env["PATH"]) or shutil.which("ntoarmv7-gcc", path=env["PATH"])
    cxx     = shutil.which("ntoarm-g++", path=env["PATH"]) or shutil.which("ntoarmv7-g++", path=env["PATH"])
    as_bin  = shutil.which("ntoarm-as", path=env["PATH"])  or shutil.which("ntoarmv7-as", path=env["PATH"])
    ld_bin  = shutil.which("ntoarm-ld", path=env["PATH"])  or shutil.which("ntoarmv7-ld", path=env["PATH"])
    readelf = shutil.which("ntoarm-readelf", path=env["PATH"]) or shutil.which("readelf")
    nm_bin  = shutil.which("ntoarm-nm", path=env["PATH"])      or shutil.which("nm")
    strip   = shutil.which("ntoarm-strip", path=env["PATH"])

    if not cc or not cxx:
        raise SystemExit(f"ntoarm-gcc / ntoarm-g++ not found in {qbin}")

    b = out_root / "qnx"
    b.mkdir(parents=True, exist_ok=True)
    stubs = b / "stubs"
    stubs.mkdir(exist_ok=True)

    # Resolve libAppFramework.A.so & libCoreFramework.A.so (real carve or link-only stubs)
    carve = os.environ.get("NBTEVO_CARVE", "")
    fw_libs = []
    if carve:
        c_lib = Path(carve) / "opt/hmi/ID5/lib"
        if not c_lib.exists():
            c_lib = Path(carve)
        for name in ("libAppFramework.A.so", "libCoreFramework.A.so"):
            p = c_lib / name
            if not p.exists():
                raise SystemExit(f"NBTEVO_CARVE set but {p} not found")
            fw_libs.append(p)
        print(f"[qnx] Linking plugin against carved OEM framework libs in {c_lib}")
    else:
        print("[qnx] NBTEVO_CARVE not set -> generating ARMv7 link-only stubs from tools/nbtevo_symbols.json")
        spec = json.loads((ROOT / "tools/nbtevo_symbols.json").read_text())
        for lib in spec["libraries"]:
            fw_libs.append(make_arm_stub_lib(as_bin, ld_bin, stubs, lib["soname"], lib["symbols"], env))

    arm_cflags = [
        "-march=armv7-a", "-mfloat-abi=soft", "-std=gnu99", "-D_QNX_SOURCE",
        "-O2", "-Wall", "-Wextra",
    ]
    if with_asound:
        arm_cflags.append("-DEVO_HAVE_ASOUND")

    inc = [
        "-I" + str(SRC / "common"),
        "-I" + str(SRC / "core"),
        "-I" + str(SRC / "display"),
        "-I" + str(mbedtls_dir / "include"),
        "-I" + str(mbedtls_dir / "library"),
    ]

    check_utf8_no_bom(SRC / "plugin/aa_i18n.h")

    print("[qnx] Compiling mbedTLS 3.6.7 for ARMv7 QNX 6.5.0...")
    mbed_objs = compile_mbedtls(cc, ["-march=armv7-a", "-mfloat-abi=soft", "-std=gnu99", "-D_QNX_SOURCE", "-O2"], b, mbedtls_dir, env)

    print("[qnx] Building nbtevo_aa daemon...")
    core_objs = []
    for f in (SRC / "core/aa_core.c", SRC / "core/aa_video.c", SRC / "core/aa_usb_qnx.c", SRC / "core/aa_tcp.c"):
        o = b / (f.stem + ".o")
        run_cmd([cc] + arm_cflags + ["-DMBEDTLS_CONFIG_FILE=<aa_config.h>"] + inc + ["-c", f, "-o", o], env=env)
        core_objs.append(o)
    daemon_o = b / "nbtevo_aa.o"
    run_cmd([cc] + arm_cflags + inc + ["-c", SRC / "daemon/nbtevo_aa.c", "-o", daemon_o], env=env)
    daemon_libs = ["-lusbdi", "-lsocket"] + (["-lasound"] if with_asound else [])
    run_cmd([cc, "-march=armv7-a", "-mfloat-abi=soft", "-o", b / "nbtevo_aa", daemon_o] + core_objs + mbed_objs + daemon_libs, env=env)

    print("[qnx] Building nbtevo_aa_display...")
    disp_objs = []
    for f in (SRC / "display/dec_dce.c", SRC / "display/dec_openh264.c", SRC / "display/dec_null.c",
              SRC / "display/evo_screen_qnx.c", SRC / "display/nbtevo_aa_display.c"):
        o = b / (f.stem + ".o")
        run_cmd([cc] + arm_cflags + inc + ["-c", f, "-o", o], env=env)
        disp_objs.append(o)
    run_cmd([cc, "-march=armv7-a", "-mfloat-abi=soft", "-o", b / "nbtevo_aa_display"] + disp_objs + ["-lscreen"], env=env)

    print("[qnx] Building nbtevo_aa_audio & nbtevo_aa_ctl...")
    aud_libs = ["-lasound"] if with_asound else []
    run_cmd([cc] + arm_cflags + inc + [SRC / "audio/nbtevo_aa_audio.c", "-o", b / "nbtevo_aa_audio"] + aud_libs, env=env)
    run_cmd([cc] + arm_cflags + inc + [ROOT / "tools/nbtevo_aa_ctl.c", "-o", b / "nbtevo_aa_ctl"], env=env)

    print("[qnx] Building libAAPlugin_stage0.so & libAAPlugin.so (exact NBT EVO C++ ABI)...")
    plug_cxxflags = [
        "-march=armv7-a", "-mfloat-abi=soft", "-shared", "-fPIC", "-O2",
        "-fno-strict-aliasing", "-Wall", "-Wextra", "-fno-exceptions",
        "-D_QNX_SOURCE", "-I" + str(SRC / "common"), "-I" + str(SRC / "plugin"),
    ]
    plug_ldflags = ["-Wl,--allow-shlib-undefined", "-Wl,-soname,libAAPlugin.so"]
    run_cmd([cxx] + plug_cxxflags + [SRC / "plugin/AAPlugin_stage0.cpp"] + fw_libs + plug_ldflags + ["-o", b / "libAAPlugin_stage0.so"], env=env)
    run_cmd([cxx] + plug_cxxflags + [SRC / "plugin/AAPlugin.cpp"] + fw_libs + plug_ldflags + ["-o", b / "libAAPlugin.so"], env=env)

    if strip:
        for f in ("nbtevo_aa", "nbtevo_aa_display", "nbtevo_aa_audio", "nbtevo_aa_ctl"):
            run_cmd([strip, b / f], env=env)

    print("[qnx] Running NBT EVO ABI gate verification...")
    verify_qnx_elf(b / "libAAPlugin_stage0.so", readelf, nm_bin, is_plugin=True, env=env)
    verify_qnx_elf(b / "libAAPlugin.so",        readelf, nm_bin, is_plugin=True, env=env)
    for f in ("nbtevo_aa", "nbtevo_aa_display", "nbtevo_aa_audio", "nbtevo_aa_ctl"):
        verify_qnx_elf(b / f, readelf, nm_bin, is_plugin=False, env=env)

    # Package Stage-0 and Full tarballs ready for scripts/deploy_ssh.sh
    stage0_tar = b / "nbtevo-aa-stage0.tar"
    with tarfile.open(stage0_tar, "w") as tf:
        tf.add(b / "libAAPlugin_stage0.so", arcname="libAAPlugin.so")
        tf.add(SRC / "plugin/AAPlugin.manifest", arcname="AAPlugin.manifest")
        tf.add(SRC / "plugin/AAPlugin.xml", arcname="AAPlugin.xml")

    full_tar = b / "nbtevo-aa-full.tar"
    with tarfile.open(full_tar, "w") as tf:
        tf.add(b / "libAAPlugin.so", arcname="libAAPlugin.so")
        tf.add(SRC / "plugin/AAPlugin.manifest", arcname="AAPlugin.manifest")
        tf.add(SRC / "plugin/AAPlugin.xml", arcname="AAPlugin.xml")
        tf.add(SRC / "plugin/AAPlugin_terminalui.xml", arcname="AAPlugin_terminalui.xml")
        for f in ("nbtevo_aa", "nbtevo_aa_display", "nbtevo_aa_audio", "nbtevo_aa_ctl"):
            tf.add(b / f, arcname=f)

    print(f"[qnx] Deployment tarballs ready:\n  {stage0_tar}\n  {full_tar}")


def main():
    ap = argparse.ArgumentParser(description="Build NBT EVO Android Auto")
    ap.add_argument("--target", choices=("host", "qnx"), default="host")
    ap.add_argument("--out", default=str(ROOT / "out"))
    ap.add_argument("--no-test", action="store_true", help="Skip running host test suite")
    ap.add_argument("--no-asound", action="store_true", help="QNX: build without libasound (BT Audio only)")
    args = ap.parse_args()

    mbedtls = Path(os.environ.get("MBEDTLS_DIR", str(DEFAULT_MBEDTLS)))
    if not (mbedtls / "library/ssl_tls.c").exists():
        raise SystemExit(
            f"mbedTLS 3.6.7 not found at {mbedtls}.\n"
            "Run: git -C bmw-cic-mmi submodule update --init aa/third_party/mbedtls\n"
            "or set MBEDTLS_DIR=/path/to/mbedtls-3.6.7"
        )

    out_root = Path(args.out)
    if args.target == "host":
        build_host(out_root, mbedtls, run_tests=not args.no_test)
    else:
        build_qnx(out_root, mbedtls, with_asound=not args.no_asound)


if __name__ == "__main__":
    main()
