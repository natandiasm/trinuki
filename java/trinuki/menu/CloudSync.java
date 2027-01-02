package trinuki.menu;

import java.io.File;
import java.io.IOException;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.locks.ReentrantLock;
import java.util.function.Predicate;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// One game's saves and the cloud's, brought to the same. What is here is replaced only on the player's word, or
// by what follows it as the game starts, and never touched while the game is open; what is replaced, on either side, stays among the game's backups.
final class CloudSync {
  /** Held by whoever reads a game's saves whole or moves them; a game starts only when it is free. Never held over the network. */
  static final ReentrantLock SAVES = new ReentrantLock();

  private static final Pattern FILE = Pattern.compile("(.*) \\[([A-Za-z0-9_-]{1,64})\\]\\.zip");

  /** Where the saves go: Dropbox. */
  interface Box {
    List<Dropbox.Remote> list() throws IOException;
    Dropbox.Remote upload(String path, File zip, String rev) throws IOException;
    Dropbox.Remote download(String path, File to) throws IOException;
  }

  /** NOTHING: no saves on either side. NEWER, ONLY_CLOUD: there are some to restore. */
  enum Result { NOTHING, SAVED, NEWER, ONLY_CLOUD, CONFLICT }

  /** What a game about to start needs. GET: the cloud's saves follow the ones here. ASK: both sides changed. */
  enum Before { START, GET, ASK }

  /** The game is being played. */
  static final class Open extends IOException {
    private Open() { super("The game is open. Close it first."); }
  }

  private final Box box;
  private final File work;
  private final Predicate<String> open;
  private final Set<String> replayed = new HashSet<>();        // played since their sync began
  private final Map<String, String> asked = new HashMap<>();   // the conflicts already found: both sides, as they were

  /** work: a folder for what comes and goes. open: whether that game is on. */
  CloudSync(Box box, File work, Predicate<String> open) {
    this.box = box;
    this.work = work;
    this.open = open;
  }

  /** The title and the game in the name of a cloud's file; null: not one of ours. */
  static String title(String file) { return part(file, 1); }
  static String game(String file) { return part(file, 2); }

  private static String part(String file, int n) {
    Matcher m = FILE.matcher(file);
    return m.matches() ? m.group(n) : null;
  }

  /** The cloud's file for a game, under any title; null: none. */
  static Dropbox.Remote find(List<Dropbox.Remote> all, String title, String name) {
    Dropbox.Remote found = null;
    for (Dropbox.Remote r : all) {
      if (("/" + r.name).equals(SaveFiles.cloudPath(title, name))) return r;
      if (name.equals(game(r.name)) && (found == null || r.modified > found.modified)) found = r;
    }
    return found;
  }

  /** The game is about to start, or its saves were changed by hand: to be sent after. */
  synchronized void played(File folder, String name) throws IOException {
    replayed.add(name);
    CloudState s = CloudState.read(folder);
    s.pending = true;
    s.write(folder);
  }

  // rev null: the same as before
  private synchronized void settled(File folder, String name, String rev, String fingerprint) throws IOException {
    CloudState s = CloudState.read(folder);
    if (rev != null) {
      s.rev = rev;
      s.fingerprint = fingerprint;
      s.when = System.currentTimeMillis();
    }
    s.pending = replayed.contains(name);
    s.write(folder);
    asked.remove(name);
  }

  private synchronized void begin(String name) { replayed.remove(name); }

