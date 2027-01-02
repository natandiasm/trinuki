package trinuki.menu;

import android.content.Context;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

// A game: the folder <name> of the app's own that holds its rom.3ds, or rom.nds for a DS one, laid out as the engine expects (src/host/android.cpp).
final class Game {
  final String name; // t%016x of the title id: the folder, and the module's name
  final File folder;
  final Rom rom;

  private Game(File folder, Rom rom) {
    this.folder = folder;
    this.name = folder.getName();
    this.rom = rom;
    if (rom.title.isEmpty()) rom.title = name;
  }

  private static final Map<String, Rom> KNOWN = new HashMap<>(); // each ROM file read once

  static File base(Context c) { return c.getExternalFilesDir(null); }

  static String nameOf(Rom rom) { return String.format(Locale.ROOT, rom.ds ? "ds%08x" : "t%016x", rom.id); }
  static String fileOf(Rom rom) { return rom.ds ? "rom.nds" : "rom.3ds"; }

  /** A name fit to be a folder of ours: letters, digits, _ and -; never a path. */
  static boolean validName(String name) { return name != null && name.matches("[A-Za-z0-9_-]{1,64}"); }

  static List<Game> all(Context c) {
    List<Game> games = new ArrayList<>();
    File[] folders = base(c) == null ? null : base(c).listFiles(File::isDirectory);
    if (folders == null) return games;
    for (File p : folders) {
      File rom = new File(p, "rom.3ds");
      if (!rom.isFile()) rom = new File(p, "rom.nds");
      if (!validName(p.getName()) || !rom.isFile()) continue;
      // an import of saves stopped between its two renames: the saves as they were
      File user = new File(p, "user"), previous = new File(p, "user.old");
      if (previous.isDirectory() && !user.exists()) previous.renameTo(user);
      String version = rom.getPath() + " " + rom.lastModified() + " " + rom.length();
      try (FileInputStream in = KNOWN.containsKey(version) ? null : new FileInputStream(rom)) {
        if (in != null) KNOWN.put(version, Rom.read(in.getChannel()));
        games.add(new Game(p, KNOWN.get(version)));
      } catch (IOException e) {
        // not a ROM we can run: not shown
      }
    }
    games.sort((a, b) -> a.rom.title.compareToIgnoreCase(b.rom.title));
    return games;
  }

  File module() { return new File(folder, "lib" + name + "_aot.so"); }
  File saves() { return new File(folder, "user"); }
  boolean ready() {
    return module().isFile() && rom.ds || module().isFile() && new File(folder, "code.bin").isFile() && new File(folder, "exh.bin").isFile();
  }

  /** What the game's code is made with (build.sh writes it): another word, and preparing it again makes another code. */
  static String recompiler(Context c, boolean ds) {
    try (InputStream in = c.getAssets().open(ds ? "recompiler-ds.txt" : "recompiler.txt")) {
      byte[] b = new byte[64];
      return new String(b, 0, Math.max(0, in.read(b)), StandardCharsets.UTF_8).trim();
    } catch (IOException e) {
      return "";
    }
  }

  /** Whether another recompiler made it; not known for a 3DS game prepared before this was written down: no. */
  boolean olderCode(Context c) {
    String made = SaveFiles.tail(new File(folder, "prepared.txt"), 64).trim();
    return ready() && (rom.ds || !made.isEmpty()) && !made.equals(recompiler(c, rom.ds)); // (a DS game's is only missing when it is an old one)
  }

  static final String SEEN = "seen.ds"; // the code of a DS game met as it was played: the next preparation converts it too

  /** Whether a DS game met code its last preparation did not know: it is played all the same, slower there. */
  boolean newCode() { return rom.ds && ready() && new File(folder, SEEN).lastModified() > module().lastModified(); }

  /** What the preparation made, so that the next one starts over from the ROM there now (what it compiled is kept). */
  static void forgetPreparation(File folder) {
    for (String f : new String[] {"lib" + folder.getName() + "_aot.so", "code.bin", "exh.bin", "game.env", "shaders.pnvs", "prepared.txt"}) new File(folder, f).delete();
  }

  /** The game leaves the app; its saves, their backups and its settings stay, for the day it comes back. */
  void removeGame(Context c) {
    File[] everything = folder.listFiles();
    if (everything != null)
      for (File f : everything)
        if (!f.getName().equals("user") && !f.getName().equals("backups") && !f.getName().equals(Settings.FILE)
            && !f.getName().equals(SEEN) && !f.getName().startsWith("learned-") && !f.getName().equals("to-learn.txt")) SaveFiles.erase(f); // (the last two: code the game stopped at, for its next preparation)
    new File(c.getFilesDir(), "lib" + name + "_aot.so").delete(); // the engine's own copy
    SaveFiles.erase(new File(c.getFilesDir(), "pieces/" + name));
    SaveFiles.erase(new File(c.getFilesDir(), "ds/" + name));
    if (!rom.ds) removeTranslations(c);
    folder.delete(); // only when nothing was kept
  }

  private void removeTranslations(Context c) {
    String id = String.format(Locale.ROOT, "%016X-", rom.id);
    File[] translations = new File(c.getFilesDir(), "jeux/games").listFiles((d, n) -> n.startsWith(id));
    if (translations != null) for (File f : translations) SaveFiles.erase(f);
  }
}
