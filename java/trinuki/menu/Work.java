package trinuki.menu;

import android.content.Context;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

// The long work, one at a time: a ROM copied in, a game prepared (translated and compiled on the device). It belongs
// to the process, not to the activity; WorkService keeps the process in the foreground meanwhile.
final class Work {
  enum Kind { IMPORT, PREPARE }
  enum Phase { COPYING, TOOLS, TRANSLATING, COMPILING, LINKING, FINISHING }

  private static final Handler MAIN = new Handler(Looper.getMainLooper());
  private static final int LINES = 200;
  private static Work current;             // the last one, ended or not; null once dismissed
  private static Runnable listener;         // the menu on the screen

  final Kind kind;
  final String title;
  volatile String game;                    // the game's folder; an import: known at its end
  volatile Phase phase;
  volatile long finished, total;              // bytes copied, files compiled
  volatile boolean ended, cancelled;
  volatile String error;                    // why it failed, for the player
  volatile long phaseSince = SystemClock.elapsedRealtime();
  final long beginning = SystemClock.elapsedRealtime();
  boolean quiet;                          // the app's own idea: it asks nothing at its end, and a game started meanwhile stops it
  List<String> after;                     // the game started again once prepared, with these settings; null: not
  private final ArrayDeque<String> lines = new ArrayDeque<>();
  private volatile int process;           // the script's shell

  private Work(Kind kind, String title, String game, Phase phase) {
    this.kind = kind;
    this.title = title;
    this.game = game;
    this.phase = phase;
  }

  static Work current() { return current; }
  static boolean busy() { return current != null && !current.ended; }
  static void dismiss() { if (!busy()) current = null; }
  static void listen(Runnable r) { listener = r; }
  static boolean visible() { return listener != null; }

  /** The share done, 0..1; -1: not measurable now. */
  float part() {
    if (ended && error == null && !cancelled) return 1;
    if (total <= 0) return -1;
    if (phase == Phase.COPYING || phase == Phase.COMPILING) return Math.min(1, finished / (float) total);
    return phase.ordinal() > Phase.COMPILING.ordinal() ? 1 : -1;
  }

  /** Seconds left at the pace so far; -1: unknown. */
  long left() {
    long elapsed = SystemClock.elapsedRealtime() - phaseSince;
    if (part() < 0 || phase == Phase.LINKING || phase == Phase.FINISHING || finished < (phase == Phase.COPYING ? 32 << 20 : 3) || elapsed < 2000) return -1;
    return (long) (elapsed / 1000. / finished * (total - finished)) + 1;
  }

  String[] lastLines(int n) {
    synchronized (lines) {
      List<String> l = new ArrayList<>(lines);
      return l.subList(Math.max(0, l.size() - n), l.size()).toArray(new String[0]);
    }
  }

  private void advance(Phase f) {
    if (phase == f) return;
    phase = f;
    phaseSince = SystemClock.elapsedRealtime();
  }

  private long notified;
  private void tell(boolean already) { // at most four times a second
    long now = SystemClock.elapsedRealtime();
    if (!already && now - notified < 250) return;
    notified = now;
    MAIN.post(() -> {
      WorkService.refresh(this);
      if (listener != null) listener.run();
    });
  }

  private void begin(Context c, Job job) {
    current = this;
    Context app = c.getApplicationContext();
    WorkService.begin(app);
    new Thread(() -> {
      try {
        job.act(app);
      } catch (IOException | RuntimeException e) {
        if (!cancelled) error = e.getMessage() == null ? e.toString() : e.getMessage();
      }
      ended = true;
      tell(true);
    }, "work").start();
  }

  private interface Job { void act(Context c) throws IOException; }

  void stopWork() {
    cancelled = true;
    if (process > 1) halt(process);
  }

  // a process and all it started (python, the compilers): each held still before its children are looked for, so that
  // it starts no more of them, then all ended
  private static void halt(int root) {
    List<Integer> all = new ArrayList<>();
    all.add(root);
    for (int i = 0; i < all.size(); ++i) {
      signal(all.get(i), OsConstants.SIGSTOP);
      File[] processes = new File("/proc").listFiles((d, n) -> n.matches("\\d+"));
      if (processes == null) continue;
      for (File p : processes) {
        String line = SaveFiles.text(new File(p, "stat")); // "pid (name) state parent ..."
        if (line == null) continue;
        String[] fields = line.substring(line.lastIndexOf(')') + 1).trim().split(" ");
        if (fields.length > 1 && fields[1].equals(String.valueOf(all.get(i)))) all.add(Integer.parseInt(p.getName()));
      }
    }
    for (int p : all) signal(p, OsConstants.SIGKILL);
  }

