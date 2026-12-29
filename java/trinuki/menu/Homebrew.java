package trinuki.menu;

import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

// A homebrew program (.3dsx, or the .elf it is made from) made an installed title: its code put at its address, a
// description of it (exheader) written, its icon and its files kept. Started as a title, a program of libctru reads its
// files as a title does, not from the .3dsx on the SD card. No Android in here.
final class Homebrew extends Import {
  private static final int PAGE = 0x1000, BASE = 0x100000, SMDH = 0x36C0, LARGEST_CODE = 64 << 20;
  private static final int EXEFS = 0xA00; // in the program: after its header and its description

  private byte[] code; // text, constants and data, each from a page of its own
  private int text, constants, data, bss; // their sizes; the last: more memory after the data, zeros
  private int base = BASE;
  private byte[] smdh;
  private Source files; // the RomFS's own file system (level 3); null: none
  private long id;

  // ---- .3dsx ----

  static Import of3dsx(Source f, String name) throws IOException {
    ByteBuffer h = ByteBuffer.wrap(new byte[0x2C]).order(ByteOrder.LITTLE_ENDIAN);
    f.read(0, h.array(), 0, 0x20);
    int head = h.getShort(4) & 0xFFFF, tableHead = h.getShort(6) & 0xFFFF;
    long text = Source.u32(h, 0x10), constants = Source.u32(h, 0x14), all = Source.u32(h, 0x18), bss = Source.u32(h, 0x1C);
    if (h.getInt(8) != 0 || head < 0x20 || tableHead < 8 || tableHead > 0x100 || bss > all) throw new Refused(Refused.DAMAGED);
    if (head >= 0x2C) f.read(0x20, h.array(), 0x20, 12);
    Homebrew p = new Homebrew();
    p.sizes(text, constants, all - bss, bss);
    long at = head + 3L * tableHead;
    int[] from = {0, page(p.text), page(p.text) + page(p.constants)}, size = {p.text, p.constants, p.data};
    ByteBuffer c = ByteBuffer.wrap(p.code).order(ByteOrder.LITTLE_ENDIAN);
    for (int s = 0; s < 3; at += size[s++]) f.read(at, p.code, from[s], size[s]);
    // each segment's two tables: words that hold an address, words that hold a distance from themselves
    long end = (long) from[2] + p.data + p.bss;
    for (int s = 0; s < 3; ++s) {
      ByteBuffer counts = f.chunk(head + (long) s * tableHead, 8);
      for (int kind = 0; kind < 2; ++kind) {
        long n = Source.u32(counts, 4 * kind);
        if (n * 4 > f.size() - at) throw new Refused(Refused.CUT);
        int word = 0; // in the segment
        for (ByteBuffer t = null; n > 0; --n, at += 4) {
          if (t == null || !t.hasRemaining()) t = f.chunk(at, (int) Math.min(n * 4, 65536));
          word += t.getShort() & 0xFFFF; // left as they are
          int patched = t.getShort() & 0xFFFF;
          if ((word + (long) patched) * 4 > size[s] + 3 & patched > 0) throw new Refused(Refused.DAMAGED);
          for (; patched > 0; --patched, ++word) {
            int place = from[s] + word * 4, v = c.getInt(place), way = v >>> 28;
            v &= 0xFFFFFFF; // an address as if the program started at 0, its segments one after the other
            if (v > end || way > kind) throw new Refused(Refused.DAMAGED);
            v = kind == 0 ? BASE + v : v - place;
            c.putInt(place, way == 1 ? v & 0x7FFFFFFF : v);
          }
        }
      }
    }
    if (head >= 0x2C) {
      long icon = Source.u32(h, 0x20), iconSize = Source.u32(h, 0x24), romfs = Source.u32(h, 0x28);
      if (icon != 0 && iconSize >= SMDH) {
        byte[] b = f.chunk(icon, SMDH).array();
        if (Source.magic(ByteBuffer.wrap(b), 0, "SMDH")) p.smdh = b;
      }
      if (romfs != 0) {
        if (romfs >= f.size()) throw new Refused(Refused.CUT);
        p.files = new Source.Part(f, romfs, f.size() - romfs);
        checkFiles(p.files);
      }
    }
    p.name(name);
    return p;
  }

