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
import java.util.Locale;

// Any file a 3DS program comes in (a DS one is copied as it is), made the one the app uses: a decrypted cartridge image (NCSD) whose first partition is
// the program (NCCH). What a file is, is told by its content, never by its name. Written from the formats' public
// descriptions (3dbrew.org). No Android in here.
abstract class Import {
  interface Progress { void at(long done) throws IOException; }

  static final long LARGEST = 8L << 30; // no cartridge is over 4 GB
  static final int NCCH_AT = 0x4000;

  /** The size of what write makes. */
  abstract long size();
  /** The rom.3ds, into an empty file. */
  abstract void write(RandomAccessFile out, Progress p) throws IOException;
  /** The file itself, not one inside it, is what the app uses already. */
  boolean asIs() { return false; }

  private static final String OTHER = "This is not a game Trinuki knows. It takes .nds, .3ds, .cci, .cxi, .app, .cia and .3dsx files, their compressed versions (.zcci and the like), and a .zip with one inside.";

  /** name: the file's own, only for a program that does not say its title. Refused when it cannot be used. */
  static Import open(Source f, String name, Keys keys) throws IOException { return open(f, name, keys, 0); }

  private static final int CARTRIDGE = 0, CIA = 1, NCCH = 2, PACKED = 3, HOMEBREW = 4, ELF = 5, DS = 6, ZIP = 7, NONE = 8;

  /** h: the file's first 0x200 bytes. A cartridge has the console's logo, told by its checksum; a homebrew may not, but both
   * have two programs that go to the console's memory and start in it. */
  static boolean isDs(ByteBuffer h) { return h.getShort(0x15C) == (short) 0xCF56 || program(h, 0x20, h.get(0x12) == 3 ? 0x02FFC000 : 0x02400000) && program(h, 0x30, 0x03810000); }

  private static boolean program(ByteBuffer h, int at, int end) {
    long from = Source.u32(h, at), entry = Source.u32(h, at + 4), to = Source.u32(h, at + 8), size = Source.u32(h, at + 12);
    return from >= 0x200 && size > 0 && size <= 0x400000 && to >= 0x02000000 && to < end && entry >= to && entry < to + size;
  }

  private static int kind(Source f) throws IOException {
    ByteBuffer h = ByteBuffer.allocate(0x200).order(ByteOrder.LITTLE_ENDIAN);
    int n = (int) Math.min(0x200, f.size());
    f.read(0, h.array(), 0, n);
    if (Source.magic(h, 0x100, "NCSD")) return CARTRIDGE;
    if (Source.magic(h, 0x100, "NCCH")) return NCCH;
    if (Source.magic(h, 0, "Z3DS")) return PACKED;
    if (Source.magic(h, 0, "3DSX")) return HOMEBREW;
    if (Source.magic(h, 0, "\177ELF")) return ELF;
    if (h.getInt(0) == 0x2020 && h.getInt(4) == 0 && h.getInt(12) > 0 && h.getInt(16) > 0) return CIA;
    if (Source.magic(h, 0, "PK\3\4") || Source.magic(h, 0, "PK\5\6")) return ZIP;
    if (n == 0x200 && isDs(h)) return DS;
    return NONE;
  }

  private static Import open(Source f, String name, Keys keys, int depth) throws IOException {
    int kind = kind(f);
    switch (kind) {
    case CARTRIDGE: return cartridge(f, keys);
    case NCCH: return Ncch.open(f, keys);
    case CIA: return Cia.open(f, keys);
    case HOMEBREW: return Homebrew.of3dsx(f, name);
    case ELF: return Homebrew.ofElf(f, name);
    case DS: return ds(f);
    case PACKED:
      if (depth > 1) break;
      return open(new Zstd.Seekable(f), name, keys, 2);
    case ZIP:
      if (depth > 0) throw new Refused("This zip has another zip inside. Unzip it and add the game itself.");
      return zipped(f, keys);
    default:
      throw new Refused(foreign(f));
    }
    throw new Refused(OTHER);
  }

