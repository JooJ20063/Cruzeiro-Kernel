"""CZK_x86 M5.2: end-to-end serial regression, Python standard library only."""
import argparse
import os
from pathlib import Path
import re
import select
import subprocess
import sys
import time

PROMPT = r"\n\$ "
OK = "mmaccount: FRAMES HEAP USED OK"
LIVE = "mmaccount: FAIL HEAP_USED_DELTA"
FAULT = 4294967282  # -EFAULT printed by waittest as uint32_t
CHECKS = {
    "dftest": "GATE TSS ROOT STACK OK",
    "tmptest": "result=HIGH-FRAME OK",
    "vmmtrans": "MAP REPLACE OOM PRESERVE OK",
    "vmmlife": "CREATE DESTROY INVALID OOM CAPACITY REUSE OK",
    "vmmown": "CLAIM ALIAS GLOBAL OOM RELEASE OK",
    "vmmclone": "COPY OOM ROLLBACK RETRY RELEASE OK",
    "vmmtlb": "BATCH REMAP UNMAP CR3 PRIVATE OK",
    "vmmprot": "WP NULL TEXT RODATA DATA BORROWED OK",
    "kstacktest": "SHARED GUARD CAPACITY OOM REUSE RELEASE OK",
    "elfguard": "BOUNDARY COLLISION STACK GUARD RELEASE OK",
    "elfoom": "IMAGE STACK TASK OOM ROLLBACK OK",
}


def require(condition, reason):
    if not condition:
        raise RuntimeError(reason)


def numbers(pattern, output):
    found = list(re.finditer(pattern, output))
    require(len(found) == 1, f"expected exactly one match: {pattern}")
    return tuple(map(int, found[0].groups()))


class Guest:
    def __init__(self, process, log, timeout):
        self.process = process
        self.log = log
        self.timeout = timeout
        self.pending = ""
        self.step = "boot"

    def expect(self, pattern):
        limit = time.monotonic() + self.timeout
        fd = self.process.stdout.fileno()
        while True:
            match = re.search(pattern, self.pending)
            if match:
                out, self.pending = self.pending[:match.end()], self.pending[match.end():]
                return out
            left = limit - time.monotonic()
            require(left > 0 and select.select([fd], [], [], left)[0],
                    f"timeout waiting for {pattern!r}")
            chunk = os.read(fd, 4096)
            require(chunk, "QEMU exited before the expected marker")
            self.log.write(chunk)
            self.log.flush()
            self.pending += chunk.decode("ascii", "replace").replace("\r", "")
            require(len(self.pending) < 65536, "unexpected serial output volume")
            for marker in ("KERNEL PANIC", "Assertion failed", "[WRN]", "FAILED",
                           "*** PAGE FAULT ***", "EMERGENCY STACK: INVALID"):
                require(marker not in self.pending, marker)

    def cmd(self, line, end=PROMPT):
        self.step = line
        self.process.stdin.write((line + "\n").encode("ascii"))
        self.process.stdin.flush()
        out = self.expect(end)
        require(out.startswith(line), f"bad serial echo for {line}")
        return out[len(line):]


def snapshot(out, label):
    return numbers(r"mmaccount " + label + r": frames=(\d+) mapped=(\d+) used=(\d+)\n", out)


def account(guest, base, live=False):
    out = guest.cmd("mmaccount end")
    require(snapshot(out, "before") == base, "account baseline changed")
    after = snapshot(out, "after")
    frames, mapped, used = after
    # Independently verify the counters, not just the kernel verdict.
    require(mapped % 4096 == 0 and frames * 4096 + mapped == base[0] * 4096 + base[1],
            "unaccounted physical frames")
    require(used == base[2] + (464 if live else 0), "unexpected heap usage")
    verdict = LIVE if live else OK
    require(out.splitlines().count(verdict) == 1, f"expected {verdict}")
    return after