  // the file system's header has where each of its tables is; its files' data, the last
  private static void checkFiles(Source r) throws IOException {
    ByteBuffer h = r.chunk(0, 0x28);
    if (h.getInt(0) != 0x28) throw new Refused(Refused.DAMAGED);
    for (int i = 4; i < 0x24; i += 8) if (Source.u32(h, i) + Source.u32(h, i + 4) > r.size()) throw new Refused(Refused.CUT);
    long at = Source.u32(h, 0x1C), end = at + Source.u32(h, 0x20), data = Source.u32(h, 0x24);
    // the last file's end: a copy cut short is found here, not in the middle of a game
    byte[] b = r.chunk(at, (int) Math.min(end - at, 16 << 20)).array();
    ByteBuffer t = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
    for (int i = 0; i + 0x20 <= b.length;) {
      long start = t.getLong(i + 8), size = t.getLong(i + 16);
      int letters = t.getInt(i + 0x1C);
      if (start < 0 || size < 0 || letters < 0 || letters > 0x1000) throw new Refused(Refused.DAMAGED);
      if (size > 0 && (start > r.size() || size > r.size() || data + start + size > r.size())) throw new Refused(Refused.CUT);
      i += 0x20 + (letters + 3 & ~3);
    }
  }

  // ---- .elf ----

  static Import ofElf(Source f, String name) throws IOException {
    ByteBuffer h = f.chunk(0, 0x34);
    if (h.get(4) != 1 || h.get(5) != 1 || h.getShort(0x12) != 40) throw new Refused("This .elf is not a 3DS program.");
    int entry = h.getInt(0x18), each = h.getShort(0x2A) & 0xFFFF, count = h.getShort(0x2C) & 0xFFFF;
    if (h.getShort(0x10) != 2 || each < 0x20 || count == 0 || count > 64) throw new Refused("This .elf is not a finished 3DS program.");
    ByteBuffer t = f.chunk(Source.u32(h, 0x1C), each * count);
    List<Integer> parts = new ArrayList<>();
    for (int i = 0; i < count; ++i) if (t.getInt(i * each) == 1 && t.getInt(i * each + 20) != 0) parts.add(i * each);
    parts.sort((a, b) -> Integer.compareUnsigned(t.getInt(a + 8), t.getInt(b + 8)));
    int[] which = {-1, -1, -1}; // text, constants, data: told by what may be done with them
    for (int at : parts) {
      int may = t.getInt(at + 24), kind = (may & 1) != 0 ? 0 : (may & 2) != 0 ? 2 : 1;
      if (which[kind] >= 0 || kind == 0 && (may & 2) != 0) throw new Refused("This .elf is laid out in a way Trinuki does not take. Choose the program's .3dsx or .cia.");
      which[kind] = at;
    }
    if (which[0] < 0) throw new Refused("This .elf is not a finished 3DS program.");
    long[] size = new long[3], where = new long[3], at = new long[3];
    long more = 0;
    for (int s = 0; s < 3; ++s) {
      if (which[s] < 0) continue;
      size[s] = Source.u32(t, which[s] + 16);
      where[s] = Source.u32(t, which[s] + 4);
      at[s] = Source.u32(t, which[s] + 8);
      long memory = Source.u32(t, which[s] + 20);
      if (memory < size[s]) throw new Refused(Refused.DAMAGED);
      if (s == 2) more = memory - size[s];
      else size[s] = memory; // read as far as the file has it
    }
    Homebrew p = new Homebrew();
    p.sizes(size[0], size[1], size[2], more);
    int[] from = {0, page(p.text), page(p.text) + page(p.constants)};
    if (at[0] < BASE || at[0] > 0x4000000 || at[0] % PAGE != 0 || entry != (int) at[0]
        || which[1] >= 0 && at[1] != at[0] + from[1] || which[2] >= 0 && at[2] != at[0] + from[2])
      throw new Refused("This .elf is laid out in a way Trinuki does not take. Choose the program's .3dsx or .cia.");
    p.base = (int) at[0];
    for (int s = 0; s < 3; ++s) if (which[s] >= 0) f.read(where[s], p.code, from[s], (int) Math.min(size[s], Source.u32(t, which[s] + 16)));
    p.name(name);
    return p;
  }