  /** Sends what is newer here. What is newer in the cloud is only told. all: the cloud's files now. */
  Result sync(File folder, String name, String title, List<Dropbox.Remote> all) throws IOException {
    Dropbox.Remote there = find(all, title, name);
    CloudState s;
    String here;
    SAVES.lock();
    try {
      begin(name); // (before the look: a start just after it is marked again)
      closed(name);
      s = CloudState.read(folder);
      here = SaveFiles.fingerprint(new File(folder, "user"));
    } finally {
      SAVES.unlock();
    }
    switch (s.decide(here, there == null ? null : there.rev)) {
      case UPLOAD:
        send(folder, name, title, there);
        return Result.SAVED;
      case CONFLICT:
        String both = here + " " + there.rev;
        synchronized (this) {
          if (both.equals(asked.get(name))) return Result.CONFLICT;
        }
        File zip = new File(work, "cloud-in.zip");
        try {
          Dropbox.Remote got = download(there, zip);
          if (!SaveFiles.inspectCloud(name, zip, unpacked()).equals(here)) {
            synchronized (this) {
              asked.put(name, both);
            }
            return Result.CONFLICT;
          }
          settled(folder, name, got.rev, here);
          return Result.SAVED;
        } finally {
          zip.delete();
        }
      default:
        if (s.pending) settled(folder, name, null, null); // opened, and nothing saved
        return there == null ? Result.NOTHING : here == null ? Result.ONLY_CLOUD : there.rev.equals(s.rev) ? Result.SAVED : Result.NEWER;
    }
  }

  /** Nothing is replaced yet. */
  Before before(File folder, String name, String title, List<Dropbox.Remote> all) throws IOException {
    Dropbox.Remote there = find(all, title, name);
    CloudState s = CloudState.read(folder);
    String here;
    SAVES.lock();
    try {
      here = SaveFiles.fingerprint(new File(folder, "user"));
    } finally {
      SAVES.unlock();
    }
    switch (s.decide(here, there == null ? null : there.rev)) {
      case DOWNLOAD:
        return here == null && s.rev != null ? Before.START : Before.GET; // (erased here: only when asked for)
      case CONFLICT:
        return sync(folder, name, title, all) == Result.CONFLICT ? Before.ASK : Before.START; // (or the same on both)
      default:
        return Before.START;
    }
  }

  /** The cloud's saves in the game, the ones here kept as a backup. */
  void restore(File folder, String name, String title, List<Dropbox.Remote> all) throws IOException {
    closed(name);
    File zip = new File(work, "cloud-in.zip");
    try {
      Dropbox.Remote got = download(find(all, title, name), zip);
      String print = SaveFiles.inspectCloud(name, zip, unpacked());
      SAVES.lock();
      try {
        begin(name);
        closed(name);
        try (java.io.InputStream in = new java.io.FileInputStream(zip)) {
          SaveFiles.importZip(folder, name, title, in);
        }
      } finally {
        SAVES.unlock();
      }
      settled(folder, name, got.rev, print);
    } finally {
      zip.delete();
    }
  }

  /** This phone's saves in the cloud, the ones there kept as a backup here. */
  void keepPhone(File folder, String name, String title, List<Dropbox.Remote> all) throws IOException {
    closed(name);
    File zip = new File(work, "cloud-in.zip");
    try {
      Dropbox.Remote got = download(find(all, title, name), zip);
      SaveFiles.inspectCloud(name, zip, unpacked());
      SaveFiles.keepBackup(folder, zip);
      begin(name);
      send(folder, name, title, got);
    } finally {
      zip.delete();
    }
  }

  private void send(File folder, String name, String title, Dropbox.Remote there) throws IOException {
    File zip = new File(work, "cloud-out.zip");
    try {
      SAVES.lock();
      try {
        closed(name);
        try (java.io.OutputStream out = new java.io.FileOutputStream(zip)) {
          SaveFiles.exportCloud(new File(folder, "user"), name, title, out);
        }
      } finally {
        SAVES.unlock();
      }
      String print = SaveFiles.inspectCloud(name, zip, unpacked()); // of what goes, whatever happens to the saves meanwhile
      Dropbox.Remote now = box.upload(there == null ? SaveFiles.cloudPath(title, name) : "/" + there.name, zip, there == null ? null : there.rev);
      settled(folder, name, now.rev, print);
    } finally {
      zip.delete();
    }
  }

  private Dropbox.Remote download(Dropbox.Remote there, File zip) throws IOException {
    Dropbox.Remote got = there == null ? null : box.download("/" + there.name, zip);
    if (got == null) throw new IOException("These saves are no longer in the cloud.");
    return got;
  }

  private File unpacked() { return new File(work, "cloud-look"); }

  private void closed(String name) throws Open {
    if (open.test(name)) throw new Open();
  }
}
