#!/usr/bin/env python3
"""Resolve and patch missing jump-table dispatch targets in generated C files.

Root cause in tools/gen.py:
When a function containing a jump table (`br xN`) is split across multiple `f_*`
functions (due to eh_frame/symbol/branch/ADRP+ADD boundaries), or when the table
base (`ADRP+ADD`) or bounds check (`cmp`) lives in a predecessor chunk, `gen.py`
cannot resolve the table targets and emits `L_dispatch:` covering only the single
chunk `[entry, end)`. When the table jumps into a sibling chunk at a non-entry
address, `rt_dispatch(c)` aborts with `unknown target`.

This script:
1. Parses `game/exefs/main` (via nso.py).
2. Scans `generated/main_*.c` for all unresolved `goto L_dispatch;` sites and
   builds the inter-chunk tail-call/call graph.
3. Resolves each jump table by tracing `br reg <- add/sub <- ldr{b,h,sw,} <- tbl_reg`
   and locating `tbl_reg` (`adrp+add`/`adr`) and the `cmp` bound in the current
   chunk or its predecessor chunks.
4. For every target `t` outside the `br` chunk's `[entry, end)`:
   - Finds the owning function `owner` containing `t`.
   - Inserts `switch (c->pc) { case t: c->pc = 0; goto L_t; ... default: c->pc = 0; break; }`
     at the top of `owner` and adds label `L_t:;` at the exact instruction in `owner`.
   - Adds `case t: __attribute__((musttail)) return f_<owner>(c);` to the caller's
     `L_dispatch:` switch.
   (If the owning function already contains `t` with a label and `t == owner`, we
   emit a direct tail-call to `f_<owner>(c)`.)
"""
import argparse
import bisect
import glob
import os
import re
import struct
import sys
from collections import defaultdict

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, SCRIPT_DIR)
from nso import Nso  # noqa: E402
import lifter  # noqa: E402
from gen import Module, fname  # noqa: E402

BASE = 0x7101000000


def bits(w, lo, width):
    return (w >> lo) & ((1 << width) - 1)


def sext(v, width):
    sign = 1 << (width - 1)
    return (v & (sign - 1)) - (v & sign)


