# SPDX-License-Identifier: Apache-2.0
"""D09: boot disposable GRUB images without modifying the production ISO."""
import argparse
import io
import os
from pathlib import Path
import select
import shutil
import subprocess
import tarfile
import tempfile
import time

MANIFEST = "initrd.manifest"


def archive(entries):
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for name, data in entries:
            hdr = tarfile.TarInfo(name)
            hdr.size = len(data)
            tar.addfile(hdr, io.BytesIO(data))
    return buf.getvalue()


def cases(path):
    with tarfile.open(path, "r:") as tar:
        manifest = tar.extractfile(MANIFEST).read()
        payload = [(item.name, tar.extractfile(item).read()) for item in tar if
                   item.isfile() and item.name != MANIFEST]
    if not payload or manifest.count(b"\nversion=") != 1 or b"\narch=x86\n" not in manifest:
        raise RuntimeError("unexpected production initrd")
    version = manifest.split(b"\nversion=")[1].rstrip(b"\n").decode("ascii")
    if path.name != f"initrd-{version}.tar":
        raise RuntimeError(f"{path.name} does not match manifest version {version}")
    entry = (MANIFEST, manifest)
    yield "no-module", None, "missing or invalid module"
    yield "valid", path.read_bytes(), None
    yield "no-manifest", archive(payload), "missing manifest"
    yield "invalid", archive(payload + [(MANIFEST, manifest + b"\0")]), "invalid manifest"
    yield "duplicate", archive([entry, *payload, entry]), "duplicate manifest"
    wrong = manifest.replace(b"\nversion=", b"\nversion=old-")
    yield "wrong-version", archive([(MANIFEST, wrong), *payload]), "version mismatch"
    wrong = manifest.replace(b"arch=x86\n", b"arch=other\n")
    yield "wrong-arch", archive([(MANIFEST, wrong), *payload]), "architecture mismatch"
    yield "truncated", archive([entry, *payload])[:1536], "truncated entry"


def probe(args, iso, label, reason):
    log = args.log_dir / (label + ".log")
    cmd = [args.qemu, "-accel", "tcg", "-m", "128M", "-cdrom", str(iso), "-boot", "d",
           "-display", "none", "-serial", "stdio", "-monitor", "none", "-nic", "none",
           "-no-reboot"]
    with subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT) as proc:
        try:
            output = bytearray()
            deadline = time.monotonic() + 30
            while len(output) < 65536:
                left = deadline - time.monotonic()
                if left <= 0 or not select.select([proc.stdout], [], [], left)[0]:
                    break
                chunk = os.read(proc.stdout.fileno(), 4096)
                if not chunk:
                    break
                output.extend(chunk)
                ready = b"shell ready" in output
                accepted = b"[INF] initrd: compatible version=" in output
                panic = b"*** KERNEL PANIC ***" in output
                if reason is None:
                    if panic:
                        break
                    if accepted and ready:
                        return
                elif ready or accepted:
                    break
                elif panic and b"\n" in output.split(b"*** KERNEL PANIC ***")[-1]:
                    if (b"[ERR] initrd: " + reason.encode() in output and
                            not select.select([proc.stdout], [], [], 0.25)[0] and proc.poll() is None):
                        return
                    break
            raise RuntimeError(f"{label}: expected {reason or 'compatible boot'}; see {log}")
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
            log.write_bytes(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--log-dir", type=Path, required=True)
    parser.add_argument("--qemu", default="qemu-system-i386")
    args = parser.parse_args()
    args.log_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "root"
        (root / "boot/grub").mkdir(parents=True)
        shutil.copyfile(args.kernel, root / "boot/kernel.bin")
        for label, data, reason in cases(args.archive):
            module = ""
            if data is not None:
                (root / "boot" / args.archive.name).write_bytes(data)
                module = f"module2 /boot/{args.archive.name} initrd\n"
            (root / "boot/grub/grub.cfg").write_text(
                "set timeout=0\nset default=0\nmenuentry 'D09' {\n"
                "multiboot2 /boot/kernel.bin\n" + module + "boot\n}\n")
            iso = Path(tmp) / (label + ".iso")
            subprocess.run(["grub-mkrescue", "-o", iso, root], check=True, timeout=30)
            probe(args, iso, label, reason)
            print(f"PASS D09 {label}: {reason or 'shell ready'}", flush=True)


if __name__ == "__main__":
    main()