def reap(guest, expected):
    children = re.findall(r"^\d+ +(\d+) +(\d+) +\S+ +ZOMBIE +0x[0-9A-Fa-f]+$",
                          guest.cmd("ps"), re.M)
    require(len(children) == len(expected) and
            {(int(pid), int(ppid)) for pid, ppid in children} == {(pid, 0) for pid in expected},
            f"wrong zombies/parents: {children}")
    pending = dict(expected)
    for _ in range(len(expected)):
        pid, code = numbers(r"wait: pid=(\d+) code=(\d+)\n", guest.cmd("waittest"))
        require(pending.pop(pid, None) == code, f"unexpected wait: {pid} => {code}")
    ps = guest.cmd("ps")
    require("idle" in ps and "RUNNING" in ps and "ZOMBIE" not in ps, "not idle")
    require(" spaces=0 temp=ON" in guest.cmd("vmm"), "live spaces or temp window lost")


def workload(guest, base):
    # Ring 3 commands print their shell prompt BEFORE the async task output.
    out = guest.cmd("ring3as", r"(?:aspace: private userdata ok\n){2}")
    a, b = numbers(r"created pids=(\d+),(\d+)\n", out)
    out = guest.cmd("ring3test", r"ppid=\d+\n")
    require("ppid=0\n" in out, "shell command inherited an interrupted task as parent")
    task = numbers(r"Ring 3 task created pid=(\d+)\n", out)[0]
    require(f"\npid={task}\n" in out, "getpid does not match created task")
    for marker in ("Hello from ring 3", "uaccess: kernel pointer rejected",
                   "abi: typed syscall errors ok", "fdtable: stdio routing ok",
                   "fileio: roundtrip ok", "fileio: readdir ok", "fileio: lseek/fstat ok",
                   "After sleep", "after yield"):
        require(marker in out, marker)
    out = guest.cmd("elfrun /bin/execprobe")
    exe = numbers(r"/bin/execprobe pid=(\d+) entry scheduled", out)[0]
    require("[execve] argv/envp OK" in out and "input focus returned" in out, "execve")
    out = guest.cmd("elfrun /bin/stackprobe")
    probe = numbers(r"/bin/stackprobe pid=(\d+) entry scheduled", out)[0]
    require("bottom RW OK" in out and
            f"pid={probe} page fault at 0xFF7FBFFC err=0x00000006; task terminated" in out,
            "ELF stack guard")
    expected = {a: 0, b: 0, task: 42, exe: 0, probe: FAULT}
    require(len(expected) == 5 and min(expected) > 0, "invalid or reused live PID")
    reap(guest, expected)
    live = account(guest, base, live=True)
    require("FIXTURE RELEASE OK bytes=464\n" in guest.cmd("ring3clean"), "RAMFS cleanup")
    after = account(guest, base)
    require(live[:2] == after[:2], "unexpected frame change during file removal")
    require("kheapcheck=OK" in guest.cmd("kheapcheck"), "heap integrity")
    return after


def protection(guest):
    out = guest.cmd("ring3prot", r"(?:\[user fault\][^\n]*; task terminated\n){3}")
    expected = {}
    for name, code in (("prot-kread", 5), ("prot-kwrite", 7), ("prot-utext", 7)):
        pid = numbers(name + r" pid=(\d+)\n", out)[0]
        require(re.search(rf"pid={pid} page fault at 0x[0-9A-Fa-f]+ err=0x{code:08X};", out),
                f"unexpected page fault for {name}")
        expected[pid] = FAULT
    out = guest.cmd("ring3fault", r"; task terminated\n")
    pid = numbers(r"fault task created pid=(\d+)\n", out)[0]
    require(f"pid={pid} page fault at 0x00000000 err=0x00000006;" in out, "null guard")
    expected[pid] = FAULT
    require(len(expected) == 4, "expected four separate protection faults")
    reap(guest, expected)


def foreground(guest):
    out = guest.cmd("ttyfgtest", r"ttyfg: waiting for one input byte\n")
    pid = numbers(r"foreground pid=(\d+) ", out)[0]
    guest.process.stdin.write(b"Z")
    guest.process.stdin.flush()
    out = guest.expect(PROMPT)
    require("ttyfg: read byte='Z' OK" in out and "input focus returned" in out,
            "foreground input or return to shell failed")
    reap(guest, {pid: 0})


