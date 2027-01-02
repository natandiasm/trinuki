package trinuki.menu;

import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

// Cloud save: the player's account, and what is done with it away from the screen's thread, one thing at a time. The
// tokens stay in the app's private preferences: never in the files a phone's other apps or a report see.
final class Cloud implements Dropbox.Tokens {
  /** Of a game's saves. WAITING: to be sent, when it can be. */
  enum Status { NONE, SAVED, QUEUED, SENDING, GETTING, WAITING, CONFLICT, NEWER, ONLY_CLOUD, TOO_LARGE }

  /** What keeps everything from being sent. */
  enum Trouble { NONE, OFFLINE, AGAIN, FULL, FAILED }

  /** Something to tell the player once. */
  static final class Word {
    final String title, text;
    final boolean restore; // it offers to restore every game

    private Word(String title, String text, boolean restore) {
      this.title = title;
      this.text = text;
      this.restore = restore;
    }
  }

  private static Cloud only;

  private final Context app;
  private final SharedPreferences kept;
  private final String key;
  private final Dropbox box;
  private final ExecutorService queue = Executors.newSingleThreadExecutor(r -> new Thread(r, "cloud"));
  private final Handler screen = new Handler(Looper.getMainLooper());
  private Runnable listener;         // the menu on the screen
  private boolean connecting;
  private Word word;                 // until told

  private final CloudSync sync;
  private final Map<String, Status> now = new HashMap<>(); // what the disk does not say: under way, or found out since the app started
  private List<Dropbox.Remote> files = new ArrayList<>();  // the cloud's, when last asked
  private Trouble trouble = Trouble.NONE;
  private int total, done;           // games of the work under way; total 0: none
  private boolean getting;           // that work restores
  private volatile String playing;   // the game started here, until the menu is back from it

  static synchronized Cloud of(Context c) {
    if (only == null) only = new Cloud(c.getApplicationContext());
    return only;
  }

  private Cloud(Context c) {
    app = c;
    kept = c.getSharedPreferences("dropbox", Context.MODE_PRIVATE);
    String k = "";
    try (InputStream in = c.getAssets().open("dropbox.txt")) { // (build.sh writes it)
      byte[] b = new byte[64];
      k = new String(b, 0, Math.max(0, in.read(b)), StandardCharsets.UTF_8).trim();
    } catch (IOException e) {
      // a build without it: no cloud save
    }
    key = k;
    box = new Dropbox(key, this);
    File work = new File(c.getCacheDir(), "cloud");
    SaveFiles.erase(work); // of a time the app was closed half way
    work.mkdirs();
    sync = new CloudSync(box, work, name -> name.equals(playing) || name.equals(MenuActivity.runningNow(app)));
  }

  void listen(Runnable r) { listener = r; }

  private void changed() {
    screen.post(() -> { if (listener != null) listener.run(); });
  }

  boolean available() { return !key.isEmpty(); }
  boolean connected() { return refresh() != null; }
  synchronized boolean connecting() { return connecting; }

  synchronized Word word() {
    Word w = word;
    word = null;
    return w;
  }

  private synchronized void tell(String title, String text, boolean restore) { word = new Word(title, text, restore); }

  // ---- the account ----

  String name() { return kept.getString("name", ""); }
  String email() { return kept.getString("email", ""); }
  long used() { return kept.getLong("used", 0); }
  long allocated() { return kept.getLong("allocated", 0); }

  @Override public String refresh() { return kept.getString("refresh", null); }
  @Override public String access() { return kept.getString("access", null); }
  @Override public long expires() { return kept.getLong("expires", 0); }
  @Override public void keep(String access, long expires) { kept.edit().putString("access", access).putLong("expires", expires).apply(); }

  private String redirect() { return "db-" + key + "://2/token"; }

  /** The page where the player lets the app in, for a browser. What checks its answer is on disk: Android may close the app meanwhile. */
  Intent signIn() {
    String verifier = Dropbox.verifier(), state = Dropbox.verifier();
    kept.edit().putString("verifier", verifier).putString("state", state).putLong("since", System.currentTimeMillis()).commit();
    return new Intent(Intent.ACTION_VIEW, Uri.parse(Dropbox.authorizeUrl(key, Dropbox.challenge(verifier), state, redirect())));
  }