  private static Import ds(Source f) throws IOException {
    ByteBuffer h = f.chunk(0, 0x200);
    for (int part : new int[] {0x20, 0x30}) if (Source.u32(h, part) + Source.u32(h, part + 12) > f.size()) throw new Refused(Refused.CUT);
    if (h.get(0x12) == 3) forDsi(f);
    return new Copy(f);
  }

  /** A game for the DSi alone: the longer header, and two programs more. A part of what is in a cartridge or a download is
   * encrypted, by the console's own keys. */
  private static void forDsi(Source f) throws IOException {
    if (f.size() < 0x1000) throw new Refused(Refused.CUT);
    ByteBuffer h = f.chunk(0, 0x1000);
    int title = h.getInt(0x234); // a cartridge, a download, the console's own
    if (title >>> 8 == 0x300 && title != 0x30000 && title != 0x30004) throw new Refused("This is a part of the DSi itself, not a game.");
    for (int part : new int[] {0x1C0, 0x1D0}) {
      long at = Source.u32(h, part), size = Source.u32(h, part + 12);
      if (at + size > f.size()) throw new Refused(Refused.CUT);
      if ((h.get(0x1C) & 2) != 0 && random(f, at, (int) Math.min(size, 0x4000)))
        throw new Refused("This DSi game is encrypted. Trinuki has no keys: add a decrypted copy, made on your own console.");
    }
  }

  /** As even as encrypted bytes are; a program never is. */
  private static boolean random(Source f, long at, int size) throws IOException {
    if (size < 0x800) return false;
    ByteBuffer b = f.chunk(at, size);
    int[] count = new int[256];
    for (int i = 0; i < size; i++) ++count[b.get(i) & 0xFF];
    double bits = 0;
    for (int c : count) if (c > 0) bits -= (double) c / size * Math.log((double) c / size) / Math.log(2);
    return bits > 7.97 - 184.0 / size;
  }

  // the usual mistakes, told by name
  private static String foreign(Source f) throws IOException {
    int n = (int) Math.min(0x200, f.size());
    if (n == 0) return "This file is empty.";
    ByteBuffer h = ByteBuffer.allocate(0x200).order(ByteOrder.LITTLE_ENDIAN);
    f.read(0, h.array(), 0, n);
    if (Source.magic(h, 0, "7z\274\257\47\34") || Source.magic(h, 0, "Rar!") || Source.magic(h, 0, "\37\213") || Source.magic(h, 0, "\3757zXZ") || Source.magic(h, 0, "(\265/\375"))
      return "This is a compressed archive Trinuki does not open. Extract the game from it, or make it a .zip.";
    if (h.get(0xB2) == (byte) 0x96 && Source.magic(h, 4, "\44\377\256\121")) return "This is a Game Boy Advance game. Trinuki runs DS and 3DS games.";
    if (Source.magic(h, 0, "SMDH")) return "This is only a program's icon and title (.smdh). Choose the .3dsx beside it.";
    if (Source.magic(h, 0, "FIRM")) return "This is a console's firmware, not a game.";
    return OTHER;
  }

  private static Import cartridge(Source f, Keys keys) throws IOException {
    ByteBuffer h = f.chunk(0, 0x200);
    long at = Source.u32(h, 0x120) * 0x200, size = Source.u32(h, 0x124) * 0x200;
    if (at == 0 || size == 0) throw new Refused("This file is not a game: its first partition is empty.");
    if (at > f.size() - 0x200) throw new Refused(Refused.CUT);
    if (!Source.magic(f.chunk(at + 0x100, 4), 0, "NCCH")) throw new Refused("This file is not a 3DS game, or it is damaged.");
    Ncch game = Ncch.open(new Source.Part(f, at, f.size() - at), keys);
    return game.clear() ? new Copy(f) : game;
  }

  /** Copied as it is. */
  private static final class Copy extends Import {
    private final Source f;
    Copy(Source f) { this.f = f; }
    @Override long size() { return f.size(); }
    @Override void write(RandomAccessFile out, Progress p) throws IOException { copy(f, out, 0, p); }
    @Override boolean asIs() { return f instanceof Source.OfFile; }
  }

