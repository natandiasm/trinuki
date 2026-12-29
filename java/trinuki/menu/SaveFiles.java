package trinuki.menu;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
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
  private static final int BACKUPS = 5;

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

  static String date(long when) { return new SimpleDateFormat(Words.of("MMM d, yyyy HH:mm"), Words.locale()).format(new Date(when)); }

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

  static void exportZip(Game j, OutputStream to) throws IOException {
    try (ZipOutputStream zip = new ZipOutputStream(new BufferedOutputStream(to))) {
      zip.putNextEntry(new ZipEntry(LABEL));
      zip.write((j.name + "\n" + j.rom.title + "\n").getBytes(StandardCharsets.UTF_8));
      zip.closeEntry();
      String root = j.saves().getPath() + "/";
      for (File f : walk(j.saves())) {
        ZipEntry e = new ZipEntry(f.getPath().substring(root.length()));
        e.setTime(f.lastModified());
        zip.putNextEntry(e);
        Files.copy(f.toPath(), zip);
        zip.closeEntry();
      }
    }
  }

  static List<File> backups(Game j) {
    List<File> list = new ArrayList<>();
    File[] f = new File(j.folder, "backups").listFiles((d, n) -> n.endsWith(".zip"));
    if (f != null) Collections.addAll(list, f);
    list.sort((a, b) -> b.getName().compareTo(a.getName()));
    return list;
  }

  /** The saves as they are, kept in the game's backups folder (the last few). Nothing to keep: null. */
  static File backUp(Game j) throws IOException {
    if (walk(j.saves()).isEmpty()) return null;
    File folder = new File(j.folder, "backups");
    if (!folder.isDirectory() && !folder.mkdirs()) throw new IOException("could not create the backups folder");
    File zip = new File(folder, new SimpleDateFormat("yyyy-MM-dd-HHmmss-SSS", Locale.ROOT).format(new Date()) + ".zip"), part = new File(zip.getPath() + ".part");
    exportZip(j, new FileOutputStream(part));
    if (!part.renameTo(zip)) throw new IOException("could not write the backup");
    List<File> all = backups(j);
    for (int i = BACKUPS; i < all.size(); ++i) all.get(i).delete();
    return zip;
  }

  /**
   * The saves replaced by a zip's: unpacked whole beside them first, the current ones backed up, then the folders
   * swapped. Anything wrong with the zip leaves the saves untouched.
   */
  static int importZip(Game j, InputStream from) throws IOException {
    File fresh = new File(j.folder, "user.new"), previous = new File(j.folder, "user.old");
    erase(fresh);
    try {
      if (!fresh.mkdirs()) throw new IOException("could not create a folder");
      int n = unpack(j, from, fresh);
      if (n == 0) throw new IOException("There are no saves in this zip.");
      backUp(j);
      erase(previous);
      if (j.saves().exists() && !j.saves().renameTo(previous)) throw new IOException("could not replace the saves");
      if (!fresh.renameTo(j.saves())) {
        previous.renameTo(j.saves());
        throw new IOException("could not replace the saves");
      }
      erase(previous);
      return n;
    } finally {
      erase(fresh);
    }
  }

  private static int unpack(Game j, InputStream from, File to) throws IOException {
    String root = to.getCanonicalPath() + File.separator;
    int n = 0, known = 0;
    try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(from))) {
      byte[] b = new byte[65536];
      for (ZipEntry e; (e = zip.getNextEntry()) != null;) {
        String name = e.getName().replace('\\', '/');
        if (name.equals(LABEL)) {
          byte[] label = new byte[256];
          int readCount = 0;
          for (int k; readCount < label.length && (k = zip.read(label, readCount, label.length - readCount)) > 0;) readCount += k;
          String[] lines = new String(label, 0, readCount, StandardCharsets.UTF_8).split("\n");
          if (!lines[0].equals(j.name))
            throw new IOException("These saves belong to another game" + (lines.length > 1 ? ": " + lines[1] : "") + ".");
          ++known;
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
    return n;
  }
}
