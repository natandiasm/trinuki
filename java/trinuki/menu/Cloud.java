package trinuki.menu;

import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;

import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

// Cloud save: the player's account, and what is done with it away from the screen's thread, one thing at a time. The
// tokens stay in the app's private preferences: never in the files a phone's other apps or a report see.
final class Cloud implements Dropbox.Tokens {
  private static Cloud only;

  private final SharedPreferences kept;
  private final String key;
  private final Dropbox box;
  private final ExecutorService queue = Executors.newSingleThreadExecutor(r -> new Thread(r, "cloud"));
  private final Handler screen = new Handler(Looper.getMainLooper());
  private Runnable listener;         // the menu on the screen
  private boolean connecting;
  private String problem;            // of the last sign-in or sign-out, until told

  static synchronized Cloud of(Context c) {
    if (only == null) only = new Cloud(c.getApplicationContext());
    return only;
  }

  private Cloud(Context c) {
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
  }

  void listen(Runnable r) { listener = r; }

  private void changed() {
    screen.post(() -> { if (listener != null) listener.run(); });
  }

  boolean available() { return !key.isEmpty(); }
  boolean connected() { return refresh() != null; }
  synchronized boolean connecting() { return connecting; }

  /** What went wrong, once; null: nothing. */
  synchronized String problem() {
    String p = problem;
    problem = null;
    return p;
  }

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
      problem = r.code != null || r.problem.isEmpty() ? null : r.problem;
      connecting = r.code != null;
    }
    changed();
    if (r.code != null) queue.execute(() -> connect(r.code, verifier));
    return true;
  }

  private void connect(String code, String verifier) {
    String failed = null;
    try {
      kept.edit().putString("refresh", box.exchange(code, verifier, redirect())).commit();
      account();
    } catch (Dropbox.Disconnected e) {
      failed = "Dropbox did not accept the sign-in. Try again.";
    } catch (IOException e) {
      // connected all the same when only the account's name did not come: asked again on its page
      if (!connected()) failed = "Dropbox did not answer. Check the internet connection and try again.";
    }
    synchronized (this) {
      connecting = false;
      problem = failed;
    }
    changed();
  }

  private void account() throws IOException {
    String whose = refresh();
    Dropbox.Account a = box.account();
    if (whose == null || !whose.equals(refresh())) return; // left meanwhile
    kept.edit().putString("name", a.name).putString("email", a.email).putLong("used", a.used).putLong("allocated", a.allocated).apply();
  }

  /** The account's name and space, as they are now. */
  void lookUp() {
    if (!connected()) return;
    queue.execute(() -> {
      try {
        account();
        changed();
      } catch (IOException e) {
        // what was known stays
      }
    });
  }

  /** At once here; Dropbox is told after. */
  void disconnect() {
    String refresh = refresh(), access = access();
    long expires = expires();
    kept.edit().clear().commit();
    changed();
    if (refresh == null) return;
    queue.execute(() -> {
      try {
        box.with(new Leaving(refresh, access, expires)).revoke();
      } catch (Dropbox.Disconnected e) {
        // ended there already
      } catch (IOException e) {
        synchronized (this) {
          problem = "This phone is disconnected, but Dropbox did not answer. To end the access there too, remove Trinuki from the connected apps in your Dropbox settings.";
        }
        changed();
      }
    });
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