  private static void signal(int process, int which) {
    try {
      Os.kill(process, which);
    } catch (ErrnoException e) {
      // ended just now
    }
  }

  // ---- a ROM copied into a folder of the app's own ----

  static Work importRom(Context c, ParcelFileDescriptor from, String fileName) {
    Work t = new Work(Kind.IMPORT, fileName, null, Phase.COPYING);
    t.begin(c, app -> t.copyRom(app, from));
    return t;
  }

  volatile boolean keys;                    // an import stopped by an encrypted file: the player's keys may open it

  private void copyRom(Context c, ParcelFileDescriptor from) throws IOException {
    File base = Game.base(c), folder = new File(base, "importing"), part = new File(folder, "rom.part"), whole = new File(folder, "source.part");
    try (FileInputStream in = new ParcelFileDescriptor.AutoCloseInputStream(from)) {
      if (base == null) throw new IOException("This device's storage is not available.");
      SaveFiles.erase(folder);
      if (!folder.mkdirs()) throw new IOException("Could not create a folder for the game.");
      FileInputStream file = in;
      if (!anywhere(in.getChannel())) { // a cloud's, read only once and in order: copied here first
        copyOnce(in, from.getStatSize(), whole, base);
        if (cancelled) return;
        file = new FileInputStream(whole);
      }
      try {
        Import rom = Import.open(new Source.OfFile(file.getChannel()), title, Keys.load(keysFolder(c)));
        if (cancelled) return;
        if (file != in && rom.asIs()) {
          if (!whole.renameTo(part)) throw new IOException("Could not store the ROM.");
        } else {
          spaceFor(rom.size(), base);
          finished = 0;
          total = rom.size();
          phaseSince = SystemClock.elapsedRealtime();
          try (RandomAccessFile out = new RandomAccessFile(part, "rw")) {
            rom.write(out, done -> {
              if (cancelled) throw new IOException("cancelled");
              finished = done;
              tell(false);
            });
            out.getFD().sync();
          }
        }
      } finally {
        if (file != in) file.close();
      }
      Rom rom;
      try (FileInputStream copyOf = new FileInputStream(part)) {
        rom = Rom.read(copyOf.getChannel());
      }
      if (cancelled) return;
      String name = Game.nameOf(rom);
      File destination = new File(base, name);
      if (!destination.isDirectory() && !destination.mkdirs()) throw new IOException("Could not create the game's folder.");
      // there already: its ROM replaced, its saves and settings kept
      if (!part.renameTo(new File(destination, Game.fileOf(rom)))) throw new IOException("Could not store the ROM.");
      Game.forgetPreparation(destination);
      game = name;
    } catch (Refused.Keys e) {
      keys = true;
      throw e;
    } catch (OutOfMemoryError e) {
      throw new IOException("This device ran out of memory. Close other apps and try again.");
    } finally {
      if (base != null) SaveFiles.erase(folder);
    }
  }

  static File keysFolder(Context c) { return new File(c.getFilesDir(), "keys"); } // the app's own: no other app sees it

  // a file on this device can be read at any place; a pipe says no
  private static boolean anywhere(FileChannel f) {
    try {
      return f.size() > 0 && f.read(ByteBuffer.allocate(1), f.size() - 1) == 1 && f.read(ByteBuffer.allocate(1), 0) == 1;
    } catch (IOException e) {
      return false;
    }
  }

  private static void spaceFor(long size, File base) throws IOException {
    long needed = size + (300L << 20); // the preparation's own needs
    if (needed > base.getUsableSpace())
      throw new IOException("Not enough space: it needs " + SaveFiles.sizeText(needed) + " and there are " + SaveFiles.sizeText(base.getUsableSpace()) + " free.");
  }

  private void copyOnce(InputStream in, long size, File to, File base) throws IOException {
    total = Math.max(0, size); // may be unknown
    spaceFor(total, base);
    try (FileOutputStream out = new FileOutputStream(to)) {
      byte[] b = new byte[1 << 20];
      long look = 64 << 20;
      for (int n; (n = in.read(b)) > 0;) {
        if (cancelled) return;
        out.write(b, 0, n);
        finished += n;
        if (finished > look) {
          look = finished + (64 << 20);
          if (base.getUsableSpace() < 100 << 20) throw new IOException("This device ran out of space during the copy.");
        }
        tell(false);
      }
    }
  }