  // ---- both ----

  private static int page(int size) { return size + PAGE - 1 & -PAGE; }

  private void sizes(long text, long constants, long data, long bss) throws Refused {
    if (text == 0) throw new Refused(Refused.DAMAGED);
    // the console has 64 to 178 MB for a program: more is noise
    if (text + constants + data > LARGEST_CODE || bss > 256 << 20) throw new Refused("This program is too large for a 3DS: the file is damaged.");
    this.text = (int) text;
    this.constants = (int) constants;
    this.data = (int) data;
    this.bss = (int) bss;
    code = new byte[page(this.text) + page(this.constants) + page(this.data)];
  }

  // its title, for a program that does not say it; and its id: of its title and its author when it has them, so that a
  // newer version keeps the saves, else of its code
  private void name(String file) {
    MessageDigest d = Source.digest();
    boolean says = false;
    if (smdh != null) for (int i = 0; i < 0x80; ++i) says |= smdh[0x208 + i] != 0; // the English title
    if (says) {
      d.update(smdh, 0x208, 0x80);
      d.update(smdh, 0x388, 0x80);
    } else {
      String title = file.replaceAll("(?i)\\.(3dsx|elf|axf|z3dsx)$", "").replaceAll("[\\s_\\p{Cntrl}]+", " ").trim();
      if (smdh == null) smdh = Icon.smdh();
      title(smdh, title.isEmpty() ? "Homebrew" : title);
      d.update(code);
    }
    byte[] b = d.digest();
    // 0Exxxxxx: no game has it (retail stops far below), and 0F is the New 3DS's own
    id = 0x000400000E000000L | (b[0] & 0xFF) << 16 | (b[1] & 0xFF) << 8 | b[2] & 0xFF;
  }

  private static void title(byte[] smdh, String title) {
    ByteBuffer b = ByteBuffer.wrap(smdh).order(ByteOrder.LITTLE_ENDIAN);
    for (int language = 0; language < 12; ++language) {
      int at = 8 + language * 0x200;
      Arrays.fill(smdh, at, at + 0x200, (byte) 0);
      for (int i = 0; i < Math.min(title.length(), 0x3F); ++i) {
        b.putShort(at + 2 * i, (short) title.charAt(i));
        b.putShort(at + 0x80 + 2 * i, (short) title.charAt(i));
      }
      for (int i = 0; i < 8; ++i) b.putShort(at + 0x180 + 2 * i, (short) "Homebrew".charAt(i));
    }
  }

  private long exefsSize() { return 0x200 + Source.align(code.length, 0x200) + Source.align(SMDH, 0x200); }
  private long filesAt() { return Source.align(EXEFS + exefsSize(), PAGE); }
  private long blocks() { return Source.align(files.size(), PAGE) / PAGE; }
  private long lists() { return Source.align(blocks() * 32, PAGE); } // a digest of each block, in blocks of their own
  private long listsOfLists() { return Source.align(lists() / PAGE * 32, PAGE); } // and of those
  private long filesSize() { return files == null ? 0 : PAGE + blocks() * PAGE + listsOfLists() + lists(); }
  private long program() { return files == null ? Source.align(EXEFS + exefsSize(), 0x200) : filesAt() + filesSize(); }

  @Override long size() { return NCCH_AT + program(); }

