package trinuki.menu;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.DigestInputStream;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

// Files: small helpers, and a game's saves in and out of a zip.
final class SaveFiles {
  private static final String LABEL = "Trinuki-saves.txt"; // in the zip: whose saves these are
  private static final String CLOUD = "Trinuki-cloud.txt"; // in a cloud's zip: how many files it holds, of CLOUD_KEEPS alone
  private static final int BACKUPS = 5, LONGEST_TITLE = 60;
  /** What a cloud keeps of the saves: what the game itself wrote. Two folders for a 3DS game, one file for a DS game. */
  static final List<String> CLOUD_KEEPS = Arrays.asList("savedata", "extdata", "game.sav");

  static void erase(File f) {
    if (!Files.isSymbolicLink(f.toPath())) {
      File[] inner = f.listFiles();
      if (inner != null) for (File d : inner) erase(d);
    }
    f.delete();
  }

  static List<File> walk(File folder) {
    List<File> foundFiles = new ArrayList<>();
    File[] inner = folder.listFiles();
    if (inner == null) return foundFiles;
    for (File f : inner) {
      if (f.isDirectory()) foundFiles.addAll(walk(f));
      else foundFiles.add(f);
    }
    return foundFiles;
  }

  static String sizeText(long bytes) {
    if (bytes < 1000) return bytes + " B";
    if (bytes < 1000_000) return String.format(Locale.ENGLISH, "%.0f KB", bytes / 1e3);
    if (bytes < 1000_000_000) return String.format(Locale.ENGLISH, "%.1f MB", bytes / 1e6);
    return String.format(Locale.ENGLISH, "%.1f GB", bytes / 1e9);
  }

  static String date(long when) { return new SimpleDateFormat("MMM d, yyyy HH:mm", Locale.ENGLISH).format(new Date(when)); }

  static String text(File f) {
    try {
      return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
    } catch (IOException e) {
      return null;
    }
  }

