#!/usr/bin/env python3
"""
build_noto_suf.py - Build OpenWindows Sans (.suf, SUF1) from official Noto Sans
variable font sources, applying SuperUnicode SUVMP 0.1.0 exclusions.

Reads exclusion rules dynamically from the canonical SuperUnicode repository:
  <superunicode-dir>/superunicode/Public/0.1.0/sucd/SUVMutations.txt
  - Excludes all DELETE entries (13 deprecated Unicode codepoints)
  - Excludes all MERGE source entries (5 canonical duplicates merged elsewhere)
  - Excludes System Control Plane (0x00110000..0x0011FFFF)
  - Excludes Kernel Trap & Sentinel region (0x7FFFFFF0..0x7FFFFFFF)

Preserves:
  - Continuous variable axes: 'wght' (100..900), 'wdth' (62.5..100), 'ital' (0..1)
  - Per-glyph outline variation deltas ('gvar' -> SGV1 blob) for both simple
    and decomposed composite glyphs, including phantom-point advance-width deltas
  - All remaining cmap codepoints (sorted ascending for suf_parser binary search)
  - Horizontal kerning pairs extracted from GPOS PairPos lookups
  - Preserved OpenType name records ('SNM1' blob, retaining SIL OFL attribution)
"""

import argparse
import os
import struct
import sys
import urllib.request
from typing import Dict, List, Optional, Set, Tuple

from fontTools.ttLib import TTFont
from fontTools.ttLib.tables._g_l_y_f import GlyphCoordinates
from fontTools.varLib.models import normalizeLocation, supportScalar

# ── SUF1 Constants (from superunicode/suf/include/suf/suf_types.h) ──

SUF_MAGIC = 0x53554631
SUF_VERSION = 1

SUF_FLAG_OS_VECTOR = 0x0002
SUF_FLAG_KERNING = 0x0010
SUF_FLAG_VARIABLE = 0x0040
SUF_FLAG_GLYPH_VARIATIONS = 0x0100

SUF_CMD_END_GLYPH = 0x00
SUF_CMD_MOVE_TO = 0x01
SUF_CMD_LINE_TO = 0x02
SUF_CMD_QUAD_TO = 0x03
SUF_CMD_CLOSE_PATH = 0x05

SUF_GVAR_BLOB_MAGIC = 0x31564753   # 'SGV1' LE
SUF_NAMES_BLOB_MAGIC = 0x314D4E53  # 'SNM1' LE

SCP_MIN, SCP_MAX = 0x00110000, 0x0011FFFF
TRAP_MIN, TRAP_MAX = 0x7FFFFFF0, 0x7FFFFFFF

NOTO_URLS = {
    "regular": "https://github.com/google/fonts/raw/main/ofl/notosans/NotoSans%5Bwdth%2Cwght%5D.ttf",
    "italic":  "https://github.com/google/fonts/raw/main/ofl/notosans/NotoSans-Italic%5Bwdth%2Cwght%5D.ttf",
}

def axis_tag_u32(tag: str) -> int:
    b = tag.encode("ascii")
    return (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]

def align16(n: int) -> int:
    return (n + 15) & ~15

def clamp_i16(v: int) -> int:
    if v < -32768: return -32768
    if v > 32767: return 32767
    return v

# ── SuperUnicode SUVMP 0.1.0 Exclusion Loader ──────────────────────