  static void copy(Source f, RandomAccessFile out, long at, Progress p) throws IOException {
    byte[] b = new byte[1 << 18];
    out.seek(at);
    for (long done = 0; done < f.size();) {
      int n = f.some(done, b, 0, (int) Math.min(b.length, f.size() - done));
      if (n <= 0) throw new Refused(Refused.CUT);
      out.write(b, 0, n);
      done += n;
      p.at(at + done);
    }
  }

  /** The cartridge's own header, with one partition: a program of that many bytes. */
  static byte[] header(long programId, long size) {
    ByteBuffer h = ByteBuffer.allocate(0x200).order(ByteOrder.LITTLE_ENDIAN);
    h.position(0x100);
    h.put("NCSD".getBytes(StandardCharsets.US_ASCII));
    h.putInt(0x104, (int) ((NCCH_AT + size) / 0x200));
    h.putLong(0x108, programId);
    h.putInt(0x120, NCCH_AT / 0x200);
    h.putInt(0x124, (int) (size / 0x200));
    h.putLong(0x190, programId);
    return h.array();
  }

  /** Told by the high half of a title id. */
  static Refused notAlone(int category) {
    if (category >>> 16 != 4) return null;
    if ((category & 0xFFFF) == 0x000E) return new Refused("This is a game's update, not the game. Add the game itself: updates are not used yet.");
    if ((category & 0xFFFF) == 0x008C) return new Refused("This is a game's extra content (DLC), not the game. Add the game itself: extra content is not used yet.");
    if ((category & 0x8000) != 0 && (category & 0xFFFF) != 0x8004) return new Refused("This is a part of the DSi itself, not a game."); // 8004: a DSi download
    return null;
  }

  // ---- a zip: the one game in it ----

  private static final class Entry {
    String name;
    int method, flags, kind = NONE;
    long packed, size, crc, at;

    Source open(Source zip) throws IOException {
      ByteBuffer h = zip.chunk(at, 30);
      if (!Source.magic(h, 0, "PK\3\4")) throw new Refused("The zip is damaged. Copy it again and retry.");
      Source raw = new Source.Part(zip, at + 30 + (h.getShort(26) & 0xFFFF) + (h.getShort(28) & 0xFFFF), packed);
      if (method == 0 && packed != size) throw new Refused("The zip is damaged. Copy it again and retry.");
      return method == 0 ? raw : new Source.Inflated(raw, size, crc);
    }
  }

  private static Import zipped(Source f, Keys keys) throws IOException {
    List<Entry> all = entries(f), games = new ArrayList<>();
    boolean locked = false, unknown = false;
    Refused why = null;
    for (Entry e : all) {
      if (e.size < 0x30 || e.name.endsWith("/")) continue;
      if ((e.flags & 1) != 0) {
        locked = true;
        continue;
      }
      if (e.method != 0 && e.method != 8) {
        unknown = true;
        continue;
      }
      Source inner = e.open(f);
      try {
        e.kind = kind(inner);
        if (e.kind < ZIP) games.add(e);
        else if (e.kind == ZIP) why = new Refused("This zip has another zip inside. Unzip it and add the game itself.");
        else {
          String said = foreign(inner);
          if (!said.equals(OTHER) && why == null) why = new Refused(said);
        }
      } catch (Refused x) {
        why = x; // that one is damaged: another may do
      } finally {
        if (inner instanceof Source.Inflated) ((Source.Inflated) inner).close();
      }
    }
    // homebrew comes as a .cia, a .3dsx and an .elf of the same program: the best of them. Two of a kind are two games,
    // unless one is only the other's update
    games.sort((a, b) -> Integer.compare(a.kind, b.kind));
    Import found = null;
    int kind = NONE;
    for (Entry e : games) {
      if (found != null && e.kind != kind) break;
      try {
        String base = e.name.substring(e.name.lastIndexOf('/') + 1);
        Import one = open(e.open(f), base, keys, 1);
        if (found != null) throw new Several();
        found = one;
        kind = e.kind;
      } catch (Several x) {
        throw x;
      } catch (Refused x) {
        if (why == null || x instanceof Refused.Keys) why = x;
      }
    }
    if (found != null) return found;
    if (why != null) throw why;
    throw new Refused(locked ? "This zip has a password. Unzip it and add the game itself."
        : unknown ? "This zip is compressed in a way Trinuki does not open. Unzip it and add the game itself." : "There is no DS or 3DS game in this zip.");
  }

