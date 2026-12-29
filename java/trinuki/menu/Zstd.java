package trinuki.menu;

import java.io.IOException;
import java.nio.ByteBuffer;

// Zstandard, only to read: a whole frame at once into an array (RFC 8878, written from its text). Over it, the seekable
// format of Zstandard's contrib folder: frames one after the other and a table of their sizes at the end.
final class Zstd {
  private static final int BIG = 32 << 20; // the largest frame taken: it is held in memory

  static final class Seekable extends Source {
    private final Source of;
    private final long[] packedAt, at; // where each frame starts, packed and not; one more, their ends
    private byte[] in = new byte[0], out = new byte[0];
    private int held = -1;
    private final Zstd z = new Zstd();

    /** of: the frames and their table, which ends it; what comes before the first frame is left out. */
    Seekable(Source of) throws IOException {
      ByteBuffer foot = of.size() < 17 ? null : of.chunk(of.size() - 9, 9);
      if (foot == null || foot.getInt(5) != 0x8F92EAB1) throw new Refused(Refused.CUT);
      long n = Source.u32(foot, 0);
      int entry = foot.get(4) < 0 ? 12 : 8;
      long table = n * entry + 17; // with its frame's header and its end
      if (n == 0 || n > 4 << 20 || table > of.size()) throw new Refused(Refused.DAMAGED);
      this.of = of;
      packedAt = new long[(int) n + 1];
      at = new long[(int) n + 1];
      byte[] piece = new byte[entry * 4096];
      ByteBuffer t = ByteBuffer.wrap(piece).order(java.nio.ByteOrder.LITTLE_ENDIAN);
      long from = of.size() - 9 - n * entry;
      for (int i = 0; i < n; ++i) {
        int k = i % 4096;
        if (k == 0) of.read(from + (long) i * entry, piece, 0, (int) Math.min(piece.length, (n - i) * entry));
        long a = Source.u32(t, k * entry), b = Source.u32(t, k * entry + 4);
        if (a > BIG + (BIG >> 6) || b > BIG) throw new Refused("This compressed file was made in blocks too large to read. Compress it again, or use the ROM uncompressed.");
        packedAt[i + 1] = packedAt[i] + a;
        at[i + 1] = at[i] + b;
      }
      long start = of.size() - table - packedAt[(int) n];
      if (start < 0) throw new Refused(Refused.CUT);
      for (int i = 0; i <= n; ++i) packedAt[i] += start;
    }

    @Override long size() { return at[at.length - 1]; }

    @Override int some(long where, byte[] b, int off, int n) throws IOException {
      if (where >= size()) return -1;
      if (held < 0 || where < at[held] || where >= at[held + 1]) {
        int low = 0, high = at.length - 2; // the last frame that starts there or before
        while (low < high) {
          int middle = (low + high + 1) >>> 1;
          if (at[middle] <= where) low = middle;
          else high = middle - 1;
        }
        held = -1;
        int packed = (int) (packedAt[low + 1] - packedAt[low]), size = (int) (at[low + 1] - at[low]);
        if (in.length < packed + 8) in = new byte[packed + 8];
        if (out.length < size) out = new byte[size];
        of.read(packedAt[low], in, 0, packed);
        try {
          z.frame(in, packed, out, size);
        } catch (IndexOutOfBoundsException e) { // what the checks let through: noise in place of a frame
          throw new Refused(Refused.DAMAGED);
        }
        held = low;
      }
      n = (int) Math.min(n, at[held + 1] - where);
      System.arraycopy(out, (int) (where - at[held]), b, off, n);
      return n;
    }
  }

  // ---- a frame ----