class Binary:
    def __init__(self, path, base=BASE):
        self.nso = Nso(path)
        self.base = base
        n = self.nso
        self.image = bytes(n.image)
        self.lo = base + n.text[0]
        self.hi = base + n.text[0] + n.text[1]
        self.img_lo = base
        self.img_hi = base + len(self.image)
        self.words = struct.unpack(
            f'<{n.text[1] // 4}I',
            self.image[n.text[0]:n.text[0] + n.text[1]],
        )

    def in_text(self, a):
        return self.lo <= a < self.hi and (a & 3) == 0

    def in_image(self, a):
        return self.img_lo <= a < self.img_hi

    def word(self, a):
        return self.words[(a - self.lo) // 4]

    def read_u8(self, a):
        return self.image[a - self.base]

    def read_u16(self, a):
        return struct.unpack_from('<H', self.image, a - self.base)[0]

    def read_s16(self, a):
        return struct.unpack_from('<h', self.image, a - self.base)[0]

    def read_s32(self, a):
        return struct.unpack_from('<i', self.image, a - self.base)[0]

    def read_u32(self, a):
        return struct.unpack_from('<I', self.image, a - self.base)[0]

    def read_u64(self, a):
        return struct.unpack_from('<Q', self.image, a - self.base)[0]


def is_br(w):
    return (w & 0xFFFFFC1F) == 0xD61F0000


def parse_adr(w, pc):
    if (w & 0x9F000000) == 0x10000000:
        imm = ((w >> 5) & 0x7FFFF) << 2 | ((w >> 29) & 3)
        imm = sext(imm, 21)
        return w & 31, pc + imm
    return None


def parse_adrp(w, pc):
    if (w & 0x9F000000) == 0x90000000:
        imm = ((w >> 5) & 0x7FFFF) << 2 | ((w >> 29) & 3)
        imm = sext(imm, 21)
        return w & 31, (pc & ~0xFFF) + (imm << 12)
    return None


def parse_add_imm(w):
    # ADD (imm) 64-bit, no shift or lsl #12
    if (w & 0xFF800000) == 0x91000000:
        rd = w & 31
        rn = (w >> 5) & 31
        imm = (w >> 10) & 0xFFF
        sh = (w >> 22) & 1
        return rd, rn, (imm << 12 if sh else imm)
    return None


def parse_addsub_reg(w):
    # ADD/SUB shifted or extended register (64-bit)
    # 0x8B000000 shifted ADD, 0x8B200000 extended ADD
    # 0xCB000000 shifted SUB, 0xCB200000 extended SUB
    op = w & 0xFF200000
    if op in (0x8B000000, 0x8B200000, 0xCB000000, 0xCB200000):
        rd = w & 31
        rn = (w >> 5) & 31
        rm = (w >> 16) & 31
        is_sub = (op & 0x40000000) != 0
        is_ext = (op & 0x00200000) != 0
        if is_ext:
            # extended register: imm3 (bits 12..10) is left shift
            shift = bits(w, 10, 3)
        else:
            shift_type = bits(w, 22, 2)
            if shift_type != 0:
                return None  # only LSL
            shift = bits(w, 10, 6)
        return rd, rn, rm, is_sub, shift
    return None


def parse_ldr_reg_offset(w):
    # LDRB/LDRSB/LDRH/LDRSH/LDRSW/LDR (register offset)
    # size: bits 31..30, V=0 (bit 26), 111000, opc: bits 23..22, 1, Rm: 20..16, option: 15..13, S: 12, 10, Rn: 9..5, Rt: 4..0
    if (w & 0x3B200C00) != 0x38200800:
        return None
    size = bits(w, 30, 2)
    opc = bits(w, 22, 2)
    rm = bits(w, 16, 5)
    option = bits(w, 13, 3)
    s = bits(w, 12, 1)
    rn = bits(w, 5, 5)
    rt = w & 31
    # Byte width & signedness
    if size == 0 and opc == 1:
        kind = 'u8'
    elif size == 0 and opc in (2, 3):
        kind = 's8'
    elif size == 1 and opc == 1:
        kind = 'u16'
    elif size == 1 and opc in (2, 3):
        kind = 's16'
    elif size == 2 and opc == 1:
        kind = 'u32'
    elif size == 2 and opc == 2:
        kind = 's32'
    elif size == 3 and opc == 1:
        kind = 'u64'
    else:
        return None
    # Scale of index
    scale = size if s else 0
    return rt, rn, rm, kind, scale


def parse_cmp_imm(w):
    # SUBS (imm) with Rd=zr
    if (w & 0x7F80001F) == 0x7100001F and bits(w, 22, 1) == 0:
        rn = bits(w, 5, 5)
        imm = bits(w, 10, 12)
        return rn, imm
    # CCMP (imm) 32/64-bit: e.g. `ccmp w10, #3, #2, eq`
    if (w & 0x7FE00C10) == 0x7A400800:
        rn = bits(w, 5, 5)
        imm = bits(w, 16, 5)
        return rn, imm
    return None


def parse_bcond(w, pc):
    if (w & 0xFF000010) == 0x54000000:
        cond = bits(w, 0, 4)
        off = sext(bits(w, 5, 19), 19) * 4
        return cond, pc + off
    return None


def parse_and_imm_small_mask(w):
    # AND (imm) 32/64-bit where imm encodes a contiguous low-bit mask (2^k - 1)
    if (w & 0x7F800000) == 0x12000000:
        sf = bits(w, 31, 1)
        n = bits(w, 22, 1)
        immr = bits(w, 16, 6)
        imms = bits(w, 10, 6)
        if immr == 0 and ((sf == 0 and n == 0) or (sf == 1 and n == 1)):
            if 0 <= imms <= 9:  # mask 0x1..0x3ff (count 2..1024)
                return w & 31, (1 << (imms + 1))
    return None


def parse_ubfm_bound(w):
    # UBFM 32/64-bit where result is strictly bounded to 0..(2^(width)-1):
    #   LSR Wd, Wn, #shift  -> sf=0, N=0, imms=31, width = 32 - immr
    #   LSR Xd, Xn, #shift  -> sf=1, N=1, imms=63, width = 64 - immr
    #   UBFX Wd/Xd, #lsb, #w -> imms >= immr, width = imms - immr + 1
    if (w & 0x7F800000) == 0x53000000:
        sf = bits(w, 31, 1)
        n = bits(w, 22, 1)
        immr = bits(w, 16, 6)
        imms = bits(w, 10, 6)
        if (sf == 0 and n == 0) or (sf == 1 and n == 1):
            if imms >= immr:
                width = imms - immr + 1
                if 1 <= width <= 10:  # count 2..1024
                    return w & 31, (1 << width)
    return None


def resolve_reg_addr(b, fn_start, upto_pc, reg, callers, fn_end, max_depth=6):
    """Find constant address (ADRP+ADD or ADR) assigned to `reg` before `upto_pc`."""
    visited = set()

    def search(cur_fn, end_pc, target_reg, depth):
        if depth > max_depth or (cur_fn, target_reg) in visited:
            return None
        visited.add((cur_fn, target_reg))
        # Track ADRP/ADD/ADR backwards
        add_off = 0
        r = target_reg
        for a in range(end_pc - 4, cur_fn - 4, -4):
            w = b.word(a)
            # check if instruction writes to r
            adr = parse_adr(w, a)
            if adr and adr[0] == r:
                return adr[1] + add_off
            adrp = parse_adrp(w, a)
            if adrp and adrp[0] == r:
                return adrp[1] + add_off
            addi = parse_add_imm(w)
            if addi and addi[0] == r:
                if addi[1] == r:
                    add_off += addi[2]
                    continue
                else:
                    add_off += addi[2]
                    r = addi[1]
                    continue
            # MOV (ORR Xd, XZR, Xm)
            if (w & 0x7FE0FFE0) == 0x2A0003E0 and (w & 31) == r:
                r = bits(w, 16, 5)
                continue
            # Any other write to r? Stop searching this chunk
            if (w & 31) == r and not (
                # stores / branches / cmp do not write rd
                (w & 0x3B000000) in (0x39000000, 0x38000000) and ((w >> 22) & 3) == 0
                or (w & 0xFC000000) in (0x14000000, 0x94000000)
                or (w & 0xFF000010) == 0x54000000
                or (w & 0x7E000000) == 0x34000000
                or (w & 0x7E000000) == 0x36000000
                or (w & 0x7F80001F) == 0x7100001F
            ):
                return None
        # Not found in this chunk; try predecessors
        for pred in callers.get(cur_fn, ()):
            res = search(pred, fn_end[pred], r, depth + 1)
            if res is not None:
                return res + add_off
        return None

    return search(fn_start, upto_pc, reg, 0)


def find_bound(b, fn_start, upto_pc, idx_reg, br_pc, callers, fn_end, max_depth=5):
    """Find upper bound (number of table entries) for `idx_reg`."""
    visited = set()

    def search(cur_fn, end_pc, reg, depth):
        if depth > max_depth or (cur_fn, reg) in visited:
            return None
        visited.add((cur_fn, reg))
        mask_bound = None
        r = reg
        # Scan backwards: prefer explicit cmp+b.{hi,hs,ls,lo} over wide bitmask/ubfm bounds
        # (e.g. `and w8, w0, #0xff; cmp w8, #6; b.hi; and x8, x0, #0xff` must pick 7, not 256).
        for a in range(end_pc - 4, cur_fn - 4, -4):
            w = b.word(a)
            # Track simple MOV (ORR Wd/Xd, WZR/XZR, Wm/Xm) backwards
            if (w & 0x7FE0FFE0) == 0x2A0003E0 and (w & 31) == r:
                r = bits(w, 16, 5)
                continue
            am = parse_and_imm_small_mask(w)
            if am and am[0] == r:
                if mask_bound is None or am[1] < mask_bound:
                    mask_bound = am[1]
                continue
            ub = parse_ubfm_bound(w)
            if ub and ub[0] == r:
                if mask_bound is None or ub[1] < mask_bound:
                    mask_bound = ub[1]
                continue
            # Look for cmp reg, #imm followed soon by b.hi / b.hs / b.ls / b.lo
            bc = parse_bcond(w, a)
            if bc and bc[0] in (8, 2, 9, 3):  # HI, HS, LS, LO
                # find cmp within 15 insns before (prologue stp/mov/add may sit between cmp and b.hi)
                found_cm = False
                for ca in range(a - 4, max(cur_fn - 4, a - 64), -4):
                    cw = b.word(ca)
                    cm = parse_cmp_imm(cw)
                    if cm:
                        cr, imm = cm
                        if cr == r or depth == 0:
                            cnt = imm + 1 if bc[0] in (8, 9) else imm
                            if 1 <= cnt <= 1024:
                                return cnt
                        found_cm = True
                        break
                # If b.hi sits right near chunk entry, the cmp may be in the tail of a predecessor chunk
                if not found_cm and (a - cur_fn) < 60:
                    for pred in callers.get(cur_fn, ()):
                        for ca in range(fn_end[pred] - 4, max(pred - 4, fn_end[pred] - 44), -4):
                            cw = b.word(ca)
                            cm = parse_cmp_imm(cw)
                            if cm:
                                cr, imm = cm
                                if cr == r:
                                    cnt = imm + 1 if bc[0] in (8, 9) else imm
                                    if 1 <= cnt <= 1024:
                                        return cnt
                                break
        # Check predecessors before falling back to a wide bitmask/ubfm bound
        for pred in callers.get(cur_fn, ()):
            res = search(pred, fn_end[pred], r, depth + 1)
            if res is not None:
                if mask_bound is not None:
                    return min(res, mask_bound)
                return res
        return mask_bound

    return search(fn_start, upto_pc, idx_reg, 0)


def resolve_jt_at(b, fn_start, br_pc, callers, fn_end):
    w_br = b.word(br_pc)
    if not is_br(w_br):
        return None
    rn = bits(w_br, 5, 5)
    # 1. Find ADD/SUB defining rn within 19 insns before br_pc (or in predecessor chunk if split right before br)
    search_fn = fn_start
    add_info = None
    for a in range(br_pc - 4, max(fn_start - 4, br_pc - 80), -4):
        w = b.word(a)
        ai = parse_addsub_reg(w)
        if ai and ai[0] == rn:
            add_info = (a, ai)
            break
    if not add_info:
        for pred in callers.get(fn_start, ()):
            for a in range(fn_end[pred] - 4, max(pred - 4, fn_end[pred] - 44), -4):
                w = b.word(a)
                ai = parse_addsub_reg(w)
                if ai and ai[0] == rn:
                    add_info = (a, ai)
                    search_fn = pred
                    break
            if add_info:
                break
    if not add_info:
        return None
    add_pc, (_, base_reg, off_reg, is_sub, shift) = add_info

    # 2. Find LDR defining off_reg before add_pc
    ldr_info = None
    for a in range(add_pc - 4, max(search_fn - 4, add_pc - 44), -4):
        w = b.word(a)
        li = parse_ldr_reg_offset(w)
        if li and li[0] == off_reg:
            ldr_info = (a, li)
            break
    if not ldr_info:
        return None
    ldr_pc, (_, tbl_reg, idx_reg, kind, scale) = ldr_info

    # 3. Resolve base_reg (ADR/ADRP+ADD)
    base_addr = resolve_reg_addr(b, search_fn, add_pc, base_reg, callers, fn_end)
    if base_addr is None or not b.in_text(base_addr):
        return None

    # 4. Resolve tbl_reg (ADRP+ADD/ADR)
    tbl_addr = resolve_reg_addr(b, search_fn, ldr_pc, tbl_reg, callers, fn_end)
    if tbl_addr is None or not b.in_image(tbl_addr):
        return None

    # 5. Find bound count
    count = find_bound(b, search_fn, ldr_pc, idx_reg, br_pc, callers, fn_end)
    if count is None:
        return None

    elem_size = {'u8': 1, 's8': 1, 'u16': 2, 's16': 2, 'u32': 4, 's32': 4, 'u64': 8}[kind]
    targets = []
    for i in range(count):
        ea = tbl_addr + (i << scale)
        if not b.in_image(ea) or ea + elem_size > b.img_hi:
            return None
        if kind == 'u8':
            off = b.read_u8(ea)
        elif kind == 's8':
            off = struct.unpack_from('<b', b.image, ea - b.base)[0]
        elif kind == 'u16':
            off = b.read_u16(ea)
        elif kind == 's16':
            off = b.read_s16(ea)
        elif kind == 'u32':
            off = b.read_u32(ea)
        elif kind == 's32':
            off = b.read_s32(ea)
        else:
            off = b.read_u64(ea)
        t = (base_addr - (off << shift)) if is_sub else (base_addr + (off << shift))
        t &= 0xFFFFFFFFFFFFFFFF
        if not b.in_text(t):
            return None
        if abs(t - br_pc) > 0x20000:
            return None
        targets.append(t)
    return sorted(set(targets))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dry-run', action='store_true')
    ap.add_argument('--gen-dir', default=os.path.join(SCRIPT_DIR, '..', 'generated'))
    ap.add_argument('--nso', default='/games/ffr-recomp/game/exefs/main')
    args = ap.parse_args()

    print(f'Loading {args.nso} ...', flush=True)
    b = Binary(args.nso)
    print(f'Text: {b.lo:#x}..{b.hi:#x} ({(b.hi - b.lo) / 1e6:.1f} MB)', flush=True)

    # Pass 1: index all functions, callers, and unresolved goto L_dispatch sites
    files = sorted(glob.glob(os.path.join(args.gen_dir, 'main_*.c')))
    fn_info = {}  # entry -> (path, end_estimate)
    fn_starts = []
    callers = defaultdict(list)  # callee -> [(caller, caller_end)]
    sites = []  # (path, fn_entry, br_pc)

    re_fn = re.compile(r'^void f_([0-9a-f]+)\(Cpu \*c\) \{')
    re_tail = re.compile(r'return f_([0-9a-f]+)\(c\);')
    re_label = re.compile(r'^L_([0-9a-f]+):;')

    for p in files:
        if p.endswith('_table.c'):
            continue
        with open(p) as f:
            lines = f.readlines()
        cur_fn = None
        last_label = None
        cur_calls = []
        for i, line in enumerate(lines):
            m = re_fn.match(line)
            if m:
                if cur_fn is not None:
                    fn_info[cur_fn] = p
                    for callee in cur_calls:
                        callers[callee].append(cur_fn)
                cur_fn = int(m.group(1), 16)
                fn_starts.append(cur_fn)
                last_label = cur_fn
                cur_calls = []
                continue
            if cur_fn is None:
                continue
            ml = re_label.match(line)
            if ml:
                last_label = int(ml.group(1), 16)
            mt = re_tail.search(line)
            if mt:
                cur_calls.append(int(mt.group(1), 16))
            if 'goto L_dispatch;' in line and i > 0:
                br_pc = None
                for j in range(i - 1, max(-1, i - 8), -1):
                    ml2 = re_label.match(lines[j])
                    if ml2:
                        br_pc = int(ml2.group(1), 16)
                        break
                sites.append((p, cur_fn, br_pc))
        if cur_fn is not None:
            fn_info[cur_fn] = p
            for callee in cur_calls:
                callers[callee].append(cur_fn)

    fn_starts.sort()
    # Refine end of each function as next fn_start (bounded by b.hi)
    fn_end = {}
    for i, s in enumerate(fn_starts):
        fn_end[s] = fn_starts[i + 1] if i + 1 < len(fn_starts) else b.hi

    def owner_of(addr):
        idx = bisect.bisect_right(fn_starts, addr) - 1
        if idx >= 0:
            s = fn_starts[idx]
            if s <= addr < fn_end[s]:
                return s
        return None

    print(f'Functions: {len(fn_starts)}, unresolved br sites: {len(sites)}', flush=True)

    resolved = 0
    failed = 0
    ext_targets_total = 0
    # owner_fn -> set of internal target PCs that need switch/labels
    owner_needs = defaultdict(set)
    # caller_fn -> dict of {target_pc: owner_fn}
    caller_cases = defaultdict(dict)
    failed_samples = []

    # Collect existing handled cases inside each caller function so we only patch genuinely missing targets
    caller_existing_cases = defaultdict(set)
    for p in files:
        if p.endswith('_table.c'):
            continue
        with open(p) as f:
            cur_fn = None
            for line in f:
                m = re_fn.match(line)
                if m:
                    cur_fn = int(m.group(1), 16)
                    continue
                if cur_fn is not None and 'case 0x' in line:
                    for mc in re.finditer(r'case (0x[0-9a-f]+)ull:', line):
                        caller_existing_cases[cur_fn].add(int(mc.group(1), 16))

    for p, fn, br_pc in sites:
        if br_pc is None:
            failed += 1
            continue
        jt = resolve_jt_at(b, fn, br_pc, callers, fn_end)
        if jt is None:
            failed += 1
            if len(failed_samples) < 15:
                failed_samples.append((hex(fn), hex(br_pc)))
            continue
        resolved += 1
        fend = fn_end[fn]
        already = caller_existing_cases.get(fn, set())
        for t in jt:
            if fn <= t < fend:
                continue  # already in caller's L_dispatch
            if t in already:
                continue  # already handled in caller's switch (c->x[...]) or L_dispatch
            own = owner_of(t)
            if own is None:
                continue
            ext_targets_total += 1
            caller_cases[fn][t] = own
            if t != own:
                owner_needs[own].add(t)

    print(
        f'Resolved: {resolved}/{len(sites)} (failed: {failed}), '
        f'external targets: {ext_targets_total}, '
        f'owner functions needing labels: {len(owner_needs)}, '
        f'caller functions needing dispatch cases: {len(caller_cases)}',
        flush=True,
    )
    if failed_samples:
        print('Failed samples:', failed_samples, flush=True)

    if args.dry_run:
        # Check specifically if 0x7102abeb94 is covered!
        print('0x7102abeb94 in owner_needs[0x7102abeb68]:', 0x7102abeb94 in owner_needs.get(0x7102abeb68, set()))
        print('0x7102abeb94 in caller_cases[0x7102abeb3c]:', 0x7102abeb94 in caller_cases.get(0x7102abeb3c, {}))
        return

    # Pass 2: group edits by file path
    file_owners = defaultdict(dict)
    for own, ts in owner_needs.items():
        file_owners[fn_info[own]][own] = sorted(ts)
    file_callers = defaultdict(dict)
    for fn, mp in caller_cases.items():
        file_callers[fn_info[fn]][fn] = mp

    touched_files = sorted(set(file_owners) | set(file_callers))
    print(f'Files to patch: {len(touched_files)}', flush=True)

    # Reuse gen.py's Module/Lifter (portable C SIMD) for 100% exact owner function bodies
    mod = Module('main', args.nso, BASE, simd='c')
    re_existing_case = re.compile(r'case (0x[0-9a-f]+)ull:')

    def emit_owner_with_entries(own, extra_targets, existing_text):
        end = fn_end[own]
        # Preserve any already-added case targets inside existing switch (c->pc)
        all_targets = set(extra_targets)
        for m in re_existing_case.finditer(existing_text):
            t = int(m.group(1), 16)
            if own < t < end:
                all_targets.add(t)
        labels, ext, tables = mod.scan(own, end)
        labels = set(labels) | all_targets
        lines = mod.emit_function(own, end, labels, tables, {})
        refs = getattr(mod, '_refs', set())
        mod._refs = set()
        if all_targets:
            sw = ['    switch (c->pc) {']
            for t in sorted(all_targets):
                sw.append(f'        case {t:#x}ull: c->pc = 0; goto L_{t:x};')
            sw.append('        default: c->pc = 0; break;')
            sw.append('    }')
            insert_at = 2 if len(lines) > 1 and 'FN_ENTER(' in lines[1] else 1
            lines = lines[:insert_at] + sw + lines[insert_at:]
        return '\n'.join(lines) + '\n', refs

    patched_owners = 0
    patched_callers = 0
    for path in touched_files:
        with open(path) as f:
            text = f.read()
        owners_here = file_owners.get(path, {})
        callers_here = file_callers.get(path, {})
        extra_decls = set()

        # 1. Patch owner functions in this file
        for own, ts in owners_here.items():
            hdr = f'void {fname(own)}(Cpu *c) {{\n'
            pos = text.find(hdr)
            if pos == -1:
                print(f'WARN: owner {fname(own)} not found in {path}', file=sys.stderr)
                continue
            end_pos = text.find('\n}\n', pos)
            if end_pos == -1:
                if text.endswith('\n}'):
                    end_pos = len(text) - 2
                else:
                    print(f'WARN: end of owner {fname(own)} not found in {path}', file=sys.stderr)
                    continue
            old_fn = text[pos:end_pos + 3] if end_pos + 3 <= len(text) else text[pos:end_pos + 2]
            entry_chunk = old_fn[:800]
            if all(f'case {t:#x}ull:' in entry_chunk for t in ts):
                continue
            new_fn, refs = emit_owner_with_entries(own, ts, old_fn)
            if old_fn.endswith('\n') and not new_fn.endswith('\n'):
                new_fn += '\n'
            text = text[:pos] + new_fn + text[pos + len(old_fn):]
            extra_decls |= refs
            patched_owners += 1

        # 2. Patch caller L_dispatch switches in this file
        for fn, mp in callers_here.items():
            hdr = f'void {fname(fn)}(Cpu *c) {{\n'
            pos = text.find(hdr)
            if pos == -1:
                print(f'WARN: caller {fname(fn)} not found in {path}', file=sys.stderr)
                continue
            end_pos = text.find('\n}\n', pos)
            if end_pos == -1:
                end_pos = len(text) - 2
            fn_text = text[pos:end_pos]
            ld = fn_text.find('L_dispatch:\n')
            if ld == -1:
                continue
            sw_line_start = fn_text.find('    switch (c->pc) { ', ld)
            if sw_line_start == -1:
                continue
            def_pos = fn_text.find(' default: break; }', sw_line_start)
            if def_pos == -1:
                continue
            existing_sw = fn_text[sw_line_start:def_pos]
            by_owner = defaultdict(list)
            for t, own in sorted(mp.items()):
                if f'case {t:#x}ull:' not in existing_sw:
                    by_owner[own].append(t)
            if not by_owner:
                continue
            add_str = ''
            for own, ts in sorted(by_owner.items()):
                extra_decls.add(own)
                case_labels = ' '.join(f'case {t:#x}ull:' for t in ts)
                add_str += f' {case_labels} __attribute__((musttail)) return {fname(own)}(c);'
            abs_ins = pos + def_pos
            text = text[:abs_ins] + add_str + text[abs_ins:]
            patched_callers += 1

        # 3. Add any missing forward declarations at the top of the file
        existing_decls = {int(m.group(1), 16) for m in re.finditer(r'^void f_([0-9a-f]+)\(Cpu \*c\);', text, re.M)}
        defined_fns = {int(m.group(1), 16) for m in re.finditer(r'^void f_([0-9a-f]+)\(Cpu \*c\) \{', text, re.M)}
        missing_decls = sorted(extra_decls - existing_decls)
        if missing_decls:
            decl_block = ''.join(f'void {fname(d)}(Cpu *c);\n' for d in missing_decls)
            inc_end = 0
            for m in re.finditer(r'^#include .*\n', text, re.M):
                inc_end = m.end()
            text = text[:inc_end] + decl_block + text[inc_end:]

        with open(path, 'w') as f:
            f.write(text)

    print(f'Patched {patched_owners} owner functions and {patched_callers} caller switches in {len(touched_files)} files.', flush=True)


if __name__ == '__main__':
    main()
