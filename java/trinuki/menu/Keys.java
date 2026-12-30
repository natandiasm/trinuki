package trinuki.menu;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.math.BigInteger;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// The console keys the player brought, from files of their own console, kept in the app's private storage. The app has
// none of its own and says so. Nothing here is ever logged. No Android in here.
final class Keys {
  static final String HOW = " Trinuki comes with no keys. Choose your own console's aes_keys.txt, the file Azahar uses too.";
  private static final String AES = "aes_keys.txt", BOOT = "boot9_keys.txt", SEEDS = "seeddb.bin";
  private static final Pattern LINE = Pattern.compile("\\s*([A-Za-z0-9_]+)\\s*[=:]\\s*(?:0x)?([0-9A-Fa-f]{32})\\s*(?:[#;].*)?"),
      SLOT = Pattern.compile("slot0x([0-9a-f]{1,2})key([xyn])"), COMMON = Pattern.compile("common(?:key)?([0-5])([yn]?)"), SEED = Pattern.compile("(?:seed_?)?(?:0x)?([0-9a-f]{16})");

  private final Map<String, byte[]> keys = new HashMap<>(); // "2cx", "common0y", "generator"
  private final Map<Long, byte[]> seeds = new HashMap<>();

  static Keys load(File folder) {
    Keys k = new Keys();
    for (String name : new String[] {BOOT, AES, SEEDS}) { // aes_keys.txt has the last word
      try {
        byte[] b = Files.readAllBytes(new File(folder, name).toPath());
        if (name.equals(SEEDS)) k.seeds(b);
        else k.text(b);
      } catch (IOException e) {
        // not brought
      }
    }
    return k;
  }

  boolean isEmpty() { return keys.isEmpty() && seeds.isEmpty(); }

  static void erase(File folder) {
    for (String name : new String[] {BOOT, AES, SEEDS}) new File(folder, name).delete();
  }

  /** One of the three files, known by what is in it, checked and kept. What it was, for the player. */
  static String add(InputStream in, File folder) throws IOException {
    ByteArrayOutputStream all = new ByteArrayOutputStream();
    byte[] b = new byte[65536];
    for (int n; (n = in.read(b)) > 0;) {
      all.write(b, 0, n);
      if (all.size() > 4 << 20) throw notOne();
    }
    b = all.toByteArray();
    if (!folder.isDirectory() && !folder.mkdirs()) throw new IOException("Could not create a folder for the keys.");
    Keys k = new Keys();
    if (k.seeds(b)) {
      put(folder, SEEDS, b);
      return k.seeds.size() == 1 ? "1 seed was added." : k.seeds.size() + " seeds were added.";
    }
    k.text(b);
    if (!k.isEmpty()) {
      put(folder, AES, b);
      return "Your keys were added." + (k.keys.containsKey("generator") || !k.keys.keySet().stream().anyMatch(x -> x.endsWith("x")) ? ""
          : " The file has no \"generator\" line, which most encrypted games need.");
    }
    // the boot ROM, whole or its protected half: only the two keys an import uses are kept, not the file
    int half = b.length == 0x10000 ? 0x8000 : 0;
    if (b.length != 0x8000 && b.length != 0x10000) throw notOne();
    byte[] game = Arrays.copyOfRange(b, half + 0x59D0, half + 0x59E0), title = Arrays.copyOfRange(b, half + 0x5A20, half + 0x5A30);
    if (flat(game) || flat(title)) throw notOne();
    put(folder, BOOT, ("slot0x2CKeyX=" + hex(game) + "\nslot0x3DKeyX=" + hex(title) + "\n").getBytes(StandardCharsets.US_ASCII));
    return "The boot ROM's keys were added. Encrypted games need aes_keys.txt too.";
  }

  private static Refused notOne() { return new Refused("This is not a keys file. Choose aes_keys.txt, boot9.bin or seeddb.bin, from your own console."); }

  private static boolean flat(byte[] b) {
    for (byte x : b) if (x != b[0]) return false;
    return true;
  }