  private static final int[] LL_BASE = {16, 18, 20, 22, 24, 28, 32, 40, 48, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536},
      LL_BITS = {1, 1, 1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16},
      ML_BASE = {35, 37, 39, 41, 43, 47, 51, 59, 67, 83, 99, 131, 259, 515, 1027, 2051, 4099, 8195, 16387, 32771, 65539},
      ML_BITS = {1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  private static final int[] LL_USUAL = {4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1},
      OF_USUAL = {1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1},
      ML_USUAL = {1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
          -1, -1, -1, -1, -1, -1, -1};

  private byte[] in, out;
  private int inEnd, o, oEnd;
  private final byte[] literals = new byte[128 << 10];
  private int literalCount;
  private final int[] huffman = new int[1 << 11]; // for the next bits: a symbol, its length above it
  private int huffmanBits; // 0: none yet
  private final Table ll = new Table(9), of = new Table(8), ml = new Table(9), weights = new Table(6);
  private int rep0, rep1, rep2;

  private static Refused damaged() { return new Refused(Refused.DAMAGED); }

  private int le(int at, int bytes) throws Refused {
    if (at + bytes > inEnd) throw damaged();
    int v = 0;
    for (int i = 0; i < bytes; ++i) v |= (in[at + i] & 0xFF) << 8 * i;
    return v;
  }

  /** One frame of size bytes into out: exactly outSize bytes. The array in has eight more bytes than the frame. */
  void frame(byte[] in, int size, byte[] out, int outSize) throws Refused {
    this.in = in;
    this.out = out;
    inEnd = size;
    o = 0;
    oEnd = outSize;
    if (size >= 4 && (le(0, 4) & 0xFFFFFFF0) == 0x184D2A50 && outSize == 0) return; // skippable: something else's
    if (le(0, 4) != 0xFD2FB528) throw damaged();
    int d = le(4, 1), p = 5;
    boolean single = (d & 0x20) != 0;
    if ((d & 8) != 0) throw damaged(); // reserved
    if (!single) ++p; // the window's size: the whole frame is at hand
    int id = (d & 3) == 3 ? 4 : d & 3;
    if (le(p, id) != 0) throw damaged(); // made with a dictionary
    int content = d >> 6 == 0 ? single ? 1 : 0 : 1 << (d >> 6);
    p += id + content; // the content's size: the table's is the one held to
    huffmanBits = 0;
    ll.log = of.log = ml.log = -1;
    rep0 = 1;
    rep1 = 4;
    rep2 = 8;
    for (boolean last = false; !last;) {
      int h = le(p, 3), n = h >> 3;
      p += 3;
      last = (h & 1) != 0;
      switch (h >> 1 & 3) {
      case 0:
        if (n > inEnd - p || n > oEnd - o) throw damaged();
        System.arraycopy(in, p, out, o, n);
        o += n;
        p += n;
        break;
      case 1:
        if (n > oEnd - o) throw damaged();
        java.util.Arrays.fill(out, o, o + n, (byte) le(p, 1));
        o += n;
        ++p;
        break;
      case 2:
        if (n > inEnd - p) throw damaged();
        block(p, p + n);
        p += n;
        break;
      default:
        throw damaged();
      }
    }
    if (o != oEnd) throw damaged();
  }

  private void block(int p, int end) throws Refused {
    p = literals(p, end);
    if (p >= end) throw damaged();
    int count = in[p++] & 0xFF;
    if (count == 255) {
      count = le(p, 2) + 0x7F00;
      p += 2;
    } else if (count >= 128) count = (count - 128 << 8) + le(p++, 1);
    int l = 0; // the literals used
    if (count > 0) {
      int modes = le(p++, 1);
      if ((modes & 3) != 0) throw damaged();
      p = table(ll, modes >> 6, p, end, LL_USUAL, 6, 35);
      p = table(of, modes >> 4 & 3, p, end, OF_USUAL, 5, 31);
      p = table(ml, modes >> 2 & 3, p, end, ML_USUAL, 6, 52);
      back(p, end);
      int a = bits(ll.log), b = bits(of.log), c = bits(ml.log);
      for (int i = 0; i < count; ++i) {
        int code = of.symbol[b], offset = code > 24 ? bits(code - 16) << 16 | bits(16) : bits(code);
        if (code == 31) throw damaged(); // over two gigabytes away
        offset += 1 << code;
        int m = ml.symbol[c], match = m < 32 ? m + 3 : ML_BASE[m - 32] + bits(ML_BITS[m - 32]);
        int t = ll.symbol[a], run = t < 16 ? t : LL_BASE[t - 16] + bits(LL_BITS[t - 16]);
        if (offset > 3) {
          offset -= 3;
          rep2 = rep1;
          rep1 = rep0;
          rep0 = offset;
        } else { // one of the last three
          int which = offset - (run == 0 ? 0 : 1);
          offset = which == 0 ? rep0 : which == 1 ? rep1 : which == 2 ? rep2 : rep0 - 1;
          if (which > 1) rep2 = rep1;
          if (which > 0) rep1 = rep0;
          rep0 = offset;
        }
        if (i < count - 1) {
          a = ll.base[a] + bits(ll.bits[a]);
          c = ml.base[c] + bits(ml.bits[c]);
          b = of.base[b] + bits(of.bits[b]);
        }
        if (left < 0 || run > literalCount - l || run + match > oEnd - o) throw damaged();
        System.arraycopy(literals, l, out, o, run);
        l += run;
        o += run;
        if (offset <= 0 || offset > o) throw damaged();
        if (offset >= match) System.arraycopy(out, o - offset, out, o, match);
        else for (int k = 0; k < match; ++k) out[o + k] = out[o + k - offset]; // over what it writes
        o += match;
      }
      if (left != 0) throw damaged();
    } else if (p != end) throw damaged();
    int rest = literalCount - l;
    if (rest > oEnd - o) throw damaged();
    System.arraycopy(literals, l, out, o, rest);
    o += rest;
  }

  private int literals(int p, int end) throws Refused {
    int h = le(p, 1), type = h & 3, format = h >> 2 & 3;
    if (type < 2) {
      int bytes = format == 1 ? 2 : format == 3 ? 3 : 1, n = le(p, bytes) >> (bytes == 1 ? 3 : 4);
      p += bytes;
      if (n > literals.length || (type == 0 ? n : 1) > end - p) throw damaged();
      if (type == 0) System.arraycopy(in, p, literals, 0, n);
      else java.util.Arrays.fill(literals, 0, n, in[p]);
      literalCount = n;
      return p + (type == 0 ? n : 1);
    }
    int bytes = format < 2 ? 3 : format + 2, wide = format < 2 ? 10 : format == 2 ? 14 : 18;
    long v = le(p, Math.min(4, bytes)) & 0xFFFFFFFFL | (bytes == 5 ? (long) le(p + 4, 1) << 32 : 0);
    int n = (int) (v >> 4) & (1 << wide) - 1, packed = (int) (v >> 4 + wide) & (1 << wide) - 1;
    p += bytes;
    if (n > literals.length || packed > end - p) throw damaged();
    int stop = p + packed;
    if (type == 2) p = huffman(p, stop);
    else if (huffmanBits == 0) throw damaged();
    if (format == 0) stream(p, stop, 0, n);
    else {
      if (stop - p < 6 || n < 4) throw damaged();
      int a = p + 6 + le(p, 2), b = a + le(p + 2, 2), c = b + le(p + 4, 2), part = (n + 3) / 4;
      if (c > stop || 3 * part > n) throw damaged();
      stream(p + 6, a, 0, part);
      stream(a, b, part, 2 * part);
      stream(b, c, 2 * part, 3 * part);
      stream(c, stop, 3 * part, n);
    }
    literalCount = n;
    return stop;
  }

  // the Huffman code, from its symbols' weights
  private int huffman(int p, int end) throws Refused {
    int h = le(p++, 1), n = 0;
    int[] w = new int[256];
    if (h >= 128) {
      n = h - 127;
      if ((n + 1) / 2 > end - p) throw damaged();
      for (int i = 0; i < n; ++i) w[i] = i % 2 == 0 ? in[p + i / 2] >> 4 & 15 : in[p + i / 2] & 15;
      p += (n + 1) / 2;
    } else {
      if (h > end - p) throw damaged();
      int from = described(weights, p, p + h, 6, 255);
      back(from, p + h);
      p += h;
      int a = bits(weights.log), b = bits(weights.log);
      if (left < 0) throw damaged();
      for (;;) { // two states in turns, until the bits run out
        if (n > 253) throw damaged();
        w[n++] = weights.symbol[a];
        a = weights.base[a] + bits(weights.bits[a]);
        if (left < 0) {
          w[n++] = weights.symbol[b];
          break;
        }
        w[n++] = weights.symbol[b];
        b = weights.base[b] + bits(weights.bits[b]);
        if (left < 0) {
          if (n > 254) throw damaged();
          w[n++] = weights.symbol[a];
          break;
        }
      }
    }
    int sum = 0;
    for (int i = 0; i < n; ++i) {
      if (w[i] > 11) throw damaged();
      sum += 1 << w[i] >> 1;
    }
    if (sum == 0) throw damaged();
    int max = 32 - Integer.numberOfLeadingZeros(sum), rest = (1 << max) - sum;
    if (max > 11 || Integer.bitCount(rest) != 1) throw damaged();
    w[n++] = Integer.numberOfTrailingZeros(rest) + 1; // the last one's follows from the others'
    int at = 0;
    for (int weight = 1; weight <= max; ++weight)
      for (int s = 0; s < n; ++s)
        if (w[s] == weight) {
          int span = 1 << weight - 1;
          java.util.Arrays.fill(huffman, at, at + span, s | max + 1 - weight << 8);
          at += span;
        }
    if (at != 1 << max) throw damaged();
    huffmanBits = max;
    return p;
  }

  private void stream(int p, int end, int to, int stop) throws Refused {
    back(p, end);
    int bits = left, max = huffmanBits, mask = (1 << max) - 1;
    while (stop - to >= 5 && bits >= 64) { // five symbols a load: 55 bits at most, of 56 or more
      int q = p + (bits >> 3) - 7, have = 56 + (bits & 7), before = have;
      long v = word(q) & 0xFFFFFFFFL | (long) word(q + 4) << 32;
      for (int i = 0; i < 5; ++i) {
        int e = huffman[(int) (v >>> have - max) & mask];
        literals[to++] = (byte) e;
        have -= e >> 8;
      }
      bits -= before - have;
    }
    for (left = bits; to < stop;) {
      int e = huffman[left >= max ? peek(left - max, max) : left <= 0 ? 0 : peek(0, left) << max - left];
      literals[to++] = (byte) e;
      left -= e >> 8;
    }
    if (left != 0) throw damaged();
  }

  // ---- bits read from the end backwards; past the start they are zeros, and left goes below 0 ----

  private int first, left;

  private void back(int start, int end) throws Refused {
    if (start >= end || in[end - 1] == 0) throw damaged();
    first = start;
    left = (end - start) * 8 - 1 - Integer.numberOfLeadingZeros(in[end - 1] & 0xFF) + 24;
  }

  private int word(int at) { return in[at] & 0xFF | (in[at + 1] & 0xFF) << 8 | (in[at + 2] & 0xFF) << 16 | in[at + 3] << 24; }

  private int peek(int at, int n) { return word(first + (at >> 3)) >>> (at & 7) & (1 << n) - 1; }

  private int bits(int n) { // 24 at most
    left -= n;
    if (left >= 0) return peek(left, n);
    int have = left + n;
    return have <= 0 ? 0 : peek(0, have) << -left;
  }

  // ---- the tables of finite state entropy ----

  private static final class Table {
    int log = -1; // -1: none yet
    final byte[] symbol, bits;
    final int[] base;
    final int most;
    Table(int most) {
      this.most = most;
      symbol = new byte[1 << most];
      bits = new byte[1 << most];
      base = new int[1 << most];
    }

    void make(int[] share, int symbols, int log) {
      int size = 1 << log, high = size;
      int[] next = new int[symbols];
      for (int s = 0; s < symbols; ++s)
        if (share[s] == -1) {
          symbol[--high] = (byte) s;
          next[s] = 1;
        } else next[s] = share[s];
      int step = (size >> 1) + (size >> 3) + 3, at = 0;
      for (int s = 0; s < symbols; ++s)
        for (int i = 0; i < share[s]; ++i) {
          symbol[at] = (byte) s;
          do at = at + step & size - 1; while (at >= high);
        }
      for (int i = 0; i < size; ++i) {
        int n = next[symbol[i] & 0xFF]++, b = log - (31 - Integer.numberOfLeadingZeros(n));
        bits[i] = (byte) b;
        base[i] = (n << b) - size;
      }
      this.log = log;
    }
  }

  private int table(Table t, int mode, int p, int end, int[] usual, int usualLog, int last) throws Refused {
    switch (mode) {
    case 0:
      t.make(usual, usual.length, usualLog);
      return p;
    case 1:
      if (p >= end || (in[p] & 0xFF) > last) throw damaged();
      t.log = 0;
      t.symbol[0] = in[p];
      t.bits[0] = 0;
      t.base[0] = 0;
      return p + 1;
    case 2:
      return described(t, p, end, t.most, last);
    default:
      if (t.log < 0) throw damaged();
      return p;
    }
  }

  // a table written before what it codes: each symbol's share of the states
  private int described(Table t, int p, int end, int most, int last) throws Refused {
    first = p;
    if (p >= end) throw damaged();
    int log = (in[p] & 15) + 5, at = 4, s = 0, rest = 1 << log, limit = (end - p) * 8;
    if (log > most) throw damaged();
    int[] share = new int[last + 1];
    while (rest > 0) {
      if (s > last || at >= limit) throw damaged();
      int wide = 32 - Integer.numberOfLeadingZeros(rest + 1), low = (1 << wide - 1) - 1, spare = (1 << wide) - 2 - rest;
      int v = peek(at, wide);
      if ((v & low) < spare) {
        v &= low;
        at += wide - 1;
      } else {
        if (v > low) v -= spare;
        at += wide;
      }
      share[s++] = --v;
      rest -= Math.abs(v);
      if (v == 0)
        for (int k = 3; k == 3;) { // how many more have none
          if (at >= limit) throw damaged();
          k = peek(at, 2);
          at += 2;
          s += k;
        }
    }
    if (rest < 0 || at > limit || s > last + 1) throw damaged();
    t.make(share, s, log);
    return p + (at + 7) / 8;
  }
}