  /** The end of a text file, at most that many bytes. */
  static String tail(File f, int bytes) {
    try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
      byte[] b = new byte[(int) Math.min(bytes, r.length())];
      r.seek(r.length() - b.length);
      r.readFully(b);
      return new String(b, StandardCharsets.UTF_8);
    } catch (IOException e) {
      return "";
    }
  }

  static void write(File f, String text) throws IOException {
    File part = new File(f.getPath() + ".part");
    try (FileOutputStream out = new FileOutputStream(part)) {
      out.write(text.getBytes(StandardCharsets.UTF_8));
      out.getFD().sync();
    }
    if (!part.renameTo(f)) throw new IOException("could not write " + f.getName());
  }

  static void exportZip(Game j, OutputStream to) throws IOException { exportZip(j.saves(), j.name, j.rom.title, walk(j.saves()), false, to); }

  /** Only what a cloud keeps, in a zip that importZip puts back without touching the other folders. */
  static void exportCloud(File saves, String name, String title, OutputStream to) throws IOException {
    List<File> files = cloudFiles(saves);
    if (files.isEmpty()) throw new IOException("There are no saves to send.");
    exportZip(saves, name, title, files, true, to);
  }

  private static void exportZip(File saves, String name, String title, List<File> files, boolean cloud, OutputStream to) throws IOException {
    try (ZipOutputStream zip = new ZipOutputStream(new BufferedOutputStream(to))) {
      label(zip, LABEL, name + "\n" + title + "\n");
      if (cloud) label(zip, CLOUD, files.size() + "\n");
      for (File f : files) {
        ZipEntry e = new ZipEntry(inside(saves, f));
        e.setTime(f.lastModified());
        zip.putNextEntry(e);
        Files.copy(f.toPath(), zip);
        zip.closeEntry();
      }
    }
  }

  private static void label(ZipOutputStream zip, String name, String text) throws IOException {
    zip.putNextEntry(new ZipEntry(name));
    zip.write(text.getBytes(StandardCharsets.UTF_8));
    zip.closeEntry();
  }

  private static String inside(File folder, File f) { return f.getPath().substring(folder.getPath().length() + 1); }

  static List<File> cloudFiles(File saves) {
    List<File> files = new ArrayList<>();
    for (String name : CLOUD_KEEPS) {
      File f = new File(saves, name);
      if (f.isFile()) files.add(f);
      else files.addAll(walk(f));
    }
    return files;
  }

  /** What tells two games' saves apart, of what a cloud keeps: names and contents, not dates. No saves: null. */
  static String fingerprint(File saves) throws IOException {
    List<File> files = cloudFiles(saves);
    if (files.isEmpty()) return null;
    files.sort((a, b) -> a.getPath().compareTo(b.getPath()));
    MessageDigest sum;
    try {
      sum = MessageDigest.getInstance("SHA-256");
    } catch (NoSuchAlgorithmException e) { // every Android has it
      throw new IOException(e);
    }
    byte[] b = new byte[65536];
    for (File f : files) {
      // the sizes go in too: a name's end and a file's start are never taken for each other
      ByteArrayOutputStream head = new ByteArrayOutputStream();
      byte[] name = inside(saves, f).getBytes(StandardCharsets.UTF_8);
      DataOutputStream out = new DataOutputStream(head);
      out.writeInt(name.length);
      out.write(name);
      out.writeLong(f.length());
      sum.update(head.toByteArray());
      try (InputStream in = new DigestInputStream(new FileInputStream(f), sum)) {
        while (in.read(b) > 0) continue;
      }
    }
    StringBuilder hex = new StringBuilder();
    for (byte x : sum.digest()) hex.append(String.format(Locale.ROOT, "%02x", x));
    return hex.toString();
  }

  /** Where a game's saves are in the cloud: a title a person knows, and the game's name, which is what counts. */
  static String cloudPath(String title, String name) {
    StringBuilder safe = new StringBuilder();
    title.codePoints().forEach(c -> {
      if (Character.isLetterOrDigit(c) || c == '-' || c == '_') safe.appendCodePoint(c);
      else if (safe.length() > 0 && safe.charAt(safe.length() - 1) != ' ') safe.append(' ');
    });
    if (safe.length() > LONGEST_TITLE) safe.setLength(Character.isHighSurrogate(safe.charAt(LONGEST_TITLE - 1)) ? LONGEST_TITLE - 1 : LONGEST_TITLE);
    String shown = safe.toString().trim();
    return "/" + (shown.isEmpty() ? "Game" : shown) + " [" + name + "].zip";
  }

  /** A cloud's zip read whole, as importZip would: the fingerprint of its saves. work: a folder of its own, erased after. */
  static String inspectCloud(String name, File zip, File work) throws IOException {
    erase(work);
    try (InputStream in = new FileInputStream(zip)) {
      if (!work.mkdirs()) throw new IOException("could not create a folder");
      if (!unpack(name, in, work).cloud) throw new IOException("This file is not a cloud save of Trinuki.");
      String print = fingerprint(work);
      if (print == null) throw new IOException("There are no saves in this zip.");
      return print;
    } finally {
      erase(work);
    }
  }

  static List<File> backups(Game j) { return backups(j.folder); }

  private static List<File> backups(File game) {
    List<File> list = new ArrayList<>();
    File[] f = new File(game, "backups").listFiles((d, n) -> n.endsWith(".zip"));
    if (f != null) Collections.addAll(list, f);
    list.sort((a, b) -> b.getName().compareTo(a.getName()));
    return list;
  }

  /** The saves as they are, kept in the game's backups folder (the last few). Nothing to keep: null. */
  static File backUp(Game j) throws IOException { return backUp(j.folder, j.name, j.rom.title); }

  static File backUp(File game, String name, String title) throws IOException {
    File saves = new File(game, "user"), folder = new File(game, "backups");
    List<File> files = walk(saves);
    if (files.isEmpty()) return null;
    if (!folder.isDirectory() && !folder.mkdirs()) throw new IOException("could not create the backups folder");
    File zip = newBackup(folder), part = new File(zip.getPath() + ".part");
    exportZip(saves, name, title, files, false, new FileOutputStream(part));
    if (!part.renameTo(zip)) throw new IOException("could not write the backup");
    fewBackups(game);
    return zip;
  }

  /** A zip of this game's saves, already looked through, moved among its backups. */
  static void keepBackup(File game, File zip) throws IOException {
    File folder = new File(game, "backups");
    if (!folder.isDirectory() && !folder.mkdirs()) throw new IOException("could not create the backups folder");
    File kept = newBackup(folder), part = new File(kept.getPath() + ".part");
    try {
      Files.copy(zip.toPath(), part.toPath(), StandardCopyOption.REPLACE_EXISTING); // (the cache may be on another disk)
      if (!part.renameTo(kept)) throw new IOException("could not write the backup");
    } finally {
      part.delete();
    }
    fewBackups(game);
  }

  private static File newBackup(File folder) { return new File(folder, new SimpleDateFormat("yyyy-MM-dd-HHmmss-SSS", Locale.ROOT).format(new Date()) + ".zip"); }

  private static void fewBackups(File game) {
    List<File> all = backups(game);
    for (int i = BACKUPS; i < all.size(); ++i) all.get(i).delete();
  }

  /**
   * The saves replaced by a zip's: unpacked whole beside them first, the current ones backed up, then the folders
   * swapped. Anything wrong with the zip leaves the saves untouched. A cloud's zip replaces only what a cloud keeps.
   */
  static int importZip(Game j, InputStream from) throws IOException { return importZip(j.folder, j.name, j.rom.title, from); }

  static int importZip(File game, String name, String title, InputStream from) throws IOException {
    File saves = new File(game, "user"), fresh = new File(game, "user.new"), previous = new File(game, "user.old");
    erase(fresh);
    try {
      if (!fresh.mkdirs()) throw new IOException("could not create a folder");
      Unpacked zip = unpack(name, from, fresh);
      if (zip.cloud) keepOthers(saves, fresh);
      if (zip.files == 0 || zip.cloud && cloudFiles(fresh).isEmpty()) throw new IOException("There are no saves in this zip.");
      backUp(game, name, title);
      erase(previous);
      if (saves.exists() && !saves.renameTo(previous)) throw new IOException("could not replace the saves");
      if (!fresh.renameTo(saves)) {
        previous.renameTo(saves);
        throw new IOException("could not replace the saves");
      }
      erase(previous);
      return zip.files;
    } finally {
      erase(fresh);
    }
  }

  // what a cloud does not keep, copied beside its saves: moved, a stop half way would lose it
  private static void keepOthers(File saves, File fresh) throws IOException {
    File[] taken = fresh.listFiles((d, n) -> !CLOUD_KEEPS.contains(n)), own = saves.listFiles((d, n) -> !CLOUD_KEEPS.contains(n));
    if (taken != null) for (File f : taken) erase(f);
    if (own != null) for (File f : own) copy(f, new File(fresh, f.getName()));
  }

  private static void copy(File from, File to) throws IOException {
    if (from.isDirectory()) {
      File[] inner = from.listFiles();
      if (inner == null || !to.mkdir()) throw new IOException("could not copy " + from.getName());
      for (File f : inner) copy(f, new File(to, f.getName()));
      return;
    }
    if (to.getParentFile().getUsableSpace() - from.length() < 64 << 20) throw new IOException("There is not enough free space on this device.");
    Files.copy(from.toPath(), to.toPath());
    to.setLastModified(from.lastModified());
  }

  private static final class Unpacked {
    int files;
    boolean cloud; // a cloud's zip, and whole
  }

  private static Unpacked unpack(String game, InputStream from, File to) throws IOException {
    String root = to.getCanonicalPath() + File.separator;
    int n = 0, known = 0;
    boolean labelled = false;
    String count = null;
    try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(from))) {
      byte[] b = new byte[65536];
      for (ZipEntry e; (e = zip.getNextEntry()) != null;) {
        String name = e.getName().replace('\\', '/');
        if (name.equals(LABEL)) {
          String[] lines = start(zip).split("\n");
          if (!lines[0].equals(game))
            throw new IOException("These saves belong to another game" + (lines.length > 1 ? ": " + lines[1] : "") + ".");
          ++known;
          labelled = true;
          continue;
        }
        if (name.equals(CLOUD)) {
          count = start(zip).trim();
          continue;
        }
        if (name.startsWith("user/")) name = name.substring(5); // the folder itself zipped by hand
        if (name.isEmpty()) continue;
        // a path that leaves the folder: the whole zip refused
        File f = new File(to, name);
        if (name.startsWith("/") || !(f.getCanonicalPath() + (e.isDirectory() ? File.separator : "")).startsWith(root))
          throw new IOException("The zip has invalid paths and was refused.");
        if (e.isDirectory()) continue;
        if (name.matches("(savedata|extdata|savestates|sdmc|nand)/.*")) ++known;
        if (++n > 20000) throw new IOException("The zip has too many files.");
        File parent = f.getParentFile();
        if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("The zip has invalid paths and was refused.");
        try (OutputStream out = new FileOutputStream(f)) {
          for (int k; (k = zip.read(b)) > 0;) {
            out.write(b, 0, k);
            if (to.getUsableSpace() < 64 << 20) throw new IOException("There is not enough free space on this device.");
          }
        }
        if (e.getTime() > 0) f.setLastModified(e.getTime());
      }
    } catch (IllegalArgumentException e) { // a name that is no text, a broken header
      throw new IOException("The zip is damaged.");
    }
    if (known == 0) throw new IOException("This file is not a Trinuki saves zip.");
    // a zip cut between two files reads as a shorter one
    if (count != null && !(labelled && count.equals(String.valueOf(n)))) throw new IOException("The zip is damaged.");
    Unpacked all = new Unpacked();
    all.files = n;
    all.cloud = count != null;
    return all;
  }

  private static String start(InputStream in) throws IOException {
    byte[] b = new byte[256];
    int n = 0;
    for (int k; n < b.length && (k = in.read(b, n, b.length - n)) > 0;) n += k;
    return new String(b, 0, n, StandardCharsets.UTF_8);
  }
}