  private static final class Several extends Refused {
    Several() { super("This zip has more than one game. Unzip it and add them one at a time."); }
  }

  private static List<Entry> entries(Source f) throws IOException {
    int n = (int) Math.min(f.size(), 22 + 65535);
    if (n < 22) throw new Refused(Refused.CUT);
    ByteBuffer tail = f.chunk(f.size() - n, n);
    int end = n - 22;
    while (end >= 0 && !(Source.magic(tail, end, "PK\5\6") && end + 22 + (tail.getShort(end + 20) & 0xFFFF) <= n)) --end;
    if (end < 0) throw new Refused(Refused.CUT);
    long count = tail.getShort(end + 10) & 0xFFFF, size = Source.u32(tail, end + 12), at = Source.u32(tail, end + 16);
    if ((count == 0xFFFF || size == 0xFFFFFFFFL || at == 0xFFFFFFFFL) && end >= 20 && Source.magic(tail, end - 20, "PK\6\7")) { // over 4 GB
      ByteBuffer big = f.chunk(tail.getLong(end - 20 + 8), 56);
      if (!Source.magic(big, 0, "PK\6\6")) throw new Refused("The zip is damaged. Copy it again and retry.");
      count = big.getLong(32);
      size = big.getLong(40);
      at = big.getLong(48);
    }
    if (count < 0 || count > 4096 || size < 0 || size > 4 << 20) throw new Refused("This zip has too many files. Unzip it and add the game itself.");
    ByteBuffer d = f.chunk(at, (int) size);
    List<Entry> all = new ArrayList<>();
    int p = 0;
    for (long i = 0; i < count; ++i) {
      if (p + 46 > size || !Source.magic(d, p, "PK\1\2")) throw new Refused("The zip is damaged. Copy it again and retry.");
      Entry e = new Entry();
      int name = d.getShort(p + 28) & 0xFFFF, extra = d.getShort(p + 30) & 0xFFFF, comment = d.getShort(p + 32) & 0xFFFF;
      if (p + 46 + name + extra + comment > size) throw new Refused("The zip is damaged. Copy it again and retry.");
      e.flags = d.getShort(p + 8);
      e.method = d.getShort(p + 10) & 0xFFFF;
      e.crc = Source.u32(d, p + 16);
      e.packed = Source.u32(d, p + 20);
      e.size = Source.u32(d, p + 24);
      e.at = Source.u32(d, p + 42);
      e.name = new String(d.array(), p + 46, name, StandardCharsets.UTF_8).replace('\\', '/');
      for (int x = p + 46 + name, stop = x + extra; x + 4 <= stop;) {
        int id = d.getShort(x) & 0xFFFF, n64 = d.getShort(x + 2) & 0xFFFF, v = x + 4;
        x = v + n64;
        if (x > stop) break;
        if (id != 1) continue;
        if (e.size == 0xFFFFFFFFL && v + 8 <= x) {
          e.size = d.getLong(v);
          v += 8;
        }
        if (e.packed == 0xFFFFFFFFL && v + 8 <= x) {
          e.packed = d.getLong(v);
          v += 8;
        }
        if (e.at == 0xFFFFFFFFL && v + 8 <= x) e.at = d.getLong(v);
      }
      if (e.size < 0 || e.size > LARGEST || e.packed < 0 || e.at < 0) throw new Refused("The zip is damaged. Copy it again and retry.");
      all.add(e);
      p += 46 + name + extra + comment;
    }
    return all;
  }

  // ---- a CIA: a title as it is installed, its contents maybe encrypted once more with the title's own key ----

