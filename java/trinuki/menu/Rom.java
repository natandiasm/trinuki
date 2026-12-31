package trinuki.menu;

import android.graphics.Bitmap;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.zip.CRC32;

// What a DS cartridge says of itself (readDs), and what a decrypted cartridge dump (.3ds/.cci: NCSD) says of itself: title id, and its SMDH's name, publisher and icon.
// The same reading as the engine's own menu (src/menu/menu.cpp, load_game).
final class Rom {
  long id;
  String title = "", description = "", publisher = "";
  boolean newOnly; // made for the New 3DS alone: more memory, a C-stick, ZL and ZR
  boolean ds; // a Nintendo DS cartridge (.nds), for the engine of nds/
  Bitmap icon; // 48x48 drawn four times as large, pixel by pixel; null when the ROM has none

  /** The console it is for: as on its tag, and in full. */
  String console() { return ds ? "DS" : "3DS"; }
  String consoleName() { return ds ? "Nintendo DS" : "Nintendo 3DS"; }

  static Rom read(FileChannel f) throws IOException {
    ByteBuffer h = chunk(f, 0, 0x200);
    if (h != null && !magic(h, 0x100, "NCSD") && Import.isDs(h)) return readDs(f, h);
    if (h == null || !magic(h, 0x100, "NCSD"))
      throw new Refused(h != null && magic(h, 0x100, "NCCH")
          ? "This file is a lone .cxi/.app. Use the full cartridge ROM (.3ds or .cci)."
          : "This file is not a 3DS ROM (.3ds or .cci).");
    long ncch = u32(h, 0x120) * 0x200;
    h = chunk(f, ncch, 0x200);
    if (h == null) throw new Refused("The file is incomplete. Copy the ROM again and retry.");
    if (!magic(h, 0x100, "NCCH")) throw new Refused("The ROM is damaged.");
    if (ncch + u32(h, 0x104) * 0x200 > f.size()) throw new Refused("The file is incomplete. Copy the ROM again and retry.");
    Rom rom = new Rom();
    rom.id = h.getLong(0x108);
    // the engine's own rule (src/host/main.cpp): the exheader's New 3DS memory mode, and a title id 000400000Fxxxxxx
    ByteBuffer extended = chunk(f, ncch + 0x200, 0x400);
    rom.newOnly = extended != null && (extended.get(0x20D) & 15) != 0 && extended.get(0x203) == 0x0F;
    long exefs = ncch + u32(h, 0x1A0) * 0x200;
    ByteBuffer table = chunk(f, exefs, 0x200);
    // decrypted: the NoCrypto flag, or an ExeFS that reads in clear (some tools decrypt and leave the flag)
    if (table == null || (h.get(0x18F) & 4) == 0 && !magic(table, 0, ".code\0\0\0"))
      throw new Refused("The ROM is damaged.");
    for (int i = 0; i < 10; ++i) {
      if (!magic(table, i * 16, "icon\0\0\0\0") || u32(table, i * 16 + 12) < 0x36C0) continue;
      ByteBuffer smdh = chunk(f, exefs + 0x200 + u32(table, i * 16 + 8), 0x36C0);
      if (smdh == null || !magic(smdh, 0, "SMDH")) continue;
      for (int language : new int[] {9, 1, 5, 2, 0, 3, 4, 6, 7, 8, 10, 11}) { // Portuguese, English, Spanish, French...
        int t = 8 + language * 0x200;
        String brief = utf16(smdh, t, 0x40);
        if (brief.isEmpty()) continue;
        rom.title = brief;
        rom.description = utf16(smdh, t + 0x80, 0x80);
        rom.publisher = utf16(smdh, t + 0x180, 0x40);
        break;
      }
      rom.icon = icon(smdh);
    }
    return rom;
  }

