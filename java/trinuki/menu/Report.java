package trinuki.menu;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.os.Build;

import java.io.BufferedOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

// What is needed to find why a game stopped, in one zip the player saves where they want: Android hides the app's own
// folder from most file managers. No ROM, no saves. Nothing is sent by the app.
final class Report {
  private static final int LOG_BYTES = 1 << 20;

  static void write(Activity a, Game j, String version, OutputStream to) throws IOException {
    File base = Game.base(a);
    try (ZipOutputStream zip = new ZipOutputStream(new BufferedOutputStream(to))) {
      StringBuilder about = new StringBuilder("Trinuki " + version + "\ngame: " + j.name + " (" + j.rom.title + ")\nphone: " + Build.MANUFACTURER + " " + Build.MODEL
          + ", board " + Build.BOARD + ", hardware " + Build.HARDWARE + (Build.VERSION.SDK_INT >= 31 ? ", chip " + Build.SOC_MODEL : "")
          + "\nAndroid " + Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + "), build " + Build.DISPLAY + "\n");
      ActivityManager.MemoryInfo m = new ActivityManager.MemoryInfo();
      a.getSystemService(ActivityManager.class).getMemoryInfo(m);
      about.append("memory: ").append(m.totalMem >> 20).append(" MB, free ").append(m.availMem >> 20).append(" MB\n\nsettings:\n");
      for (String v : Settings.of(a, j).variables()) about.append(v).append('\n');
      if (Build.VERSION.SDK_INT >= 30) ends(a, about, zip);
      add(zip, "about.txt", about.toString());
      for (String n : new String[] {"host.log", "host.log.1", "preparation.log"}) add(zip, n, SaveFiles.tail(new File(base, n), LOG_BYTES));
      File[] said = new File(base, "rapports-plantage").listFiles(File::isFile); // the host's own reports
      if (said != null) {
        java.util.Arrays.sort(said, (p, q) -> Long.compare(q.lastModified(), p.lastModified()));
        for (int i = 0; i < Math.min(3, said.length); ++i) add(zip, "reports/" + said[i].getName(), SaveFiles.tail(said[i], LOG_BYTES));
      }
      add(zip, "cpu.txt", String.valueOf(SaveFiles.text(new File("/proc/cpuinfo"))));
      logcat(a, zip);
    }
  }

  // how Android says the game's process ended, the last times; with a native crash, its trace (a protobuf tombstone)
  @android.annotation.TargetApi(30)
  private static void ends(Activity a, StringBuilder about, ZipOutputStream zip) throws IOException {
    about.append("\nthe game's process, last ends:\n");
    int traces = 0;
    List<ApplicationExitInfo> all = a.getSystemService(ActivityManager.class).getHistoricalProcessExitReasons(null, 0, 20);
    for (ApplicationExitInfo e : all) {
      if (!e.getProcessName().endsWith(":game")) continue;
      about.append(SaveFiles.date(e.getTimestamp())).append(": reason ").append(e.getReason()).append(", status ").append(e.getStatus())
          .append(", memory ").append(e.getRss() >> 10).append(" MB, ").append(e.getDescription()).append('\n');
      if (traces == 3) continue;
      InputStream trace = null;
      try {
        trace = e.getTraceInputStream();
      } catch (IOException | RuntimeException none) {
        // the reason above has to do
      }
      if (trace == null) continue;
      try (InputStream in = trace) {
        zip.putNextEntry(new ZipEntry("trace-" + ++traces + ".pb"));
        copy(in, zip);
        zip.closeEntry();
      }
    }
  }

  // an app may read its own lines only
  private static void logcat(Activity a, ZipOutputStream zip) throws IOException {
    File f = File.createTempFile("logcat", null, a.getCacheDir());
    try {
      Process p = new ProcessBuilder("logcat", "-d", "-t", "4000", "-b", "main,system,crash").redirectErrorStream(true).redirectOutput(f).start();
      try {
        if (!p.waitFor(10, TimeUnit.SECONDS)) p.destroyForcibly();
      } catch (InterruptedException e) {
        p.destroyForcibly();
      }
      add(zip, "logcat.txt", SaveFiles.tail(f, LOG_BYTES));
    } finally {
      f.delete();
    }
  }

  private static void add(ZipOutputStream zip, String name, String text) throws IOException {
    zip.putNextEntry(new ZipEntry(name));
    zip.write(text.getBytes(StandardCharsets.UTF_8));
    zip.closeEntry();
  }

  private static void copy(InputStream from, OutputStream to) throws IOException {
    byte[] b = new byte[65536];
    for (int n; (n = from.read(b)) > 0;) to.write(b, 0, n);
  }
}