  private static final class Cia {
    static Import open(Source f, Keys keys) throws IOException {
      ByteBuffer h = f.chunk(0, 0x2020);
      long certificates = Source.u32(h, 8), ticket = Source.u32(h, 12), tmd = Source.u32(h, 16), contents = h.getLong(24);
      if (ticket > 1 << 20 || tmd < 0x200 || tmd > 4 << 20) throw new Refused(Refused.DAMAGED);
      long ticketAt = Source.align(0x2020, 64) + Source.align(certificates, 64), tmdAt = ticketAt + Source.align(ticket, 64), at = tmdAt + Source.align(tmd, 64);
      ByteBuffer t = f.chunk(tmdAt, (int) tmd).order(ByteOrder.BIG_ENDIAN);
      int body = signed(t);
      if (body + 0x9C4 > tmd) throw new Refused(Refused.DAMAGED);
      long title = t.getLong(body + 0x4C);
      Refused why = notAlone((int) (title >>> 32));
      if (why != null) throw why;
      int count = t.getShort(body + 0x9E) & 0xFFFF;
      if (body + 0x9C4 + 0x30L * count > tmd) throw new Refused(Refused.DAMAGED);
      for (int i = 0; i < count; ++i) { // the first content (index 0) is the program; the others its manual and the like
        int r = body + 0x9C4 + 0x30 * i, index = t.getShort(r + 4) & 0xFFFF, type = t.getShort(r + 6);
        long size = t.getLong(r + 8);
        if (size < 0 || size > LARGEST) throw new Refused(Refused.DAMAGED);
        if ((h.get(0x20 + index / 8) & 0x80 >> index % 8) == 0) continue; // not in the file
        if (index != 0) {
          at += size;
          continue;
        }
        if (size < 0x200) throw new Refused(Refused.DAMAGED);
        Source raw = new Source.Part(f, at, size);
        if (isDs(raw.chunk(0, 0x200))) return ds(raw); // a DSi download, as a 3DS installs it
        if ((type & 1) == 0 || Source.magic(raw.chunk(0x100, 4), 0, "NCCH")) return Ncch.open(raw, keys); // the second: decrypted, the mark left
        ByteBuffer k = f.chunk(ticketAt, (int) ticket).order(ByteOrder.BIG_ENDIAN);
        int inner = signed(k);
        if (inner + 0xB2 > ticket) throw new Refused(Refused.DAMAGED);
        int which = k.get(inner + 0xB1);
        if (which < 0 || which > 5) throw new Refused(Refused.DAMAGED);
        byte[] iv = ByteBuffer.allocate(16).putLong(k.getLong(inner + 0x9C)).array();
        byte[] key = new byte[16];
        new Source.Cbc(new Source.Part(f, ticketAt + inner + 0x7F, 16), keys.ofTitles(which), iv).read(0, key, 0, 16);
        Source.Cbc content = new Source.Cbc(raw, key, new byte[16]); // index 0: a start of zeros
        boolean ds = isDs(content.chunk(0, 0x200));
        if (!ds && !Source.magic(content.chunk(0x100, 4), 0, "NCCH"))
          throw new Refused.Keys("The keys you added do not open this file: they are not the right ones, or the file is damaged. Choose the aes_keys.txt of your own console.");
        Source checked = new Checked(content, Arrays.copyOfRange(t.array(), r + 0x10, r + 0x30));
        return ds ? ds(checked) : Ncch.open(checked, keys);
      }
      throw new Refused("There is no game in this .cia: it holds only other content.");
    }

    // where what is signed starts: after the signature, whose kind gives its size
    private static int signed(ByteBuffer b) throws Refused {
      if (b.limit() >= 4)
        switch (b.getInt(0)) {
        case 0x10000: case 0x10003: return 0x240;
        case 0x10001: case 0x10004: return 0x140;
        case 0x10002: case 0x10005: return 0x80;
        }
      throw new Refused(Refused.DAMAGED);
    }
  }

  /** Read from its start to its end, it must have that digest. */
  private static final class Checked extends Source {
    private final Source of;
    private final byte[] digest;
    private final MessageDigest d = digest();
    private long next;
    Checked(Source of, byte[] digest) {
      this.of = of;
      this.digest = digest;
    }
    @Override long size() { return of.size(); }
    @Override int some(long at, byte[] b, int off, int n) throws IOException {
      n = of.some(at, b, off, n);
      if (n <= 0) return n;
      if (at == 0) {
        d.reset();
        next = 0;
      }
      if (at == next) {
        d.update(b, off, n);
        next += n;
        if (next == size()) {
          next = -1;
          if (!Arrays.equals(d.digest(), digest)) throw new Refused(Refused.DAMAGED);
        }
      } else next = -1; // not in order: nothing to say of it
      return n;
    }
  }

