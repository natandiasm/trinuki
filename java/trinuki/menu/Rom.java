package trinuki.menu;

import android.graphics.Bitmap;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;

// What a decrypted cartridge dump (.3ds/.cci: NCSD) says of itself: title id, and its SMDH's name, publisher and icon.
// The same reading as the engine's own menu (src/menu/menu.cpp, load_game).
final class Rom {
  /** The file cannot be used: the message is the player's. */
  static final class Refused extends IOException {
    Refused(String message) { super(message); }
  }

  long id;
  String title = "", description = "", publisher = "";
  boolean newOnly; // made for the New 3DS alone: more memory, a C-stick, ZL and ZR
  Bitmap icon; // 48x48 drawn four times as large, pixel by pixel; null when the ROM has none

  static Rom read(FileChannel f) throws IOException {
    ByteBuffer h = chunk(f, 0, 0x200);
    if (h == null || !magic(h, 0x100, "NCSD"))
      throw new Refused(h != null && magic(h, 0x100, "NCCH")
          ? "This file is a lone .cxi/.app. Use the full cartridge ROM (.3ds or .cci)."
          : "This file is not a 3DS ROM (.3ds or .cci).");
    long ncch = u32(h, 0x120) * 0x200;
    h = chunk(f, ncch, 0x200);
    if (h == null) throw new Refused("The file is incomplete. Copy the ROM again and retry.");
    if (!magic(h, 0x100, "NCCH")) throw new Refused("The ROM is damaged or encrypted.");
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
      throw new Refused("This ROM is encrypted. Decrypt your cartridge's dump on the 3DS (with GodMode9, for example) and try again.");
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