  @Override void write(RandomAccessFile out, Progress p) throws IOException {
    byte[] filesHead = files == null ? null : files(out, NCCH_AT + filesAt(), p);
    byte[] about = about(), list = new byte[0x200];
    ByteBuffer t = ByteBuffer.wrap(list).order(ByteOrder.LITTLE_ENDIAN);
    int icon = (int) Source.align(code.length, 0x200);
    entry(t, 0, ".code", 0, code);
    entry(t, 1, "icon", icon, smdh);
    out.seek(NCCH_AT + EXEFS);
    out.write(list);
    out.write(code);
    out.seek(NCCH_AT + EXEFS + 0x200 + icon);
    out.write(smdh);
    if (files == null) out.setLength(size());

    ByteBuffer h = ByteBuffer.allocate(0x200).order(ByteOrder.LITTLE_ENDIAN);
    put(h, 0x100, "NCCH");
    h.putInt(0x104, (int) (program() / 0x200));
    h.putLong(0x108, id);
    h.putShort(0x112, (short) 2);
    h.putLong(0x118, id);
    put(h, 0x150, "CTR-H-HOME");
    h.position(0x160);
    h.put(Source.digest().digest(Arrays.copyOf(about, 0x400)));
    h.putInt(0x180, 0x400);
    h.put(0x18C, (byte) 1); // a 3DS's
    h.put(0x18D, (byte) (files == null ? 2 : 3)); // a program, with files
    h.put(0x18F, (byte) (files == null ? 6 : 4)); // not encrypted
    h.putInt(0x1A0, EXEFS / 0x200);
    h.putInt(0x1A4, (int) (exefsSize() / 0x200));
    h.putInt(0x1A8, 1);
    h.position(0x1C0);
    h.put(Source.digest().digest(list));
    if (files != null) {
      h.putInt(0x1B0, (int) (filesAt() / 0x200));
      h.putInt(0x1B4, (int) (filesSize() / 0x200));
      h.putInt(0x1B8, 1);
      h.position(0x1E0);
      h.put(Source.digest().digest(filesHead));
    }
    out.seek(NCCH_AT);
    out.write(h.array());
    out.write(about);
    out.seek(0);
    out.write(header(id, program()));
    p.at(size());
  }

  private static void put(ByteBuffer b, int at, String text) {
    b.position(at);
    b.put(text.getBytes(StandardCharsets.US_ASCII));
  }

  private static void entry(ByteBuffer t, int i, String name, int at, byte[] what) {
    put(t, i * 16, name);
    t.putInt(i * 16 + 8, at);
    t.putInt(i * 16 + 12, what.length);
    t.position(0x200 - 0x20 * (i + 1));
    t.put(Source.digest().digest(what));
  }

  // the files as a title has them (IVFC): a header, the file system, then digests of its blocks and digests of those,
  // their own in the header. What the digest of the whole is made of comes back
  private byte[] files(RandomAccessFile out, long at, Progress p) throws IOException {
    byte[] block = new byte[PAGE], many = new byte[64 * PAGE], digests = new byte[(int) lists()], second = new byte[(int) listsOfLists()];
    MessageDigest d = Source.digest();
    long done = 0;
    int k = 0;
    out.seek(at + PAGE);
    for (long left = files.size(); left > 0;) {
      int n = (int) Math.min(many.length, left);
      files.read(done, many, 0, n);
      int whole = page(n);
      Arrays.fill(many, n, whole, (byte) 0);
      for (int i = 0; i < whole; i += PAGE, ++k) {
        d.update(many, i, PAGE);
        System.arraycopy(d.digest(), 0, digests, 32 * k, 32);
      }
      out.write(many, 0, whole);
      done += n;
      left -= n;
      p.at(at + done);
    }
    for (int i = 0; i < digests.length / PAGE; ++i) {
      d.update(digests, i * PAGE, PAGE);
      System.arraycopy(d.digest(), 0, second, 32 * i, 32);
    }
    out.write(second);
    out.write(digests);
    int master = second.length / PAGE * 32;
    ByteBuffer h = ByteBuffer.wrap(block).order(ByteOrder.LITTLE_ENDIAN);
    put(h, 0, "IVFC");
    h.putInt(4, 0x10000);
    h.putInt(8, master);
    long[] size = {lists() / PAGE * 32, blocks() * 32, files.size()};
    long start = 0;
    for (int i = 0; i < 3; ++i) {
      h.putLong(0xC + 0x18 * i, start);
      h.putLong(0x14 + 0x18 * i, size[i]);
      h.putInt(0x1C + 0x18 * i, 12);
      start += Source.align(size[i], PAGE);
    }
    h.putInt(0x54, 0x5C);
    for (int i = 0; i < second.length / PAGE; ++i) {
      d.update(second, i * PAGE, PAGE);
      System.arraycopy(d.digest(), 0, block, 0x60 + 32 * i, 32);
    }
    out.seek(at);
    out.write(block);
    return Arrays.copyOf(block, 0x200);
  }