  // ---- a program (NCCH), its parts maybe encrypted ----

  static final class Ncch extends Import {
    private final Source f;
    private final ByteBuffer h;
    private final long size, exefs, exefsSize, romfs, romfsSize;
    private final boolean clear; // the engine reads it as it is
    private final List<long[]> places = new ArrayList<>(); // start, end of what is encrypted, in order
    private final List<Source> decrypted = new ArrayList<>(); // and the same place, read decrypted

    static Ncch open(Source f, Keys keys) throws IOException { return new Ncch(f, keys); }

    boolean clear() { return clear; }

    private Ncch(Source whole, Keys keys) throws IOException {
      h = whole.chunk(0, 0x200);
      if (!Source.magic(h, 0x100, "NCCH")) throw new Refused(Refused.DAMAGED);
      long id = h.getLong(0x118), partition = h.getLong(0x108);
      Refused why = notAlone((int) (id >>> 32));
      if (why == null) why = notAlone((int) (partition >>> 32));
      if (why != null) throw why;
      size = Source.u32(h, 0x104) * 0x200;
      if (size > LARGEST) throw new Refused(Refused.DAMAGED);
      f = new Source.Part(whole, 0, size);
      exefs = Source.u32(h, 0x1A0) * 0x200;
      exefsSize = Source.u32(h, 0x1A4) * 0x200;
      romfs = Source.u32(h, 0x1B0) * 0x200;
      romfsSize = Source.u32(h, 0x1B4) * 0x200;
      if (Source.u32(h, 0x180) < 0x400 || exefsSize < 0x200) throw new Refused("There is no program in this file: it holds only data (a manual, an update's or a game's extra content).");
      if (exefs < 0xA00 || exefs + exefsSize > size || romfsSize > 0 && (romfs < 0x200 || romfs + romfsSize > size)) throw new Refused(Refused.DAMAGED);

      int flags = h.get(0x18F);
      ByteBuffer table = f.chunk(exefs, 0x200);
      if ((flags & 4) != 0 || !read(keys, flags, table)) {
        if (!plausible(table)) throw new Refused(Refused.DAMAGED);
        file(table, ".code");
        // some tools decrypt and leave the flags: the engine then wants the code first
        clear = (flags & 4) != 0 || Source.magic(table, 0, ".code\0\0\0");
      } else clear = false;
    }