  // its names and its icon are in its banner; a homebrew may have none
  private static Rom readDs(FileChannel f, ByteBuffer h) throws IOException {
    for (int part : new int[] {0x20, 0x30}) // the two processors' programs
      if (u32(h, part) + u32(h, part + 12) > f.size()) throw new Refused("The file is incomplete. Copy the ROM again and retry.");
    Rom rom = new Rom();
    rom.ds = true;
    CRC32 same = new CRC32(); // homebrews have no code of their own: the whole header tells a game from another
    same.update(h.array(), 0, 0x200);
    rom.id = same.getValue();
    ByteBuffer b = u32(h, 0x68) == 0 ? null : chunk(f, u32(h, 0x68), 0x840);
    if (b == null) {
      rom.title = new String(h.array(), 0, 12, StandardCharsets.US_ASCII).replaceAll("[^ -~]", " ").trim();
      return rom;
    }
    for (int language : new int[] {1, 5, 2, 0, 3, 4}) { // English, Spanish, French, Japanese, German, Italian
      String all = lines(b, 0x240 + language * 0x100);
      if (all.isEmpty()) continue;
      String[] l = all.split("\n"); // one line of title or two, then who made it
      int names = l.length > 1 ? l.length - 1 : 1;
      rom.title = String.join(" ", Arrays.copyOf(l, names)).trim();
      if (l.length > 1) rom.publisher = l[l.length - 1].trim();
      break;
    }
    int[] color = new int[32 * 32]; // 8x8 tiles, 16 colors, the first one clear
    boolean some = false;
    for (int i = 0; i < color.length; ++i) {
      int tile = i / 64, n = i % 64, v = b.get(0x20 + i / 2) >> (i % 2 * 4) & 15, c = b.getShort(0x220 + 2 * v) & 0x7FFF;
      some |= v != 0;
      color[(tile / 4 * 8 + n / 8) * 32 + tile % 4 * 8 + n % 8] = v == 0 ? 0xFFF4F4F7 : 0xFF000000 | (c & 31) * 255 / 31 << 16 | (c >> 5 & 31) * 255 / 31 << 8 | (c >> 10) * 255 / 31;
    }
    if (some) rom.icon = Bitmap.createScaledBitmap(Bitmap.createBitmap(color, 32, 32, Bitmap.Config.ARGB_8888), 192, 192, false);
    return rom;
  }

  private static String lines(ByteBuffer b, int where) { // up to 128 letters, their lines kept
    int n = 0;
    while (n < 128 && b.getShort(where + 2 * n) != 0 && b.getShort(where + 2 * n) != -1) ++n;
    return new String(b.array(), where, 2 * n, StandardCharsets.UTF_16LE).replaceAll("[ \t\r]+", " ").replaceAll(" ?\n[ \n]*", "\n").trim();
  }

  private static ByteBuffer chunk(FileChannel f, long where, int sizeText) throws IOException {
    ByteBuffer b = ByteBuffer.allocate(sizeText).order(ByteOrder.LITTLE_ENDIAN);
    while (b.hasRemaining()) {
      int n = f.read(b, where + b.position());
      if (n <= 0) return null;
    }
    return b;
  }

  private static long u32(ByteBuffer b, int where) { return b.getInt(where) & 0xFFFFFFFFL; }

  private static boolean magic(ByteBuffer b, int where, String text) {
    for (int i = 0; i < text.length(); ++i) if (b.get(where + i) != (byte) text.charAt(i)) return false;
    return true;
  }

  private static String utf16(ByteBuffer b, int where, int letters) {
    int n = 0;
    while (n < letters && b.getShort(where + 2 * n) != 0) ++n;
    return new String(b.array(), where, 2 * n, StandardCharsets.UTF_16LE).replaceAll("\\s+", " ").trim();
  }

  // the large icon: 48x48 RGB565 in 8x8 tiles, each tile's pixels in Z order
  private static Bitmap icon(ByteBuffer smdh) {
    int[] color = new int[48 * 48];
    for (int i = 0; i < color.length; ++i) {
      int tile = i / 64, n = i % 64;
      int x = tile % 6 * 8 + (n & 1 | n >> 1 & 2 | n >> 2 & 4), y = tile / 6 * 8 + (n >> 1 & 1 | n >> 2 & 2 | n >> 3 & 4);
      int c = smdh.getShort(0x24C0 + 2 * i) & 0xFFFF;
      color[y * 48 + x] = 0xFF000000 | (c >> 11) * 255 / 31 << 16 | (c >> 5 & 63) * 255 / 63 << 8 | (c & 31) * 255 / 31;
    }
    return Bitmap.createScaledBitmap(Bitmap.createBitmap(color, 48, 48, Bitmap.Config.ARGB_8888), 192, 192, false);
  }
}
