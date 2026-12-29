"""The draw states (blending, depth, culling, stencil) of the materials in a game's files, read before it ever ran.

Nintendo's model formats (CGFX, BCH) keep each material's part of the GPU's command list ready made: the words that set
the fixed functions are in it as the GPU takes them, a parameter, then a header (register, bytes written, how many
more). They are looked for by their headers, so that a format holding such lists serves without being known."""
import collections, re, struct

# a command writing registers 0x100, 0x101 and on: the operation and the blending's factors
BLENDING = re.compile(rb"\x00\x01[\x0f\x1f\x2f\x3f\x4f\x5f\x6f\x7f][\x80-\x87]", re.S)
AROUND = 24  # words either way in which the other settings of the same material are
FACTORS = {0: 1, 1: 2, 2: 3, 3: 4, 4: 7, 5: 8, 6: 5, 7: 6, 8: 9, 9: 10, 10: 12, 11: 13, 12: 12, 13: 13, 14: 11, 15: 2}
COMPARE = (1, 8, 3, 6, 2, 4, 5, 7)


def material_states(data):
    """the sets of 19 words (engine/src/renderer.cpp, state_words) of the materials in a block of bytes"""
    raw = set()
    for m in BLENDING.finditer(data):
        at = m.start()
        if at & 3 or at < 4 * AROUND or at + 4 * AROUND + 4 > len(data):
            continue
        raw.add(data[at - 4 * AROUND:at + 4 * AROUND])
    states = set()
    for block in raw:
        w = struct.unpack(f"<{2 * AROUND}I", block)
        operation, factors = w[AROUND - 1], w[AROUND + 1]
        if operation & 0xFCFC or factors & 0xF8F8:
            continue
        near = lambda register, mask: min((i for i in range(1, 2 * AROUND) if w[i] & 0xFFFF == register and w[i] >> 16 & mask == mask
                                           and w[i] >> 20 & 0x7F0 == 0), key=lambda i: abs(i - AROUND), default=None)
        depth, cull = near(0x107, 1), near(0x040, 1)
        if depth is None or cull is None or operation & 3:
            continue
        test = w[depth - 1]
        written = test >> 12 & 1 if w[depth] >> 16 & 2 else w[depth - 2] >> 1 & 1  # CGFX: a flag of its own before it
        s = [{0: 1, 1: 2, 2: 3}.get(w[cull - 1] & 3, 1), 1, 15] + [0] * 16
        if operation >> 8 & 1 and factors & 0xFFFF0707 != 0x01010000:
            s[3] = 1
            for i, shift in ((4, 0), (7, 8)):
                kind = factors >> shift & 7
                s[i:i + 3] = [kind + 1 if kind < 5 else 1, FACTORS[factors >> 16 + shift & 15], FACTORS[factors >> 20 + shift & 15]]
                if kind in (3, 4):  # minimum and maximum take no factors
                    s[i + 1:i + 3] = [2, 2]
        s[10], s[11] = written, COMPARE[test >> 4 & 7] if test & 1 else 8
        states.add(tuple(s))
    return states


def common_states(folder, count=96):
    """what most games draw with, from the lists of those played (known_states), the commonest first"""
    games = collections.Counter()
    for path in folder.glob("*.generic"):
        data = path.read_bytes()
        states = {struct.unpack_from("<19I", data, at + 8) for at in range(0, len(data) - 83, 84)}
        games.update(s for s in states if s[0] >> 8 == 0)  # (not a shadow map's or a cube's)
    return [s for s, _ in sorted(games.items(), key=lambda g: (-g[1], g[0]))[:count]]


def record(state, usual=0):
    """as a list of draw states keeps it: no program in particular (1: not even this game's), then its words"""
    return struct.pack("<Q19I", usual, *state)


# The games whose draw states are known, by the three letters of their product code that every region shares (CTR-P-
# and those, then a letter for the region; the codes as 3dsdb.com lists them)
CODES = """
    A2A 00040000001B5000, A2B 00040000001B5100, A3R 00040000001D1500, A98 00040000001C1E00, A9A 00040000001BFB00,
    A9E 00040000001CF400, ABE 000400000007AF00, ACC 0004000000066C00, ACC 0004000000066D00, ACM 0004000000054900,
    AD7 000400000018F000, ADQ 00040000001B4F00, AE4 0004000000112F00, AED 0004000000113000, AFE 000400000009F100,
    AG5 00040000000A5F00, AGA 000400000007C800, AGG 0004000000076500, AJ3 00040000000DCE00, AJ8 00040000001C2100,
    AJH 00040000001A0500, AJJ 00040000001B4100, AJN 00040000001A4200, AJR 0004000000125600, AKD 0004000000030200,
    ALZ 00040000001D6800, AMK 0004000000030700, ANP 0004000000136C00, ANR 0004000000049100, APD 00040000000BA900,
    AQE 0004000000033600, ARA 0004000000136D00, ARE 0004000000053F00, ASM 0004000000038900, ASV 000400000005AA00,
    AT3 0004000000183600, ATA 0004000000111C00, ATS 00040000000F8200, AUN 0004000000188D00, AWX 00040000001D1C00,
    AXB 00040000000F7B00, AXC 00040000000EE000, AXG 00040000000F7F00, AXS 00040000000F7D00, AY6 0004000000132500,
    AYM 00040000000D9000, AYN 0004000000132800, AYT 00040000000CCF00, AYW 0004000000167800, AZG 0004000000137800,
    BAA 000400000019BE00, BAG 00040000001A4900, BAL 000400000010C000, BC2 00040000001AD400, BCA 0004000000175200,
    BE4 00040000001D1F00, BFX 0004000000179500, BGN 00040000001D1A00, BGX 000400000017E300, BHR 00040000001C4D00,
    BND 0004000000164800, BNE 0004000000175E00, BPC 00040000000D0900, BPJ 000400000018A500, BPU 0004000000197500,
    BPX 0004000000174400, BQ8 000400000018F200, BRC 00040000001AF800, BRM 00040000001B9000, BSE 000400000017BB00,
    BTR 00040000000FC600, BXL 0004000000162F00, BYG 000400000019AB00, BYH 000400000019AC00, BYS 00040000001B2900,
    BZH 000400000017EB00, BZL 00040000000EC400, BZP 00040000001CB200, EA3 0004000000177000, EAA 0004000000198F00,
    ECF 0004000000185A00, ECL 000400000011C500, ECR 000400000011C400, EDH 000400000014F200, EK2 0004000000055E00,
    EKJ 0004000000055D00, JBW 00040000000AE800, JK3 00040000000A2E00, JKT 00040000000C2300, JYL 000400000012C900
"""


def same_game(product, folder):
    """the lists of draw states of a game's other regions: they draw with the same, whatever their code's addresses"""
    parts = product.strip("\0 ").split("-")
    if len(parts) != 3 or parts[0] not in ("CTR", "KTR") or len(parts[2]) != 4:
        return []
    titles = [title for code, title in (entry.split() for entry in CODES.split(",")) if code == parts[2][:3]]
    return sorted(path for title in titles for path in folder.glob(f"{title}-*.generic"))