    // what is encrypted, found by reading it; false: nothing
    private boolean read(Keys keys, int flags, ByteBuffer table) throws IOException {
      byte[] about = f.chunk(0x200, 0x400).array();
      boolean tableClear = plausible(table), aboutClear = same(about, 0x160) || ByteBuffer.wrap(about).order(ByteOrder.LITTLE_ENDIAN).getLong(0x200) == h.getLong(0x118);
      boolean hasFiles = romfsSize >= 0x1000, filesClear = !hasFiles || Source.magic(f.chunk(romfs, 4), 0, "IVFC");
      int method = h.get(0x18B) & 0xFF;
      boolean second = method != 0 || (flags & 0x20) != 0, codeClear = false;
      if (tableClear) {
        int c = file(table, ".code");
        codeClear = !second || hasFiles && filesClear || Arrays.equals(f.sha256(exefs + 0x200 + Source.u32(table, c * 16 + 8), Source.u32(table, c * 16 + 12)), hash(table, c));
      }
      if (tableClear && aboutClear && filesClear && codeClear) return false;

      if ((flags & 1) != 0 && (h.getInt(0x11C) & 0x10) != 0) throw new Refused("This is one of the console's own programs, encrypted. Trinuki only runs games.");
      byte[] y = Arrays.copyOf(h.array(), 16), first = null, other;
      if ((flags & 1) != 0) first = other = new byte[16]; // the fixed key: zeros
      else {
        if (!tableClear || !aboutClear || !second) first = keys.ofGame(0x2C, y);
        other = first;
        if (second && !(codeClear && filesClear)) {
          int slot = method == 0 ? 0x2C : method == 1 ? 0x25 : method == 10 ? 0x18 : method == 11 ? 0x1B : -1;
          if (slot < 0) throw new Refused("This file is encrypted in a way Trinuki does not know, or it is damaged.");
          other = keys.ofGame(slot, (flags & 0x20) != 0 ? seeded(keys, y) : y);
        }
      }
      if (!aboutClear) {
        place(0x200, 0xA00, 1, first);
        about = chunk(0x200, 0x400).array();
        // changed after the game was made (some tools do: a region, a save's name), but the game's own: Azahar runs it too
        boolean ours = ByteBuffer.wrap(about).order(ByteOrder.LITTLE_ENDIAN).getLong(0x200) == h.getLong(0x118);
        if (!same(about, 0x160) && !ours) {
          // the wrong key, or a description changed after the game was made: its list of files tells them apart
          if (!tableClear) {
            place(exefs, exefs + 0x200, 2, first);
            boolean opens = plausible(chunk(exefs, 0x200));
            if (opens) throw new Refused.Keys("Your keys open this game, but part of the file is not as the game was made: it was changed by a tool, or it is damaged. Make a new copy of the game. (its description read wrong, its list of files right)");
          }
          throw wrong(tableClear ? "its description" : "its description and list of files");
        }
      }
      if (!tableClear) {
        place(exefs, exefs + 0x200, 2, first);
        ByteBuffer t = chunk(exefs, 0x200);
        System.arraycopy(t.array(), 0, table.array(), 0, 0x200);
        if (!plausible(table)) throw wrong("its list of files");
      }
      List<long[]> parts = new ArrayList<>();
      for (int i = 0; i < 10; ++i)
        if (table.getLong(i * 16) != 0 && Source.u32(table, i * 16 + 12) > 0) {
          long start = exefs + 0x200 + Source.u32(table, i * 16 + 8);
          boolean common = Source.magic(table, i * 16, "icon\0\0\0\0") || Source.magic(table, i * 16, "banner\0\0") || !second;
          if (common ? tableClear : codeClear) continue;
          if (tableClear && Arrays.equals(f.sha256(start, Source.u32(table, i * 16 + 12)), hash(table, i))) continue; // decrypted already
          parts.add(new long[] {start, Math.min(exefs + exefsSize, start + Source.align(Source.u32(table, i * 16 + 12), 0x200)), common ? 0 : 1});
        }
      parts.sort((a, b) -> Long.compare(a[0], b[0]));
      long end = exefs + 0x200;
      for (long[] p : parts) {
        if (p[0] < end) throw new Refused(Refused.DAMAGED); // one over another
        place(p[0], end = p[1], 2, p[2] == 0 ? first : other);
      }
      if (!filesClear) place(romfs, romfs + romfsSize, 3, other);
      places.sort((a, b) -> Long.compare(a[0], b[0]));
      for (int i = 1; i < places.size(); ++i) if (places.get(i)[0] < places.get(i - 1)[1]) throw new Refused(Refused.DAMAGED);

      int c = file(table, ".code");
      boolean code = codeClear || Arrays.equals(new View().sha256(exefs + 0x200 + Source.u32(table, c * 16 + 8), Source.u32(table, c * 16 + 12)), hash(table, c));
      boolean files = filesClear || Source.magic(chunk(romfs, 4), 0, "IVFC");
      if (!code && (!files || filesClear)) throw wrong("its code");
      if (!code || !files) throw new Refused(Refused.DAMAGED); // the same key opened the other
      return true;
    }

    // what was read wrong, and how the file is encrypted: for a report, nothing of the keys
    private Refused.Keys wrong(String what) {
      return new Refused.Keys("The keys you added do not open this game: they are not the right ones, or the file is damaged. Choose the aes_keys.txt of your own console."
          + String.format(Locale.ROOT, " (%s read wrong; encryption %d, flags %02X, version %d)", what, h.get(0x18B) & 0xFF, h.get(0x18F) & 0xFF, h.getShort(0x112)));
    }