  // the program's description: where its code goes, its memory and what of the console it may use
  private byte[] about() {
    ByteBuffer b = ByteBuffer.allocate(0x800).order(ByteOrder.LITTLE_ENDIAN);
    put(b, 0, "homebrew");
    b.put(0xD, (byte) 2); // on the SD card; its code not compressed
    int[] at = {base, base + page(text), base + page(text) + page(constants)}, size = {text, constants, data};
    for (int s = 0; s < 3; ++s) {
      b.putInt(0x10 + 0x10 * s, at[s]);
      b.putInt(0x14 + 0x10 * s, page(size[s]) / PAGE);
      b.putInt(0x18 + 0x10 * s, size[s]);
    }
    b.putInt(0x1C, 0x40000); // its first thread's stack
    b.putInt(0x3C, bss);
    b.putLong(0x1C8, id); // itself, when it starts again
    b.putLong(0x200, id);
    b.putInt(0x208, 2);
    b.put(0x20E, (byte) 0x30); // 80 MB of memory, over the usual 64. Not 96: the engine then has none left for the system's part
    b.put(0x20F, (byte) 0x30);
    b.putInt(0x248, 0x80); // the SD card
    String[] services = {"APT:U", "ac:u", "am:net", "boss:U", "cam:u", "cecd:u", "cfg:u", "csnd:SND", "dsp::DSP", "frd:u", "fs:USER", "gsp::Gpu", "gsp::Lcd",
        "hid:USER", "http:C", "ir:USER", "ir:rst", "ir:u", "ldr:ro", "mic:u", "ndm:u", "news:s", "nfc:u", "nim:aoc", "nwm::UDS", "ptm:sysm", "ptm:u", "pxi:dev",
        "qtm:u", "soc:U", "ssl:C", "y2r:u"};
    for (int i = 0; i < services.length; ++i) put(b, 0x250 + 8 * i, services[i]);
    b.put(0x36F, (byte) 0); // an application
    for (int i = 0; i < 28; ++i) b.putInt(0x370 + 4 * i, -1);
    for (int i = 0; i < 6; ++i) b.putInt(0x370 + 4 * i, 0xF0000000 | i << 24 | 0xFFFFFF); // every system call
    b.putInt(0x388, 0xFE000200); // the most objects open at once
    b.putInt(0x38C, 0xFC000221); // the oldest system it runs on: 2.33
    b.put(0x3FF, (byte) 2);
    for (int i = 0; i < 0x200; ++i) b.put(0x600 + i, b.get(0x200 + i)); // the same again: what it is allowed at most
    return b.array();
  }

  /** The icon of a program without one. */
  private static final class Icon {
    static byte[] smdh() {
      ByteBuffer b = ByteBuffer.allocate(SMDH).order(ByteOrder.LITTLE_ENDIAN);
      put(b, 0, "SMDH");
      b.putInt(0x2018, 0x7FFFFFFF); // for every region
      draw(b, 0x2040, 24);
      draw(b, 0x24C0, 48);
      return b.array();
    }

    // a play sign on orange; in 8x8 tiles, each in Z order
    private static void draw(ByteBuffer b, int at, int side) {
      for (int i = 0; i < side * side; ++i) {
        int tile = i / 64, n = i % 64, wide = side / 8;
        int x = tile % wide * 8 + (n & 1 | n >> 1 & 2 | n >> 2 & 4), y = tile / wide * 8 + (n >> 1 & 1 | n >> 2 & 2 | n >> 3 & 4);
        float u = (x + .5f) / side, v = (y + .5f) / side;
        boolean sign = u > .34f && u < .72f && Math.abs(v - .5f) < (.72f - u) * .6f;
        int red = 31, green = sign ? 63 : (int) (42 - 16 * v), blue = sign ? 31 : 4;
        b.putShort(at + 2 * i, (short) (red << 11 | green << 5 | blue));
      }
    }
  }
}