  private static void put(File folder, String name, byte[] b) throws IOException {
    File part = new File(folder, name + ".part");
    try (FileOutputStream out = new FileOutputStream(part)) {
      out.write(b);
      out.getFD().sync();
    }
    if (!part.renameTo(new File(folder, name))) throw new IOException("Could not store the keys.");
  }

  private void text(byte[] b) {
    for (String line : new String(b, StandardCharsets.UTF_8).split("[\\r\\n]+")) {
      if (line.length() > 1000) continue;
      Matcher m = LINE.matcher(line);
      if (!m.matches()) continue;
      String name = m.group(1).toLowerCase(Locale.ROOT);
      byte[] key = unhex(m.group(2));
      Matcher slot = SLOT.matcher(name), common = COMMON.matcher(name), seed = SEED.matcher(name);
      if (slot.matches()) keys.put(Integer.parseInt(slot.group(1), 16) + slot.group(2), key);
      else if (common.matches()) keys.put("common" + common.group(1) + (common.group(2).isEmpty() ? "y" : common.group(2)), key);
      else if (name.equals("generator") || name.equals("generatorconstant") || name.equals("generator_constant")) keys.put("generator", key); // Azahar's name, and others'
      else if (seed.matches()) seeds.put(Long.parseUnsignedLong(seed.group(1), 16), key);
    }
  }

  // seeddb.bin: how many, then each title's id and seed, 32 bytes a title
  private boolean seeds(byte[] b) {
    ByteBuffer d = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
    if (b.length < 0x30 || (b.length - 0x10) % 0x20 != 0) return false;
    int n = d.getInt(0);
    if (n < 1 || n != (b.length - 0x10) / 0x20) return false;
    for (int i = 0; i < n; ++i) seeds.put(d.getLong(0x10 + 0x20 * i), Arrays.copyOfRange(b, 0x18 + 0x20 * i, 0x28 + 0x20 * i));
    return true;
  }

  /** The key a slot makes of its key X and that key Y, as the console's AES engine does. */
  private byte[] made(int slot, byte[] y) throws Refused.Keys {
    byte[] x = keys.get(slot + "x"), generator = keys.get("generator");
    String name = String.format(Locale.ROOT, "slot0x%02XKeyX", slot);
    if (x == null) throw missing(isEmpty() ? null : name);
    if (generator == null) throw missing("generator");
    BigInteger v = turned(new BigInteger(1, x), 2).xor(new BigInteger(1, y)).add(new BigInteger(1, generator)).mod(BigInteger.ONE.shiftLeft(128));
    return Arrays.copyOfRange(turned(v, 87).or(BigInteger.ONE.shiftLeft(128)).toByteArray(), 1, 17);
  }

  private static BigInteger turned(BigInteger v, int by) { return v.shiftLeft(by).or(v.shiftRight(128 - by)).mod(BigInteger.ONE.shiftLeft(128)); }

  private static Refused.Keys missing(String name) {
    return new Refused.Keys(name == null ? "This file is encrypted." + HOW
        : "This file is encrypted, and your keys do not have the one it needs (" + name + "). Choose an aes_keys.txt from your own console that has it.");
  }

  byte[] ofGame(int slot, byte[] y) throws Refused.Keys { return made(slot, y); }

  byte[] ofTitles(int index) throws Refused.Keys {
    byte[] n = keys.get("common" + index + "n"), y = keys.get("common" + index + "y");
    if (n != null) return n;
    if (y == null) throw missing(isEmpty() ? null : "common" + index);
    return made(0x3D, y);
  }

  byte[] seed(long title) { return seeds.get(title); }

  static byte[] unhex(String s) {
    byte[] b = new byte[s.length() / 2];
    for (int i = 0; i < b.length; ++i) b[i] = (byte) Integer.parseInt(s.substring(2 * i, 2 * i + 2), 16);
    return b;
  }

  private static String hex(byte[] b) {
    StringBuilder s = new StringBuilder();
    for (byte x : b) s.append(String.format(Locale.ROOT, "%02X", x));
    return s.toString();
  }
}