    // a game sold online before its release: its key Y mixed with a seed
    private byte[] seeded(Keys keys, byte[] y) throws Refused {
      long id = h.getLong(0x118);
      byte[] seed = keys.seed(id);
      if (seed == null) throw new Refused.Keys("This game is encrypted with a seed of its own, and yours is not here. Choose the seeddb.bin of your own console.");
      MessageDigest d = Source.digest();
      d.update(seed);
      d.update(h.array(), 0x118, 8);
      if (ByteBuffer.wrap(d.digest()).order(ByteOrder.LITTLE_ENDIAN).getInt(0) != h.getInt(0x114))
        throw new Refused.Keys("The seed you added is not this game's. Choose the seeddb.bin of your own console.");
      d.update(y);
      d.update(seed);
      return Arrays.copyOf(d.digest(), 16);
    }

    private void place(long start, long end, int kind, byte[] key) throws IOException {
      // the counter: the partition's id and what is read (1 the program's description, 2 its code, 3 its files); in
      // version 1, the id backwards and where that part starts
      byte[] c = new byte[16];
      boolean old = h.getShort(0x112) == 1;
      for (int i = 0; i < 8; ++i) c[i] = h.get(0x108 + (old ? i : 7 - i));
      long part = kind == 1 ? 0x200 : kind == 2 ? exefs : romfs;
      if (old) ByteBuffer.wrap(c).putInt(12, (int) part);
      else c[8] = (byte) kind;
      places.add(new long[] {start, end});
      Source all = new Source.Ctr(new Source.Part(f, part, (kind == 1 ? 0xA00 : kind == 2 ? exefs + exefsSize : romfs + romfsSize) - part), key, c);
      decrypted.add(new Source.Part(all, start - part, end - start));
    }

    private boolean same(byte[] b, int at) { return Arrays.equals(Source.digest().digest(b), Arrays.copyOfRange(h.array(), at, at + 0x20)); }

    private static byte[] hash(ByteBuffer table, int i) { return Arrays.copyOfRange(table.array(), 0x200 - 0x20 * (i + 1), 0x200 - 0x20 * i); }

    private int file(ByteBuffer table, String name) throws Refused {
      for (int i = 0; i < 10; ++i)
        if (Source.magic(table, i * 16, name + "\0\0\0\0\0\0\0\0".substring(name.length())) && Source.u32(table, i * 16 + 12) > 0) return i;
      throw new Refused("There is no program in this file: it holds only data.");
    }

    // a list of files as the format has them, not noise
    private boolean plausible(ByteBuffer t) {
      int n = 0;
      for (int i = 0; i < 10; ++i) {
        long where = Source.u32(t, i * 16 + 8), size = Source.u32(t, i * 16 + 12);
        boolean ended = false;
        for (int k = 0; k < 8; ++k) {
          int c = t.get(i * 16 + k);
          if (c == 0) ended = true;
          else if (ended || c < 32 || c > 126) return false;
        }
        if (t.get(i * 16) == 0) {
          if (size != 0) return false;
          continue;
        }
        if (0x200 + where + size > exefsSize) return false;
        ++n;
      }
      return n > 0;
    }

    private ByteBuffer chunk(long at, int n) throws IOException { return new View().chunk(at, n); }

    /** The program decrypted. */
    private final class View extends Source {
      @Override long size() { return size; }
      @Override int some(long at, byte[] b, int off, int n) throws IOException {
        if (at >= size) return -1;
        n = (int) Math.min(n, size - at);
        for (int i = 0; i < places.size(); ++i) {
          long[] p = places.get(i);
          if (at >= p[0] && at < p[1]) return decrypted.get(i).some(at - p[0], b, off, n);
          if (at < p[0]) n = (int) Math.min(n, p[0] - at); // not over the next one
        }
        return f.some(at, b, off, n);
      }
    }

    @Override long size() { return NCCH_AT + size; }

    @Override void write(RandomAccessFile out, Progress p) throws IOException {
      copy(new View(), out, NCCH_AT, p);
      byte[] head = h.array().clone();
      head[0x18B] = 0;
      head[0x18F] = (byte) (head[0x18F] & ~0x21 | 4); // no encryption
      out.seek(NCCH_AT);
      out.write(head);
      out.seek(0);
      out.write(header(h.getLong(0x118), size));
    }
  }
}