  // ---- a game prepared: the engine's own script (prepare.sh, taken from its source by build.sh) ----

  /** learn: why the game stopped, for the script to learn; null or empty: nothing. */
  static Work prepare(Context c, Game j, String learn, List<String> after) {
    Work t = new Work(Kind.PREPARE, j.rom.title, j.name, Phase.TOOLS);
    t.after = after;
    t.begin(c, app -> t.run(app, j, learn == null ? "" : learn));
    return t;
  }

  private void run(Context c, Game j, String learn) throws IOException {
    String script;
    try (InputStream in = c.getAssets().open(j.rom.ds ? "prepare-ds.sh" : "prepare.sh")) {
      byte[] b = new byte[65536];
      int n = 0;
      for (int k; (k = in.read(b, n, b.length - n)) > 0;) n += k;
      script = new String(b, 0, n, StandardCharsets.UTF_8);
    }
    ProcessBuilder p = new ProcessBuilder("/system/bin/sh", "-c", "echo \"[pid] $$\"\n" + script);
    Map<String, String> e = p.environment();
    e.put("L", c.getApplicationInfo().nativeLibraryDir);
    e.put("I", c.getFilesDir().getPath());
    e.put("G", j.folder.getPath());
    e.put("B", Game.base(c).getPath());
    e.put("N", j.name);
    e.put("A", learn);
    // an x86 machine (Chromebook, emulator) runs these ARM programs through a translator, which takes the path of their
    // libraries by a name of its own; ARM phones do not look at it
    if (!Build.SUPPORTED_ABIS[0].startsWith("arm"))
      e.put("NDK_TRANSLATION_GUEST_LD_LIBRARY_PATH", new File(c.getFilesDir(), "prep/py/lib").getPath());
    p.directory(c.getFilesDir()).redirectErrorStream(true).redirectInput(new File("/dev/null"));
    Process running = p.start();
    try (BufferedReader r = new BufferedReader(new InputStreamReader(running.getInputStream(), StandardCharsets.UTF_8));
         FileWriter log = new FileWriter(new File(Game.base(c), "preparation.log"))) {
      for (String line; (line = r.readLine()) != null;) {
        if (line.startsWith("[pid] ")) {
          process = Integer.parseInt(line.substring(6).trim());
          if (cancelled) stopWork();
          continue;
        }
        log.write(line + "\n");
        log.flush();
        read(line);
        tell(false);
      }
    } catch (IOException x) {
      if (!cancelled) throw x;
    }
    int exitCode;
    try {
      exitCode = running.waitFor();
    } catch (InterruptedException x) {
      throw new IOException(x);
    }
    process = 0;
    if (cancelled) return;
    if (exitCode != 0) {
      String everything = String.join("\n", lastLines(LINES));
      error = everything.contains("No space left") ? "There is not enough free space on this device."
          : everything.contains("still not translated") || everything.contains("still without code") || everything.contains("no hint for it")
              ? "The game reached code the translator cannot convert yet. Trying again with this version will not help."
          : exitCode == 128 + 9 ? "Android stopped the preparation, probably for lack of memory. Close other apps and try again: what was already compiled is reused."
          : "The preparation stopped with an error.";
    } else if (!j.ready()) error = "The preparation ended without producing the game.";
    else SaveFiles.write(new File(j.folder, "prepared.txt"), Game.recompiler(c, j.rom.ds));
  }

  // the progress, from the lines of ctrn.py and build_module.py, as the engine's menu reads them
  private void read(String line) {
    if (line.contains("translating the code")) advance(Phase.TRANSLATING);
    else if (line.matches("\\d+ objects kept, \\d+ to compile")) {
      finished = 0;
      total = Long.parseLong(line.replaceAll(".*, (\\d+) to.*", "$1"));
      advance(total == 0 ? Phase.LINKING : Phase.COMPILING);
    } else if (line.startsWith("compiled ") && !line.startsWith("compiled alone") && phase == Phase.COMPILING) {
      if (++finished >= total) advance(Phase.LINKING);
    } else if (line.contains("[ctrn] compiled in") || line.contains("shader binaries")) advance(Phase.FINISHING);
    synchronized (lines) {
      lines.addLast(line);
      if (lines.size() > LINES) lines.removeFirst();
    }
  }
}