  /** The browser's answer. False: not to a sign-in begun here, and nothing changes. */
  boolean returned(String uri) {
    Dropbox.Return r = Dropbox.returned(uri, kept.getString("state", null), kept.getLong("since", 0), System.currentTimeMillis());
    if (r == null) return false;
    String verifier = kept.getString("verifier", "");
    kept.edit().remove("verifier").remove("state").remove("since").commit(); // good for one answer
    synchronized (this) {
      connecting = r.code != null;
    }
    if (r.code == null && !r.problem.isEmpty()) tell("Cloud save", r.problem, false);
    changed();
    if (r.code != null) queue.execute(() -> connect(r.code, verifier));
    return true;
  }

  private void connect(String code, String verifier) {
    String failed = null, before = email();
    try {
      String refresh = box.exchange(code, verifier, redirect());
      kept.edit().putString("refresh", refresh).remove("name").remove("email").commit();
      account();
    } catch (Dropbox.Disconnected e) {
      failed = "Dropbox did not accept the sign-in. Try again.";
    } catch (IOException e) {
      // connected all the same when only the account's name did not come: asked again on its page
      if (!connected() || !before.isEmpty() && email().equals(before)) failed = "Dropbox did not answer. Check the internet connection and try again.";
    }
    boolean in = failed == null;
    if (in && !(email().equals(before) && !before.isEmpty())) forgetGames(); // another account's files say nothing of this one's
    synchronized (this) {
      connecting = false;
      if (in) trouble = Trouble.NONE;
    }
    if (in) all(Game.all(app), true, true);
    else tell("Cloud save", failed, false);
    changed();
  }

  private void account() throws IOException {
    String whose = refresh();
    Dropbox.Account a = box.account();
    if (whose == null || !whose.equals(refresh())) return; // left meanwhile
    kept.edit().putString("name", a.name).putString("email", a.email).putLong("used", a.used).putLong("allocated", a.allocated).apply();
  }

  /** The account and the cloud's files as they are now; what was not sent yet goes too. */
  void look() {
    if (!connected()) return;
    queue.execute(() -> {
      try {
        account();
        changed();
      } catch (IOException e) {
        // what was known stays
      }
      all(Game.all(app), false, false);
    });
  }

  /** At once here; Dropbox is told after. */
  void disconnect() {
    String refresh = refresh(), access = access();
    long expires = expires();
    kept.edit().clear().commit();
    changed();
    queue.execute(() -> {
      forgetGames(); // after the work that was under way
      if (refresh == null) return;
      try {
        box.with(new Leaving(refresh, access, expires)).revoke();
      } catch (Dropbox.Disconnected e) {
        // ended there already
      } catch (IOException e) {
        tell("Cloud save", "This phone is disconnected, but Dropbox did not answer. To end the access there too, remove Trinuki from the connected apps in your Dropbox settings.", false);
      }
      changed();
    });
  }

  private void forgetGames() {
    for (Game j : Game.all(app)) new File(j.folder, CloudState.FILE).delete();
    synchronized (this) {
      now.clear();
      files = new ArrayList<>();
      trouble = Trouble.NONE;
    }
  }

  // ---- the games ----

  synchronized Trouble trouble() { return trouble; }
  synchronized boolean working() { return total > 0; }
  synchronized boolean getting() { return getting; }
  synchronized int total() { return total; }
  synchronized int done() { return done; }
  synchronized List<Dropbox.Remote> files() { return new ArrayList<>(files); }

  /** Something waits for the player. */
  synchronized boolean attention() { return trouble != Trouble.NONE || now.containsValue(Status.CONFLICT) || now.containsValue(Status.TOO_LARGE); }

  /** For the home page. */
  String summary() {
    if (!connected()) return "Your saves are only on this phone";
    return working() ? getting() ? "Restoring" : "Backing up" : attention() ? "Needs your attention" : "Your saves are in the cloud";
  }

  Dropbox.Remote file(Game j) { return CloudSync.find(files(), j.rom.title, j.name); }

  Status status(Game j) {
    synchronized (this) {
      Status s = now.get(j.name);
      if (s != null) return s;
    }
    CloudState s = CloudState.read(j.folder);
    if (s.rev != null && !s.pending) return Status.SAVED;
    return SaveFiles.cloudFiles(j.saves()).isEmpty() ? Status.NONE : Status.WAITING;
  }

