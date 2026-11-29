"""Differential float scanner for the running game (read-only, ReadProcessMemory).

Usage (each step is one invocation; state is kept in a .npz next to this script):
  memscan.py start            snapshot plausible floats in private RW memory
  memscan.py changed|same     keep candidates whose value changed / stayed since last step
  memscan.py show [n]         print up to n candidates (address, value)
  memscan.py near <x> [tol]   keep candidates within tol of x (current value)
"""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys

import numpy as np

STATE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "memscan_state.npz")
PROCESS_VM_READ, PROCESS_QUERY_INFORMATION = 0x10, 0x400
MEM_COMMIT, MEM_PRIVATE, PAGE_READWRITE = 0x1000, 0x20000, 0x04
k32 = ctypes.WinDLL("kernel32", use_last_error=True)


class MBI(ctypes.Structure):
    _fields_ = [("BaseAddress", ctypes.c_uint64), ("AllocationBase", ctypes.c_uint64), ("AllocationProtect", wt.DWORD),
                ("PartitionId", wt.WORD), ("RegionSize", ctypes.c_uint64), ("State", wt.DWORD), ("Protect", wt.DWORD), ("Type", wt.DWORD)]


def game_pid():
    out = subprocess.check_output(["tasklist", "/FI", "IMAGENAME eq tlou-i.exe", "/FO", "CSV", "/NH"], text=True)
    for line in out.splitlines():
        parts = line.strip('"').split('","')
        if parts[0].lower() == "tlou-i.exe":
            return int(parts[1])
    sys.exit("game not running")


def open_game():
    h = k32.OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, game_pid())
    if not h:
        sys.exit(f"OpenProcess failed: {ctypes.get_last_error()}")
    return h


def regions(h):
    addr, mbi = 0, MBI()
    while k32.VirtualQueryEx(h, ctypes.c_uint64(addr), ctypes.byref(mbi), ctypes.sizeof(mbi)):
        if mbi.State == MEM_COMMIT and mbi.Type == MEM_PRIVATE and mbi.Protect == PAGE_READWRITE and mbi.RegionSize <= (1 << 31):
            yield mbi.BaseAddress, mbi.RegionSize
        addr = mbi.BaseAddress + mbi.RegionSize
        if addr >= 0x7FFFFFFFFFFF:
            break


def read(h, addr, size):
    buf = (ctypes.c_char * size)()
    got = ctypes.c_size_t()
    if not k32.ReadProcessMemory(h, ctypes.c_uint64(addr), buf, size, ctypes.byref(got)) or got.value != size:
        return None
    return np.frombuffer(buf, dtype=np.float32)


def read_values(h, addrs):
    """Re-read current float values at addrs (sorted), grouped per page run."""
    vals = np.full(len(addrs), np.nan, dtype=np.float32)
    i = 0
    while i < len(addrs):
        start = addrs[i] & ~0xFFF
        j = np.searchsorted(addrs, start + 0x10000, side="left")
        block = read(h, start, 0x10000)
        if block is None:  # fall back page-by-page near the end of a region
            for k in range(i, j):
                v = read(h, int(addrs[k]), 4)
                if v is not None:
                    vals[k] = v[0]
        else:
            vals[i:j] = block[(addrs[i:j] - start) // 4]
        i = j
    return vals


def start(h):
    all_addr, all_val = [], []
    total = 0
    for base, size in regions(h):
        for off in range(0, size, 1 << 24):
            n = min(1 << 24, size - off)
            v = read(h, base + off, n)
            if v is None:
                continue
            total += n
            ok = np.isfinite(v) & (np.abs(v) > 1.0) & (np.abs(v) < 8000.0)
            idx = np.nonzero(ok)[0]
            all_addr.append((base + off + idx * 4).astype(np.uint64))
            all_val.append(v[idx])
    a = np.concatenate(all_addr); v = np.concatenate(all_val)
    np.savez(STATE, addr=a, val=v)
    print(f"scanned {total / 2**30:.2f} GiB, candidates {len(a):,}")


def step(h, mode, arg=None, tol=None):
    st = np.load(STATE)
    a, old = st["addr"], st["val"]
    cur = read_values(h, a)
    valid = np.isfinite(cur)
    if mode == "changed":
        keep = valid & (np.abs(cur - old) > 0.05)
    elif mode == "same":
        keep = valid & (np.abs(cur - old) <= 0.0005)
    elif mode == "near":
        keep = valid & (np.abs(cur - arg) <= tol)
    else:
        sys.exit("bad mode")
    np.savez(STATE, addr=a[keep], val=cur[keep])
    print(f"{mode}: {len(a):,} -> {int(keep.sum()):,}")


def show(h, n):
    st = np.load(STATE)
    a = st["addr"]
    cur = read_values(h, a[:n]) if len(a) else []
    for addr, v in zip(a[:n], cur):
        print(f"{int(addr):#x} {v:.3f}")


if __name__ == "__main__":
    cmd = sys.argv[1]
    h = open_game()
    if cmd == "start":
        start(h)
    elif cmd in ("changed", "same"):
        step(h, cmd)
    elif cmd == "near":
        step(h, "near", float(sys.argv[2]), float(sys.argv[3]) if len(sys.argv) > 3 else 0.5)
    elif cmd == "show":
        show(h, int(sys.argv[2]) if len(sys.argv) > 2 else 40)