def normal(guest, cycles):
    base = snapshot(guest.cmd("mmaccount begin"), "begin")
    for cmd, marker in CHECKS.items():
        require(marker in guest.cmd(cmd), marker)
    require(account(guest, base) == base, "diagnostics changed memory")
    print(f"PASS diagnostics: {len(CHECKS)} checks; frames/mapped/used={base}", flush=True)
    stable = None
    for i in range(cycles):
        after = workload(guest, base)
        require(stable is None or stable == after, "heap/frame drift after warm-up")
        stable = after
        print(f"PASS cycle {i+1}/{cycles}: 5 reaped, RAMFS released; {after}", flush=True)

    protection(guest)
    foreground(guest)
    require(account(guest, base) == stable, "memory drift in protection or TTY tests")
    require("kheapcheck=OK" in guest.cmd("kheapcheck"), "heap integrity")
    print("PASS Ring 3: 4 isolated faults, TTY focus, PID 0 parent, memory stable", flush=True)


def fatal(guest, mode):
    out = guest.cmd("pfault " + mode, r"FATAL: halted on independent TSS\n")
    require("*** DOUBLE FAULT ***\nEMERGENCY STACK: OK\nerror=0x00000000" in out,
            "missing #DF on emergency stack")
    match = re.search(r"old ESP=(0x[0-9A-Fa-f]+) CR2=(0x[0-9A-Fa-f]+)", out)
    require(match, "missing #DF registers")
    esp, cr2 = (int(v, 16) for v in match.groups())
    require(esp % 4096 == 0 and esp - 4096 <= cr2 < esp, "CR2 outside guard")
    require(esp == 0xFF803000 if mode == "overflow" else 0x100000 <= esp < 0xC00000,
            "wrong stack")
    require(not guest.pending and not select.select([guest.process.stdout], [], [], 0.3)[0]
            and guest.process.poll() is None, "unexpected output or exit after halt marker")
    print(f"PASS {mode}: emergency TSS, ESP={esp:#010x} CR2={cr2:#010x}", flush=True)


def run(args, mode):
    path = args.log_dir / (mode + ".log")
    command = [args.qemu, "-cdrom", str(args.iso), "-boot", "d", "-m", "128M",
               "-accel", "tcg", "-display", "none", "-serial", "stdio",
               "-monitor", "none", "-nic", "none", "-no-reboot"]
    with path.open("wb") as log, subprocess.Popen(
        command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT
    ) as proc:
        guest = Guest(proc, log, args.timeout)
        try:
            boot = guest.expect(r"shell ready \(type 'help'\)\n+" + r"\$ ")
            require("VMM=ON WP=ON null-guard=ON ramfs=ON devfs=ON" in boot, "boot flags")
            if mode == "normal":
                normal(guest, args.cycles)
            else:
                fatal(guest, mode)
        except (RuntimeError, OSError) as exc:
            raise RuntimeError(f"{mode}/{guest.step}: {exc}; see {path}") from exc
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default="qemu-system-i386")
    parser.add_argument("--iso", type=Path, default=Path("cruzeiro.iso"))
    parser.add_argument("--log-dir", type=Path, default=Path("build/mm-qemu"))
    parser.add_argument("--cycles", type=int, default=2)
    parser.add_argument("--timeout", type=int, default=60, help="seconds per serial marker")
    opts = parser.parse_args()
    if opts.cycles < 2 or opts.timeout < 1:
        parser.error("need at least two cycles and a positive timeout")
    try:
        opts.log_dir.mkdir(parents=True, exist_ok=True)
        for scenario in ("normal", "overflow", "bootoverflow"):
            run(opts, scenario)
    except (RuntimeError, OSError) as error:
        sys.exit(f"FAIL: {error}")
    print("PASS M5.2: memory regression complete")