  private void mark(String game, Status s) {
    synchronized (this) {
      if (s == null) now.remove(game);
      else now.put(game, s);
    }
    changed();
  }

  /** The game is about to start: its saves are left alone until the menu is back. */
  void starts(Game j, boolean played) {
    playing = j.name;
    if (played) touched(j);
  }

  /** Its saves may be others than the ones sent. */
  void touched(Game j) {
    if (!connected()) return;
    try {
      sync.played(j.folder, j.name);
    } catch (IOException e) {
      // its page still compares everything
    }
  }

  /** No game is on: what was played goes up. */
  void back() {
    playing = null;
    if (!connected() || trouble() == Trouble.AGAIN) return;
    queue.execute(() -> {
      List<Game> some = new ArrayList<>();
      for (Game j : Game.all(app)) {
        CloudState s = CloudState.read(j.folder);
        if (s.pending || s.rev == null && !SaveFiles.cloudFiles(j.saves()).isEmpty()) some.add(j);
      }
      if (!some.isEmpty()) all(some, true, false);
    });
  }

  void backUpAll() {
    List<Game> games = Game.all(app);
    queue.execute(() -> all(games, true, false));
  }

  void backUp(Game j) {
    mark(j.name, Status.QUEUED);
    queue.execute(() -> all(Collections.singletonList(j), true, false));
  }

  private interface Act { Status on(Game j) throws IOException; }

  // Everything newer here sent, and what is newer there found out. shown: with its progress. first: right after a sign-in
  private void all(List<Game> games, boolean shown, boolean first) {
    each(games, shown, false, j -> {
      switch (sync.sync(j.folder, j.name, j.rom.title, files())) {
        case NOTHING: return Status.NONE;
        case NEWER: return Status.NEWER;
        case ONLY_CLOUD: return Status.ONLY_CLOUD;
        case CONFLICT: return Status.CONFLICT;
        default: return null;
      }
    });
    if (!first || trouble() != Trouble.NONE || !connected()) return;
    int saved = 0, there = 0, both = 0;
    for (Game j : games) {
      Status s = status(j);
      if (s == Status.SAVED) ++saved;
      if (s == Status.NEWER || s == Status.ONLY_CLOUD) ++there;
      if (s == Status.CONFLICT) ++both;
    }
    String ask = both == 0 ? "" : " " + count(both) + " different saves here and in the cloud: tap to choose which to keep.";
    if (there > 0) tell("Saves found in your Dropbox", count(there) + " saves there to continue from where you stopped." + ask, true);
    else if (both > 0) tell("Almost done", ask.trim(), false);
    else tell("All set", (saved == 0 ? "There are no saves to send yet." : "The saves of " + (saved == 1 ? "1 game" : saved + " games") + " are in your Dropbox.")
        + " From now on, they are backed up each time you leave a game.", false);
    changed();
  }

  private static String count(int games) { return games == 1 ? "1 game has" : games + " games have"; }

  /** Every game whose saves are newer, or only, in the cloud. */
  void restoreAll() {
    List<Game> some = new ArrayList<>();
    for (Game j : Game.all(app)) if (status(j) == Status.NEWER || status(j) == Status.ONLY_CLOUD) some.add(j);
    restore(some);
  }

  void restore(List<Game> games) {
    for (Game j : games) mark(j.name, Status.QUEUED);
    queue.execute(() -> {
      int n = each(games, true, true, j -> {
        sync.restore(j.folder, j.name, j.rom.title, files());
        return null;
      });
      if (n > 0) tell("Saves restored", (games.size() == 1 ? games.get(0).rom.title + " continues" : n + " games continue")
          + " from the saves in the cloud. The ones that were here are in the backups of the game's Saves page.", false);
      changed();
    });
  }

  /** The saves a game starts with: the newest, or the ones the player chose. */
  enum Which { NEWEST, PHONE, CLOUD }

  /** A game waiting for its saves. All but over() on the screen's thread. */
  interface Start {
    /** No longer waited for: nothing more is begun. */
    boolean over();
    void getting();
    /** Both sides changed: a choice first. there: the cloud's. */
    void choose(Dropbox.Remote there);
    /** To be started. problem: why the saves are the ones already here; null: as they should be, or no answer. */
    void go(String problem);
  }