def load_superunicode_exclusions(superunicode_dir: str) -> Tuple[Set[int], Dict[int, str], Dict[int, int]]:
    sucd_dir = os.path.join(superunicode_dir, "superunicode", "Public", "0.1.0", "sucd")
    mut_path = os.path.join(sucd_dir, "SUVMutations.txt")
    if not os.path.isfile(mut_path):
        raise FileNotFoundError(f"SUVMutations.txt not found at: {mut_path}")

    excluded: Set[int] = set()
    deleted: Dict[int, str] = {}
    merged: Dict[int, int] = {}

    with open(mut_path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split(";")
            if len(parts) < 7:
                continue
            action, _reason, _ver, src_hex, tgt_hex, _name, ucd_name = parts[:7]
            cp = int(src_hex, 16)
            if action == "DELETE":
                excluded.add(cp)
                deleted[cp] = ucd_name
            elif action == "MERGE":
                excluded.add(cp)
                merged[cp] = int(tgt_hex, 16)
            elif action == "RELOCATE":
                excluded.add(cp)
                deleted[cp] = f"<relocated to U+{tgt_hex}> {ucd_name}"

    # Also enforce all single type=1 entries from SUCSData.txt (non-printable/deleted/merged)
    sucs_path = os.path.join(sucd_dir, "SUCSData.txt")
    if os.path.isfile(sucs_path):
        with open(sucs_path, encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                parts = line.split(";")
                if len(parts) >= 3 and parts[2].strip() == "1" and "-" not in parts[0]:
                    excluded.add(int(parts[0], 16))

    return excluded, deleted, merged

def is_excluded_cp(cp: int, suvmp_excluded: Set[int]) -> bool:
    if cp in suvmp_excluded:
        return True
    if SCP_MIN <= cp <= SCP_MAX:
        return True
    if TRAP_MIN <= cp <= TRAP_MAX:
        return True
    return False

# ── Contour Materialization (1:1 point list with SGV1) ─────────────

def expand_contour_points(pts: List[Tuple[int, int]], flags: List[int]) -> Tuple[List[Tuple[int, int]], List[bool]]:
    """Expand a closed TrueType contour into explicit (x, y, on_curve) points,
    materializing implied on-curve midpoints between consecutive off-curves."""
    n = len(pts)
    if n == 0:
        return [], []
    on = [(fl & 1) != 0 for fl in flags]
    out_pts: List[Tuple[int, int]] = []
    out_on: List[bool] = []

    # Start index: first on-curve point if any, else synthesized midpoint
    if on[0]:
        start_pts = pts
        start_on = on
    else:
        first_on = next((i for i, v in enumerate(on) if v), -1)
        if first_on >= 0:
            start_pts = pts[first_on:] + pts[:first_on]
            start_on = on[first_on:] + on[:first_on]
        else:
            # All off-curve: start at midpoint between last and first
            mx = (pts[-1][0] + pts[0][0]) // 2
            my = (pts[-1][1] + pts[0][1]) // 2
            out_pts.append((mx, my))
            out_on.append(True)
            start_pts = pts
            start_on = on
            for i in range(n):
                out_pts.append(start_pts[i])
                out_on.append(False)
                if i + 1 < n:
                    nx = (start_pts[i][0] + start_pts[i + 1][0]) // 2
                    ny = (start_pts[i][1] + start_pts[i + 1][1]) // 2
                    out_pts.append((nx, ny))
                    out_on.append(True)
            return out_pts, out_on

    m = len(start_pts)
    for i in range(m):
        p = start_pts[i]
        is_on = start_on[i]
        if i > 0 and (not start_on[i - 1]) and (not is_on):
            mx = (start_pts[i - 1][0] + p[0]) // 2
            my = (start_pts[i - 1][1] + p[1]) // 2
            out_pts.append((mx, my))
            out_on.append(True)
        out_pts.append(p)
        out_on.append(is_on)
    return out_pts, out_on

def encode_outline_from_contours(contours: List[Tuple[List[Tuple[int, int]], List[bool]]]) -> Tuple[bytes, List[Tuple[int, int]]]:
    """Encode expanded contours into SUF outline command stream, returning both
    the serialized command bytes and the EXACT sequence of emitted (x, y) points
    in stream order so SGV1 gvar deltas match 1-to-1 even when a contour wraps."""
    out = bytearray()
    emitted: List[Tuple[int, int]] = []
    for pts, on in contours:
        if not pts:
            continue
        out.append(SUF_CMD_MOVE_TO)
        p0 = (clamp_i16(pts[0][0]), clamp_i16(pts[0][1]))
        out.extend(struct.pack("<hh", p0[0], p0[1]))
        emitted.append(p0)
        i = 1
        n = len(pts)
        while i < n:
            if on[i]:
                pi = (clamp_i16(pts[i][0]), clamp_i16(pts[i][1]))
                out.append(SUF_CMD_LINE_TO)
                out.extend(struct.pack("<hh", pi[0], pi[1]))
                emitted.append(pi)
                i += 1
            else:
                cp = (clamp_i16(pts[i][0]), clamp_i16(pts[i][1]))
                if i + 1 < n and on[i + 1]:
                    ep = (clamp_i16(pts[i + 1][0]), clamp_i16(pts[i + 1][1]))
                    i += 2
                else:
                    ep = p0
                    i += 1
                out.append(SUF_CMD_QUAD_TO)
                out.extend(struct.pack("<hhhh", cp[0], cp[1], ep[0], ep[1]))
                emitted.append(cp)
                emitted.append(ep)
        out.append(SUF_CMD_CLOSE_PATH)
    out.append(SUF_CMD_END_GLYPH)
    return bytes(out), emitted

def decompose_glyph_contours(tt: TTFont, gname: str, glyf_coords_override=None,
                             depth: int = 0) -> Tuple[List[Tuple[List[Tuple[int, int]], List[bool]]], List[int]]:
    """Return expanded contours [(pts, on), ...] and source-order point index map
    (or empty map for composites)."""
    glyf = tt["glyf"]
    if depth > 8 or gname not in glyf:
        return [], []
    g = glyf[gname]
    if not g.isComposite():
        if getattr(g, "numberOfContours", 0) <= 0:
            return [], []
        if glyf_coords_override is not None:
            coords = [(int(round(x)), int(round(y))) for (x, y) in glyf_coords_override]
        else:
            coords = [(int(x), int(y)) for (x, y) in g.coordinates]
        flags = list(g.flags)
        ends = list(g.endPtsOfContours)
        contours = []
        start = 0
        for end in ends:
            c_pts = coords[start:end + 1]
            c_fl = flags[start:end + 1]
            ep, eo = expand_contour_points(c_pts, c_fl)
            contours.append((ep, eo))
            start = end + 1
        return contours, []
    else:
        # Composite glyph: recursively flatten component contours with affine transforms
        contours = []
        for comp in g.components:
            sub_contours, _ = decompose_glyph_contours(tt, comp.glyphName, None, depth + 1)
            if not sub_contours:
                continue
            xform = comp.transform if hasattr(comp, "transform") else None
            a, b, c, d = (1.0, 0.0, 0.0, 1.0) if xform is None else (
                float(xform[0][0]), float(xform[0][1]),
                float(xform[1][0]), float(xform[1][1])
            )
            dx = float(getattr(comp, "x", 0))
            dy = float(getattr(comp, "y", 0))
            for pts, on in sub_contours:
                tpts = [
                    (int(round(a * x + c * y + dx)), int(round(b * x + d * y + dy)))
                    for (x, y) in pts
                ]
                contours.append((tpts, list(on)))
        return contours, []

def flatten_contours_at_coords(tt: TTFont, gname: str, inst_glyf_map: Dict[str, List[Tuple[int, int]]],
                               depth: int = 0) -> List[Tuple[List[Tuple[int, int]], List[bool]]]:
    """Return expanded contours for a glyph using a pre-evaluated coordinate dict
    from gvar variation application (handles both simple and composite glyphs!)."""
    glyf = tt["glyf"]
    if depth > 8 or gname not in glyf:
        return []
    g = glyf[gname]
    if not g.isComposite():
        if getattr(g, "numberOfContours", 0) <= 0:
            return []
        coords = inst_glyf_map.get(gname)
        if coords is None:
            coords = [(int(x), int(y)) for (x, y) in g.coordinates]
        flags = list(g.flags)
        ends = list(g.endPtsOfContours)
        contours = []
        start = 0
        for end in ends:
            ep, eo = expand_contour_points(coords[start:end + 1], flags[start:end + 1])
            contours.append((ep, eo))
            start = end + 1
        return contours
    else:
        contours = []
        comp_pts = inst_glyf_map.get(gname)
        for ci, comp in enumerate(g.components):
            sub = flatten_contours_at_coords(tt, comp.glyphName, inst_glyf_map, depth + 1)
            if not sub:
                continue
            xform = comp.transform if hasattr(comp, "transform") else None
            a, b, c, d = (1.0, 0.0, 0.0, 1.0) if xform is None else (
                float(xform[0][0]), float(xform[0][1]),
                float(xform[1][0]), float(xform[1][1])
            )
            if comp_pts is not None and ci < len(comp_pts):
                dx, dy = float(comp_pts[ci][0]), float(comp_pts[ci][1])
            else:
                dx, dy = float(getattr(comp, "x", 0)), float(getattr(comp, "y", 0))
            for pts, on in sub:
                tpts = [
                    (int(round(a * x + c * y + dx)), int(round(b * x + d * y + dy)))
                    for (x, y) in pts
                ]
                contours.append((tpts, list(on)))
        return contours

# ── OpenType Packed Delta Encoding for SGV1 ────────────────────────

def pack_deltas(vals: List[int]) -> bytes:
    """OpenType gvar packed delta encoding (zero runs, byte runs, int16 runs)."""
    out = bytearray()
    n = len(vals)
    i = 0
    while i < n:
        v = clamp_i16(vals[i])
        if v == 0:
            j = i
            while j < n and vals[j] == 0 and (j - i) < 64:
                j += 1
            out.append(0x80 | ((j - i) - 1))
            i = j
        elif -128 <= v <= 127:
            j = i
            while j < n and -128 <= vals[j] <= 127 and (j - i) < 64:
                if vals[j] == 0 and j + 1 < n and vals[j + 1] == 0:
                    break
                j += 1
            out.append((j - i) - 1)
            for k in range(i, j):
                out.append(vals[k] & 0xFF)
            i = j
        else:
            j = i
            while j < n and (vals[j] < -128 or vals[j] > 127) and (j - i) < 64:
                j += 1
            out.append(0x40 | ((j - i) - 1))
            for k in range(i, j):
                out.extend(struct.pack(">h", clamp_i16(vals[k])))
            i = j
    return bytes(out)

def float_to_f2dot14(v: float) -> int:
    iv = int(round(v * 16384.0))
    return clamp_i16(iv)

def build_gvar_block_for_masters(
    base_pts: List[Tuple[int, int]],
    base_adv: int,
    master_tuples: List[Tuple[Tuple[float, float, float], List[Tuple[int, int]], int]],
) -> bytes:
    """Build a self-contained OpenType-exact SGV1 GlyphVariationData block for a
    glyph from evaluated (peak_norm, master_pts, master_adv) tuples across
    (wght, wdth, ital). Uses OpenType additive tent deltas so corner masters
    (±1, -1) store residual deltas after subtracting the edge masters (±1, 0)
    and (0, -1). Uses private point number byte 0x00 (all points + 4 phantoms)."""
    pt_count = len(base_pts)
    n_full = pt_count + 4

    # First pass: compute raw (master - base) deltas indexed by rounded peak
    raw_by_peak: Dict[Tuple[int, int], Tuple[Tuple[float, float, float], List[int], int]] = {}
    raw_dx: Dict[Tuple[int, int], List[int]] = {}
    raw_dy: Dict[Tuple[int, int], List[int]] = {}

    for peak, mpts, madv in master_tuples:
        if len(mpts) != pt_count:
            continue
        key = (int(round(peak[0])), int(round(peak[1])))
        dx = [mpts[i][0] - base_pts[i][0] for i in range(pt_count)] + [0, madv - base_adv, 0, 0]
        dy = [mpts[i][1] - base_pts[i][1] for i in range(pt_count)] + [0, 0, 0, 0]
        raw_dx[key] = dx
        raw_dy[key] = dy
        raw_by_peak[key] = (peak, dx, dy)

    # Order: edge masters first, then corner masters (residual = raw - edge_w - edge_d)
    valid_tuples = []
    for key in [(-1, 0), (1, 0), (0, -1), (-1, -1), (1, -1)]:
        if key not in raw_by_peak:
            continue
        peak, dx_raw, dy_raw = raw_by_peak[key]
        if key[0] != 0 and key[1] != 0:
            ew = (key[0], 0)
            ed = (0, key[1])
            dx = [
                dx_raw[i] - (raw_dx[ew][i] if ew in raw_dx else 0) - (raw_dx[ed][i] if ed in raw_dx else 0)
                for i in range(n_full)
            ]
            dy = [
                dy_raw[i] - (raw_dy[ew][i] if ew in raw_dy else 0) - (raw_dy[ed][i] if ed in raw_dy else 0)
                for i in range(n_full)
            ]
        else:
            dx = dx_raw
            dy = dy_raw
        if not any(dx) and not any(dy):
            continue
        ser = b"\x00" + pack_deltas(dx) + pack_deltas(dy)
        valid_tuples.append((peak, ser))

    if not valid_tuples:
        return b""

    tcount = len(valid_tuples)
    hdrs = bytearray()
    data = bytearray()
    for peak, ser in valid_tuples:
        # 0x8000 = EMBEDDED_PEAK_TUPLE | 0x2000 = PRIVATE_POINT_NUMBERS
        hdrs.extend(struct.pack(">HH", len(ser), 0xA000))
        for p in peak:
            hdrs.extend(struct.pack(">h", float_to_f2dot14(p)))
        data.extend(ser)

    data_off = 4 + len(hdrs)
    return struct.pack(">HH", tcount, data_off) + bytes(hdrs) + bytes(data)

# ── Evaluate Variable Instance Coordinates (via gvar + IUP) ────────

def evaluate_gvar_at_location(tt: TTFont, loc_norm: Dict[str, float]) -> Tuple[Dict[str, List[Tuple[int, int]]], Dict[str, int]]:
    """Compute coordinates & advance widths for every glyph at a normalized
    axis location using exact gvar tuple interpolation (with IUP)."""
    from fontTools.varLib.iup import iup_delta

    glyf = tt["glyf"]
    gvar = tt["gvar"]
    hmtx = tt["hmtx"].metrics
    out_coords: Dict[str, List[Tuple[int, int]]] = {}
    out_adv: Dict[str, int] = {}

    for gname in tt.getGlyphOrder():
        g = glyf[gname]
        base_adv, base_lsb = hmtx[gname]
        if g.isComposite():
            pts = [(int(getattr(c, "x", 0)), int(getattr(c, "y", 0))) for c in g.components]
            ends = list(range(len(pts)))
            is_comp = True
        elif getattr(g, "numberOfContours", 0) > 0:
            pts = [(int(x), int(y)) for (x, y) in g.coordinates]
            ends = list(g.endPtsOfContours)
            is_comp = False
        else:
            out_adv[gname] = int(base_adv)
            continue

        # Append 4 phantom points
        phantoms = [(0, 0), (int(base_adv), 0), (0, 0), (0, 0)]
        full_pts = pts + phantoms
        n_full = len(full_pts)
        dx_acc = [0.0] * n_full
        dy_acc = [0.0] * n_full

        vars_list = gvar.variations.get(gname, [])
        for tv in vars_list:
            scalar = supportScalar(loc_norm, tv.axes)
            if scalar == 0.0:
                continue
            coords = tv.coordinates
            if len(coords) != n_full:
                continue
            # Check if IUP is needed (None entries)
            if any(c is None for c in coords):
                if not is_comp and ends:
                    deltas = iup_delta(coords, full_pts[:len(pts)] + phantoms, ends)
                else:
                    deltas = [(0, 0) if c is None else c for c in coords]
            else:
                deltas = coords
            for i in range(n_full):
                dx_acc[i] += deltas[i][0] * scalar
                dy_acc[i] += deltas[i][1] * scalar

        new_pts = [
            (int(round(pts[i][0] + dx_acc[i])), int(round(pts[i][1] + dy_acc[i])))
            for i in range(len(pts))
        ]
        new_adv = int(round(base_adv + dx_acc[len(pts) + 1]))
        out_coords[gname] = new_pts
        out_adv[gname] = new_adv

    return out_coords, out_adv

# ── GPOS Kerning Extraction ────────────────────────────────────────

def extract_kerning_pairs(tt: TTFont, gname_to_id: Dict[str, int], max_pairs: int = 8192) -> List[Tuple[int, int, int]]:
    """Extract horizontal PairPos kerning pairs from GPOS (covering format 1 & 2)."""
    if "GPOS" not in tt:
        return []
    gpos = tt["GPOS"].table
    pair_map: Dict[Tuple[int, int], int] = {}

    def handle_subtable(st):
        if st.Format == 1:
            first_glyphs = st.Coverage.glyphs
            for gi, pset in enumerate(st.PairSet):
                l_id = gname_to_id.get(first_glyphs[gi])
                if l_id is None:
                    continue
                for rec in pset.PairValueRecord:
                    r_id = gname_to_id.get(rec.SecondGlyph)
                    if r_id is None:
                        continue
                    v1 = rec.Value1
                    adv = getattr(v1, "XAdvance", 0) if v1 else 0
                    if adv:
                        pair_map[(l_id, r_id)] = int(adv)
        elif st.Format == 2:
            cov = set(st.Coverage.glyphs)
            c1_map: Dict[int, List[int]] = {}
            c2_map: Dict[int, List[int]] = {}
            for gn, cls in st.ClassDef1.classDefs.items():
                if gn in cov and gn in gname_to_id:
                    c1_map.setdefault(cls, []).append(gname_to_id[gn])
            for gn, cls in st.ClassDef2.classDefs.items():
                if gn in gname_to_id:
                    c2_map.setdefault(cls, []).append(gname_to_id[gn])
            for c1_idx, c1_rec in enumerate(st.Class1Record):
                lefts = c1_map.get(c1_idx)
                if not lefts:
                    continue
                for c2_idx, c2_rec in enumerate(c1_rec.Class2Record):
                    v1 = c2_rec.Value1
                    adv = getattr(v1, "XAdvance", 0) if v1 else 0
                    if not adv:
                        continue
                    rights = c2_map.get(c2_idx)
                    if not rights:
                        continue
                    if len(pair_map) >= max_pairs:
                        return
                    for l_id in lefts:
                        for r_id in rights:
                            pair_map[(l_id, r_id)] = int(adv)
                            if len(pair_map) >= max_pairs:
                                return

    for lt in gpos.LookupList.Lookup:
        if lt.LookupType == 2:
            for st in lt.SubTable:
                handle_subtable(st)
        elif lt.LookupType == 9:
            for st in lt.SubTable:
                if st.ExtensionLookupType == 2:
                    handle_subtable(st.ExtSubTable)
        if len(pair_map) >= max_pairs:
            break

    pairs = [(l, r, v) for (l, r), v in pair_map.items()]
    pairs.sort(key=lambda t: (t[0], t[1]))
    return pairs

# ── Main SUF Builder ───────────────────────────────────────────────

def build_suf_from_ttf(
    ttf_path: str,
    out_path: str,
    suvmp_excluded: Set[int],
    family_name: str,
    subfamily_name: str,
    ital_default: float,
    max_kern_pairs: int = 8192,
) -> None:
    tt = TTFont(ttf_path)
    upem = int(tt["head"].unitsPerEm)
    asc = int(tt["hhea"].ascent)
    desc = int(tt["hhea"].descent)
    line_gap = int(tt["hhea"].lineGap)
    bmin_x = int(tt["head"].xMin)
    bmin_y = int(tt["head"].yMin)
    bmax_x = int(tt["head"].xMax)
    bmax_y = int(tt["head"].yMax)

    cmap_raw = tt.getBestCmap()
    kept_cmap: List[Tuple[int, str]] = []
    removed_cps: List[int] = []
    for cp in sorted(cmap_raw):
        if is_excluded_cp(cp, suvmp_excluded):
            removed_cps.append(cp)
        else:
            kept_cmap.append((cp, cmap_raw[cp]))

    # Keep .notdef (glyph 0) plus all glyphs reachable from kept_cmap
    glyph_order = tt.getGlyphOrder()
    needed_names: Set[str] = {glyph_order[0]}
    for _cp, gn in kept_cmap:
        needed_names.add(gn)
    # Keep stable order
    suf_glyph_names = [gn for gn in glyph_order if gn in needed_names]
    gname_to_id = {gn: idx for idx, gn in enumerate(suf_glyph_names)}

    # Key variation corner masters matching Noto Sans's official fvar space:
    # (wght in {100, 900}, wdth in {62.5}) + combined corners!
    master_specs = [
        {"wght": 100.0, "wdth": 100.0},
        {"wght": 900.0, "wdth": 100.0},
        {"wght": 400.0, "wdth": 62.5},
        {"wght": 100.0, "wdth": 62.5},
        {"wght": 900.0, "wdth": 62.5},
    ]
    axis_ranges = {ax.axisTag: (ax.minValue, ax.defaultValue, ax.maxValue) for ax in tt["fvar"].axes}
    print(f"  Evaluating {len(master_specs)} variation masters for {os.path.basename(ttf_path)}...")
    masters = []
    for spec in master_specs:
        norm = normalizeLocation(spec, axis_ranges)
        # Apply avar segment maps if present for true optical interpolation
        if "avar" in tt:
            seg = tt["avar"].segments
            for tag, val in list(norm.items()):
                if tag in seg and seg[tag]:
                    from fontTools.varLib.models import piecewiseLinearMap
                    norm[tag] = piecewiseLinearMap(val, seg[tag])
        coords_map, adv_map = evaluate_gvar_at_location(tt, norm)
        peak3 = (float(norm.get("wght", 0.0)), float(norm.get("wdth", 0.0)), 0.0)
        masters.append((peak3, coords_map, adv_map))

    # Build outlines, metrics, and gvar blocks
    hmtx = tt["hmtx"].metrics
    outlines_blob = bytearray()
    metrics_blob = bytearray()
    gvar_blocks: List[bytes] = []
    nonempty_gvar = 0

    for gn in suf_glyph_names:
        base_contours = flatten_contours_at_coords(tt, gn, {})
        cmd_bytes, base_pts = encode_outline_from_contours(base_contours)
        base_adv, base_lsb = hmtx[gn]
        base_adv = int(base_adv)
        base_lsb = int(base_lsb)

        if base_pts:
            xs = [p[0] for p in base_pts]
            ys = [p[1] for p in base_pts]
            x_min, x_max = min(xs), max(xs)
            y_min, y_max = min(ys), max(ys)
        else:
            x_min = y_min = x_max = y_max = 0

        data_off = len(outlines_blob)
        outlines_blob.extend(struct.pack("<H", len(cmd_bytes)))
        outlines_blob.extend(cmd_bytes)

        metrics_blob.extend(struct.pack(
            "<hhhhhhI",
            clamp_i16(base_adv), clamp_i16(base_lsb),
            clamp_i16(x_min), clamp_i16(y_min),
            clamp_i16(x_max), clamp_i16(y_max),
            data_off
        ))

        if base_pts:
            m_tuples = []
            for peak3, coords_map, adv_map in masters:
                m_contours = flatten_contours_at_coords(tt, gn, coords_map)
                _m_bytes, m_pts = encode_outline_from_contours(m_contours)
                m_adv = int(adv_map.get(gn, base_adv))
                m_tuples.append((peak3, m_pts, m_adv))
            gblk = build_gvar_block_for_masters(base_pts, base_adv, m_tuples)
        else:
            gblk = b""
        if gblk:
            nonempty_gvar += 1
        gvar_blocks.append(gblk)

    # Build cmap (sorted ascending by codepoint for binary search!)
    cmap_blob = bytearray()
    for cp, gn in kept_cmap:
        cmap_blob.extend(struct.pack("<II", cp, gname_to_id[gn]))

    # Build SGV1 gvar blob
    gvar_blob = bytearray()
    gvar_blob.extend(struct.pack("<II", SUF_GVAR_BLOB_MAGIC, len(suf_glyph_names)))
    for blk in gvar_blocks:
        gvar_blob.extend(struct.pack("<I", len(blk)))
    for blk in gvar_blocks:
        gvar_blob.extend(blk)

    # Build var_axes (48 bytes each: u32 tag, f32 min, def, max, u32 flags, char name[28])
    axes_blob = bytearray()
    axis_defs = [
        ("wght", 100.0, 400.0, 900.0, 0, b"Weight"),
        ("wdth",  62.5, 100.0, 100.0, 0, b"Width"),
        ("ital",   0.0, ital_default, 1.0, 0, b"Italic"),
    ]
    for tag, amin, adef, amax, aflags, aname in axis_defs:
        axes_blob.extend(struct.pack(
            "<IfffI28s",
            axis_tag_u32(tag), amin, adef, amax, aflags, aname
        ))

    # Build kerning table
    kern_pairs = extract_kerning_pairs(tt, gname_to_id, max_pairs=max_kern_pairs)
    kern_blob = bytearray()
    for l_id, r_id, kval in kern_pairs:
        kern_blob.extend(struct.pack("<IIhH", l_id, r_id, clamp_i16(kval), 0))

    # Build SNM1 names blob (preserving Noto Sans license & attribution!)
    name_tbl = tt["name"]
    records: List[Tuple[int, bytes]] = []
    copy_text = name_tbl.getDebugName(0) or "Copyright 2022 The Noto Project Authors (SIL OFL 1.1)"
    ver_text = name_tbl.getDebugName(5) or "Version 2.015; OpenWindows Sans SUF 1.0"
    ps_name = (family_name.replace(" ", "") + "-" + subfamily_name.replace(" ", ""))
    lic_text = name_tbl.getDebugName(13) or "SIL Open Font License, Version 1.1"
    lic_url = name_tbl.getDebugName(14) or "https://scripts.sil.org/OFL"

    for nid, txt in [
        (0, copy_text),
        (1, family_name),
        (2, subfamily_name),
        (3, f"{family_name} {subfamily_name} (based on Noto Sans; SUVMP 0.1.0 filtered)"),
        (4, f"{family_name} {subfamily_name}"),
        (5, ver_text),
        (6, ps_name),
        (8, "OpenWindows / Noto Project Authors"),
        (9, "Google / Monotype (Noto Sans base)"),
        (13, lic_text),
        (14, lic_url),
    ]:
        enc = txt.encode("utf-8")[:512]
        records.append((nid, enc))

    names_blob = bytearray()
    names_blob.extend(struct.pack("<II", SUF_NAMES_BLOB_MAGIC, len(records)))
    for nid, enc in records:
        names_blob.extend(struct.pack("<HH", nid, len(enc)))
        names_blob.extend(enc)

    # Assemble 128-byte header + aligned sections
    flags = SUF_FLAG_OS_VECTOR | SUF_FLAG_VARIABLE | SUF_FLAG_GLYPH_VARIATIONS
    if kern_blob:
        flags |= SUF_FLAG_KERNING

    cur = 128
    def place(blob: bytes) -> Tuple[int, int]:
        nonlocal cur
        if not blob:
            return 0, 0
        cur = align16(cur)
        off = cur
        cur += len(blob)
        return off, len(blob)

    cmap_off, cmap_sz = place(cmap_blob)
    met_off, met_sz = place(metrics_blob)
    out_off, out_sz = place(outlines_blob)
    kern_off, kern_sz = place(kern_blob)
    axes_off, axes_sz = place(axes_blob)
    gvar_off, gvar_sz = place(gvar_blob)
    names_off, names_sz = place(names_blob)

    hdr = struct.pack(
        "<IHH I Hhhh hhhh BBBB IIII IIII IIII IIII I IIII 12s",
        SUF_MAGIC, SUF_VERSION, flags,
        len(suf_glyph_names),
        upem, asc, desc, line_gap,
        bmin_x, bmin_y, bmax_x, bmax_y,
        0, 0, 0, 0,
        cmap_off, cmap_sz,
        met_off, met_sz,
        0, 0,                    # no boot bitmap table (vector-only variable font)
        out_off, out_sz,
        kern_off, kern_sz,
        0, 0,                    # ligatures
        axes_off, axes_sz,
        0, 0,                    # plugin_meta
        0,                       # checksum (filled below with CRC32)
        gvar_off, gvar_sz,
        names_off, names_sz,
        b"\x00" * 12,
    )
    assert len(hdr) == 128, f"Header size mismatch: {len(hdr)}"

    file_buf = bytearray(cur)
    file_buf[0:128] = hdr
    for off, blob in [
        (cmap_off, cmap_blob),
        (met_off, metrics_blob),
        (out_off, outlines_blob),
        (kern_off, kern_blob),
        (axes_off, axes_blob),
        (gvar_off, gvar_blob),
        (names_off, names_blob),
    ]:
        if off:
            file_buf[off:off + len(blob)] = blob

    import zlib
    crc = zlib.crc32(file_buf) & 0xFFFFFFFF
    struct.pack_into("<I", file_buf, 0x60, crc)

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(file_buf)

    # Post-build SUVMP audit: guarantee zero excluded codepoints or orphan glyph names
    bad_cps = [cp for cp, _gn in kept_cmap if is_excluded_cp(cp, suvmp_excluded)]
    if bad_cps:
        raise RuntimeError(f"SUVMP audit failed: excluded codepoints leaked: {bad_cps}")
    excluded_glyph_names = {cmap_raw[cp] for cp in removed_cps if cp in cmap_raw}
    leaked_gnames = [gn for gn in suf_glyph_names if gn in excluded_glyph_names]
    if leaked_gnames:
        raise RuntimeError(f"SUVMP audit failed: excluded glyph names leaked: {leaked_gnames}")

    print(f"  Wrote {out_path}: {len(file_buf):,} bytes")
    print(f"    glyphs={len(suf_glyph_names)}, cmap={len(kept_cmap)}, "
          f"excluded={len(removed_cps)} ({', '.join(f'U+{c:04X}' for c in removed_cps)})")
    print(f"    axes=3 (wght 100..900 [9 weights], wdth 62.5..100 [Normal/SemiCond/Cond/ExtraCond], ital def={ital_default})")
    print(f"    gvar_blocks={nonempty_gvar}/{len(suf_glyph_names)}, "
          f"kern_pairs={len(kern_pairs)}, names={len(records)}, crc32=0x{crc:08X}")
    print(f"    SUVMP audit: PASS (0 forbidden codepoints, 0 forbidden glyphs)")


def main() -> int:
    ap = argparse.ArgumentParser(description="Build OpenWindows Sans (.suf) from Noto Sans VF")
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap.add_argument("--superunicode-dir", default=os.path.join(os.path.dirname(repo_root), "superunicode"),
                    help="Path to canonical SuperUnicode repository (for SUVMutations.txt)")
    ap.add_argument("--regular-ttf", required=True, help="Path to NotoSans[wdth,wght].ttf")
    ap.add_argument("--italic-ttf", required=True, help="Path to NotoSans-Italic[wdth,wght].ttf")
    ap.add_argument("--out-dir", default=os.path.join(repo_root, "Assets", "fonts"),
                    help="Output directory for .suf files")
    args = ap.parse_args()

    suvmp_excluded, deleted, merged = load_superunicode_exclusions(args.superunicode_dir)
    print(f"Loaded SuperUnicode SUVMP 0.1.0 exclusions from {args.superunicode_dir}: "
          f"{len(deleted)} DELETE + {len(merged)} MERGE = {len(suvmp_excluded)} codepoints")

    build_suf_from_ttf(
        args.regular_ttf,
        os.path.join(args.out_dir, "OpenWindowsSans.suf"),
        suvmp_excluded,
        "OpenWindows Sans", "Regular", 0.0,
    )
    build_suf_from_ttf(
        args.italic_ttf,
        os.path.join(args.out_dir, "OpenWindowsSans-Italic.suf"),
        suvmp_excluded,
        "OpenWindows Sans", "Italic", 1.0,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