  /** One of choose and go is called once, unless it is over. */
  void beforeStart(Game j, Which which, Start s) {
    if (!connected() || trouble() == Trouble.AGAIN) {
      s.go(which == Which.NEWEST ? null : "Connect your Dropbox again.");
      return;
    }
    queue.execute(() -> {
      if (s.over()) return;
      String problem = null;
      boolean getting = which != Which.NEWEST;
      try {
        list();
        if (which == Which.PHONE) sync.keepPhone(j.folder, j.name, j.rom.title, files());
        else {
          if (which == Which.NEWEST) {
            CloudSync.Before b = sync.before(j.folder, j.name, j.rom.title, files());
            if (b == CloudSync.Before.ASK) {
              mark(j.name, Status.CONFLICT);
              screen.post(() -> s.choose(file(j)));
              return;
            }
            getting = b == CloudSync.Before.GET;
            if (getting) screen.post(s::getting);
          }
          if (s.over()) return;
          if (getting) sync.restore(j.folder, j.name, j.rom.title, files());
        }
        mark(j.name, null);
      } catch (IOException | RuntimeException e) {
        if (getting) problem = offline(e) ? "Dropbox did not answer." : String.valueOf(e.getMessage());
      }
      String why = problem;
      screen.post(() -> s.go(why));
    });
  }

  void keepPhone(Game j) {
    mark(j.name, Status.QUEUED);
    queue.execute(() -> each(Collections.singletonList(j), true, false, g -> {
      sync.keepPhone(g.folder, g.name, g.rom.title, files());
      return null;
    }));
  }

  // The same for each game, one at a time; what fails in one does not stop the others, unless nothing else could go.
  // Returns how many went well.
  private int each(List<Game> games, boolean shown, boolean get, Act act) {
    synchronized (this) {
      total = shown ? games.size() : 0;
      done = 0;
      getting = get;
      if (shown) for (Game j : games) now.put(j.name, Status.QUEUED);
    }
    changed();
    Trouble found = Trouble.NONE;
    String why = null;
    int well = 0;
    try {
      list();
      for (Game j : games) {
        if (!connected()) break;
        if (shown) mark(j.name, get ? Status.GETTING : Status.SENDING);
        Status s = null;
        try {
          try {
            s = act.on(j);
          } catch (Dropbox.Conflict e) { // another phone was faster: once more, with what it sent
            list();
            s = act.on(j);
          }
          ++well;
        } catch (CloudSync.Open e) {
          // sent after it
        } catch (Dropbox.TooLarge e) {
          s = Status.TOO_LARGE;
        } catch (Dropbox.Full e) {
          found = Trouble.FULL;
        } catch (Dropbox.Disconnected e) {
          throw e;
        } catch (IOException | RuntimeException e) {
          if (offline(e)) throw e;
          if (found == Trouble.NONE) found = Trouble.FAILED;
          why = j.rom.title + ": " + e.getMessage();
        }
        mark(j.name, s);
        synchronized (this) {
          ++done;
        }
      }
      list(); // with the dates of what was sent
    } catch (Dropbox.Disconnected e) {
      found = Trouble.AGAIN;
    } catch (IOException e) {
      found = Trouble.OFFLINE;
    } finally { // whatever happened, the page does not stay on "Backing up"
      synchronized (this) {
        total = 0;
        now.values().removeIf(s -> s == Status.QUEUED || s == Status.SENDING || s == Status.GETTING);
        trouble = connected() ? found : Trouble.NONE;
      }
    }
    if (shown && why != null) tell(get ? "The saves were not restored" : "Not everything was sent", why, false);
    changed();
    return well;
  }

  private void list() throws IOException {
    List<Dropbox.Remote> all = box.list();
    synchronized (this) {
      files = all;
    }
  }

  private static boolean offline(Exception e) {
    return e instanceof java.net.SocketException || e instanceof java.net.UnknownHostException || e instanceof java.io.InterruptedIOException || e instanceof javax.net.ssl.SSLException;
  }

  // an account's tokens after the app forgot them, for its last call
  private static final class Leaving implements Dropbox.Tokens {
    private final String refresh;
    private String access;
    private long expires;

    Leaving(String refresh, String access, long expires) {
      this.refresh = refresh;
      keep(access, expires);
    }

    @Override public String refresh() { return refresh; }
    @Override public String access() { return access; }
    @Override public long expires() { return expires; }
    @Override public void keep(String access, long expires) {
      this.access = access;
      this.expires = expires;
    }
  }
}
