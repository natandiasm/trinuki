package trinuki.menu;

import android.Manifest;
import android.app.Activity;
import android.app.ActivityManager;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Canvas;
import android.graphics.RectF;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.ParcelFileDescriptor;
import android.os.PowerManager;
import android.provider.OpenableColumns;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import fr.portnatif.ctrnative.Maj;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.text.Normalizer;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// The app's first screen, in place of the engine's own menu (whose "Add" copies nothing on Android). It writes
// menu.txt, which the engine reads to run a game at once (src/host/android.cpp), and runs it in a process of its own.
// The engine, at the game's end, starts the app again: this menu, on that game's page.
public final class MenuActivity extends Activity {
  static final String GAME = "trinuki.menu.GAME"; // extra: the page of that game
  static final String CLOUD = "trinuki.menu.CLOUD"; // extra: the Cloud save page, after a sign-in
  private static final int OPEN_ROM = 1, WRITE_ZIP = 2, OPEN_ZIP = 3, WRITE_REPORT = 4, OPEN_KEYS = 5;
  private static final int LEARN_IN_A_ROW = 12; // stops learnt in a row before the player is asked
  private static final long THANKS_AFTER = 60 * 60 * 3; // frames: about three minutes played before the thanks
  private static final String RUNNING = "running.txt";
  private final Handler handler = new Handler();
  private MenuView view;
  private String pending; // the game whose zip is being picked
  private Uri rom; // the file being added: tried again once its keys are here
  private boolean visible;

  @Override protected void onCreate(Bundle saved) {
    super.onCreate(saved);
    Settings.displayRate(getWindowManager().getDefaultDisplay());
    view = new MenuView(this);
    setContentView(view);
    getWindow().getAttributes().layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
    fullScreen();
    view.open(new HomePage(view));
    if (Game.base(this) == null) {
      Dialog.notice(view, "Storage not available", "This device's storage did not answer. Close the app and open it again.");
      return;
    }
    new Thread(() -> Maj.chercher(this, version())).start(); // the console's system data, put where the games look for it
    if (saved != null) {
      pending = saved.getString("pending");
      rom = saved.getParcelable("rom");
    }
    else openRequested(getIntent());
    if (Work.busy() && !Work.current().quiet && !(view.page() instanceof GamePage)) view.open(new PreparationPage(view));
  }

  @Override protected void onSaveInstanceState(Bundle b) {
    super.onSaveInstanceState(b);
    b.putString("pending", pending);
    b.putParcelable("rom", rom);
  }

  @Override protected void onNewIntent(Intent i) {
    super.onNewIntent(i);
    setIntent(i);
    openRequested(i);
  }

  // a shortcut's game: only the name of a game that is there
  private void openRequested(Intent i) {
    if (i != null && i.hasExtra(CLOUD)) {
      i.removeExtra(CLOUD);
      view.replace(new CloudPage(view));
      return;
    }
    String name = i == null ? null : i.getStringExtra(GAME);
    if (name == null) return;
    i.removeExtra(GAME);
    if (game(name) != null) {
      keep("last", name);
      view.replace(new GamePage(view, name));
    } else {
      view.replace();
      Dialog.notice(view, "This game is no longer here", "It was removed from the app. To play it again, add its ROM again: the shortcut will work again.");
    }
  }

  @Override protected void onResume() {
    super.onResume();
    visible = true;
    view.requestFocus();
    Work.listen(this::moved);
    Cloud.of(this).listen(this::cloudMoved);
    clock();
    backFromGame();
    moved();
    cloudMoved();
  }

  @Override protected void onPause() {
    super.onPause();
    if (start != null) start.end(); // no game opens over another app
    visible = false;
    Work.listen(null);
    Cloud.of(this).listen(null);
    handler.removeCallbacksAndMessages(null);
  }

  @Override public void onWindowFocusChanged(boolean has) {
    super.onWindowFocusChanged(has);
    if (has) fullScreen();
  }

  private void fullScreen() {
    if (Build.VERSION.SDK_INT >= 30) {
      getWindow().setDecorFitsSystemWindows(false);
      WindowInsetsController c = getWindow().getInsetsController();
      if (c == null) return;
      c.hide(WindowInsets.Type.systemBars());
      c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
    } else {
      getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
          | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
    }
  }

  private void clock() { // the status bar's: time, battery, free space
    File base = Game.base(this);
    view.freeSpace = base == null ? "" : SaveFiles.sizeText(base.getUsableSpace()) + " free";
    view.invalidate();
    handler.postDelayed(this::clock, 10_000);
  }

  // ---- small services to the pages ----

  /** A page in the browser. */
  void web(String url) {
    try {
      startActivity(new Intent(Intent.ACTION_VIEW, android.net.Uri.parse(url)));
    } catch (android.content.ActivityNotFoundException e) {
      Dialog.notice(view, "No browser", "This device has no app to open links. The address is " + url);
    }
  }

  // ---- cloud save ----

  void signIn() {
    Intent i = Cloud.of(this).signIn();
    // a browser itself, not an app that takes this site's links; where there is none of the kind, whatever opens it
    Intent browser = new Intent(i);
    browser.setSelector(new Intent(Intent.ACTION_VIEW, Uri.fromParts("https", "", null)).addCategory(Intent.CATEGORY_BROWSABLE));
    for (Intent one : new Intent[] {browser, i}) {
      try {
        startActivity(one);
        return;
      } catch (ActivityNotFoundException e) {
        // the next one
      }
    }
    Dialog.notice(view, "No browser", "Dropbox's sign-in page opens in a browser, and this device has none.");
  }

  private void cloudMoved() {
    if (!visible) return;
    if (view.page() instanceof CloudPage || view.page() instanceof GamePage) view.page().moved();
    if (start != null) return; // what there is to tell waits
    Cloud.Word w = Cloud.of(this).word();
    if (w != null && w.restore) view.ask(new Dialog(view, w.title, w.text).button("Not now", Art.GREY, null).button("Restore all", 0xFF0B7F59, Cloud.of(this)::restoreAll));
    else if (w != null) Dialog.notice(view, w.title, w.text);
    view.invalidate();
  }

  private SharedPreferences notes() { return getSharedPreferences("menu", MODE_PRIVATE); }
  String remember(String key, String fallback) { return notes().getString(key, fallback); }
  void keep(String key, String value) { notes().edit().putString(key, value).apply(); }

  /** Whether the APK has our graphics engine: build.sh puts its license beside it. */
  boolean ponpoko() {
    try {
      return java.util.Arrays.asList(getAssets().list("licenses")).contains("ponpoko.txt");
    } catch (java.io.IOException e) {
      return false;
    }
  }

  String version() {
    try {
      return getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
    } catch (PackageManager.NameNotFoundException e) {
      return "?";
    }
  }

  private Game game(String name) {
    if (!Game.validName(name)) return null;
    for (Game j : Game.all(this)) if (j.name.equals(name)) return j;
    return null;
  }

  // ---- a ROM added ----

  void chooseRom() {
    if (instead(this::chooseRom)) return;
    if (Work.busy()) {
      view.open(new PreparationPage(view));
      Dialog.notice(view, "One at a time", "Wait for this to finish before adding another game.");
      return;
    }
    rom = null;
    // no filter: .3ds and the others have no type Android knows
    request(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), OPEN_ROM);
  }

  private void request(Intent i, int requestCode) {
    try {
      startActivityForResult(i, requestCode);
    } catch (ActivityNotFoundException e) {
      Dialog.notice(view, "No file picker", "This device does not have Android's Files app, or it is disabled.");
    }
  }

  @Override protected void onActivityResult(int requestCode, int result, Intent data) {
    super.onActivityResult(requestCode, result, data);
    Uri uri = result == RESULT_OK && data != null ? data.getData() : null;
    if (uri == null) return;
    if (requestCode == OPEN_ROM) {
      importRom(uri);
      return;
    }
    if (requestCode == OPEN_KEYS) {
      addKeys(uri);
      return;
    }
    Game j = game(pending);
    pending = null;
    if (j == null) return;
    if (requestCode == WRITE_ZIP)
      withSaves(j, () -> {
        try (OutputStream out = getContentResolver().openOutputStream(uri, "wt")) {
          if (out == null) throw new IOException("Android did not let us write there.");
          SaveFiles.exportZip(j, out);
        }
        return "The saves were exported.";
      }, false);
    else if (requestCode == WRITE_REPORT)
      new Thread(() -> {
        String title = "Report saved", text = "Attach that zip when you report the problem. It has logs and details of this phone, not your ROM or saves.";
        try (OutputStream out = getContentResolver().openOutputStream(uri, "wt")) {
          if (out == null) throw new IOException("Android did not let us write there.");
          Report.write(this, j, version() + (ponpoko() ? ", Ponpoko" : ", the official engine"), out);
        } catch (IOException | RuntimeException e) {
          title = "The report was not saved";
          text = String.valueOf(e.getMessage());
        }
        String t = title, u = text;
        runOnUiThread(() -> Dialog.notice(view, t, u));
      }).start();
    else if (requestCode == OPEN_ZIP) importZip(j, () -> getContentResolver().openInputStream(uri));
  }

  private void importRom(Uri uri) {
    if (instead(() -> importRom(uri))) return;
    if (Work.busy()) return;
    new Thread(() -> { // a cloud's file may take its time to open
      ParcelFileDescriptor f = null;
      try {
        f = getContentResolver().openFileDescriptor(uri, "r");
      } catch (FileNotFoundException | RuntimeException e) {
        // said below
      }
      ParcelFileDescriptor opened = f;
      String name = nameFor(uri);
      runOnUiThread(() -> {
        if (opened == null) {
          Dialog.notice(view, "The file did not open", "Android did not let us read that file. Copy the ROM to the Downloads folder and try from there.");
          return;
        }
        askForNotifications();
        rom = uri;
        Work.importRom(this, opened, name);
        view.replace(new PreparationPage(view));
        moved();
      });
    }).start();
  }

  // ---- the console keys the player brings ----

  /** For encrypted games: a file added, or all of them forgotten. */
  void keys() {
    boolean some = !Keys.load(Work.keysFolder(this)).isEmpty();
    Dialog q = new Dialog(view, "Console keys", (some ? "Your console keys are in the app. " : "Only encrypted games need this. ")
        + "Trinuki comes with no keys. Choose aes_keys.txt, boot9.bin or seeddb.bin, from your own console. They stay on this device, inside the app.");
    if (some) q.button("Remove", Art.RED, () -> Keys.erase(Work.keysFolder(this)));
    else q.button("Cancel", Art.GREY, null);
    view.ask(q.button("Choose file", 0xFF0B7F59, () -> {
      rom = null; // nothing waits for it
      chooseKeys();
    }));
  }

  private void chooseKeys() { request(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), OPEN_KEYS); }

  private void addKeys(Uri uri) {
    new Thread(() -> {
      String title = "Done", text;
      try (InputStream in = getContentResolver().openInputStream(uri)) {
        if (in == null) throw new IOException("The file did not open.");
        text = Keys.add(in, Work.keysFolder(this));
      } catch (IOException | RuntimeException e) {
        title = "The keys were not added";
        text = e.getMessage() == null ? "The file did not open." : e.getMessage();
      }
      String t = title, u = text;
      runOnUiThread(() -> {
        if (isDestroyed()) return;
        if (t.equals("Done") && rom != null) importRom(rom); // the game that asked for them
        else Dialog.notice(view, t, u);
      });
    }).start();
  }

  private String nameFor(Uri uri) {
    try (Cursor c = getContentResolver().query(uri, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
      if (c != null && c.moveToFirst() && c.getString(0) != null) return c.getString(0);
    } catch (RuntimeException e) {
      // a provider without names
    }
    return "ROM";
  }

  private void askForNotifications() { // Android 13+: the progress in the notifications
    if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED)
      requestPermissions(new String[] {Manifest.permission.POST_NOTIFICATIONS}, 0);
  }

  // ---- the work moved on, or ended ----

  private void moved() {
    if (!visible) return;
    Work t = Work.current();
    if (t != null && t.quiet) {
      if (t.ended) Work.dismiss(); // not done: tried again after the next time it is played
      if (t.ended && view.page() instanceof PreparationPage) view.exit();
      else if (view.page() != null && !(view.page() instanceof HomePage)) view.page().moved();
      view.invalidate();
      return;
    }
    if (t != null && !t.ended) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    if (t != null && t.ended && (t.error == null || t.cancelled)) {
      Work.dismiss();
      Game j = t.game == null ? null : game(t.game);
      if (t.cancelled || j == null) {
        if (view.page() instanceof PreparationPage) view.exit();
      } else if (t.kind == Work.Kind.IMPORT) {
        Shortcuts.returned(this, j);
        keep("last", j.name);
        view.replace();
        ((HomePage) view.page()).choose(j.name);
        view.replace(new GamePage(view, j.name));
      } else if (t.after != null && seen == t) {
        run(j, t.after, t.after.contains(SHADERS_ONLY));
        return;
      } else {
        if (view.page() instanceof PreparationPage) view.replace(new GamePage(view, j.name));
        if (seen == t) { // before the player's eyes: the last step, its shaders. Otherwise the first start asks
          seen = null;
          if (j.rom.ds) ready(j, "its code is translated and compiled.");
          else compileShaders(j);
        }
      }
    }
    if (t != null && t.ended && t.keys) { // an encrypted game: its page of failure is this question
      Work.dismiss();
      if (view.page() instanceof PreparationPage) view.exit();
      view.ask(new Dialog(view, "This game is encrypted", t.error).button("Cancel", Art.GREY, null).button("Choose file", 0xFF0B7F59, this::chooseKeys));
    }
    if (t != null && !t.ended) seen = t;
    if (view.page() != null && !(view.page() instanceof HomePage)) view.page().moved();
    view.invalidate();
  }
  private Work seen; // the work seen under way since the menu came back: a game is started only before its player's eyes

  // ---- a game prepared, started, come back from ----

  void prepare(Game j) { prepare(j, null, null); }

  private void prepare(Game j, String learn, List<String> after) {
    if (instead(() -> prepare(j, learn, after))) return;
    if (Work.busy()) {
      view.open(new PreparationPage(view));
      if (!j.name.equals(Work.current().game)) Dialog.notice(view, "One at a time", "Wait for this to finish before preparing another game.");
      return;
    }
    askForNotifications();
    if (learn == null) new File(j.folder, SEEN_TO).delete(); // compiled after it, or asked at the first start
    Work.prepare(this, j, learn, after);
    view.open(new PreparationPage(view));
    moved();
  }

  /** The player's own start: with the settings as they are now. */
  void startGame(Game j) { startGame(j, true); }

  // look: for newer saves in the cloud first
  private void startGame(Game j, boolean look) {
    if (instead(() -> startGame(j, look))) return;
    if (Work.busy()) {
      Dialog.notice(view, "Wait for the preparation", "Another game is being prepared and uses almost all the memory. Start this one when it is done.");
      return;
    }
    notes().edit().remove("learned").apply();
    if (j.rom.ds) {
      String now = "rather not " + j.name, which = Game.recompiler(this, true);
      if (!look || !j.olderCode(this) || which.equals(remember(now, ""))) {
        play(j, look);
        return;
      }
      view.ask(new Dialog(view, "Prepare it again first?", "This version of the app converts more of this game's code, so the game runs faster and uses less battery. "
          + "It takes a few minutes, once. Your saves stay as they are.").button("Play now", Art.GREY, () -> {
        keep(now, which);
        play(j, true);
      }).button("Prepare first", 0xFF0B7F59, () -> prepare(j)));
      return;
    }
    ownLists(j);
    if (new File(j.folder, SEEN_TO).isFile() || !GameActivity.hasShaders(j.folder)) {
      play(j, look);
      return;
    }
    view.ask(new Dialog(view, "Compile the shaders first?", "It takes a few minutes, once, and the game then slows down less while you play. "
        + "The effects of places not visited yet are still made as you get there, and kept for the next time.").button("Play now", Art.GREY, () -> {
      seenTo(j);
      play(j, look);
    }).button("Compile first", 0xFF0B7F59, () -> compileShaders(j)));
  }

  private static final String SEEN_TO = "shaders.txt"; // in the game's folder: its shaders compiled, or the player would rather not

  private static void seenTo(Game j) {
    try {
      SaveFiles.write(new File(j.folder, SEEN_TO), "1\n");
    } catch (IOException e) {
      // asked again the next time, nothing worse
    }
  }

  // the lists of an older version, its shaders not kept: minutes to compile
  private static void ownLists(Game j) {
    File begun = new File(j.folder, "begun.txt");
    if (begun.isFile()) return;
    GameActivity.forgetShaders(j.folder);
    try {
      SaveFiles.write(begun, "1\n");
    } catch (IOException e) {
      // forgotten again the next time
    }
  }

  // A game for the New 3DS alone may fill 178 MB of the console's memory, twice what the others have, besides its code and
  // its pictures. An estimate, on the safe side: no such game was measured on a phone
  private static final long NEW_ONLY_NEEDS = 1000L << 20;

  /** All the shaders the game is known to need compiled now, however long it takes, and the menu again after. */
  void compileShaders(Game j) {
    if (instead(() -> compileShaders(j))) return;
    if (Work.busy()) {
      Dialog.notice(view, "Wait for the preparation", "Another game is being prepared and uses almost all the memory.");
      return;
    }
    ownLists(j);
    List<String> variables = Settings.of(this, j).variables();
    variables.add(SHADERS_ONLY);
    // then the game out of sight for a while, to compile the code its preparation did not find: with saves of its own,
    // and the buttons that lead on from a title pressed
    File trial = new File(j.folder, "trial"), presses = new File(trial, "presses.txt");
    SaveFiles.erase(trial);
    StringBuilder text = new StringBuilder();
    for (int at = 300, i = 0; at < 60 * 300; at += 90, ++i) text.append(at).append(' ').append(at + 6).append(i % 5 == 4 ? " START\n" : " A\n");
    try {
      if (!trial.isDirectory() && !trial.mkdirs()) throw new IOException("no folder");
      SaveFiles.write(presses, text.toString());
      Collections.addAll(variables, "CTRN_TRIAL=45", "CTRN_HEADLESS=1", "CTRN_USER_DIR=" + trial, "CTRN_INPUT_SCRIPT=" + presses);
    } catch (IOException e) {
      if (!GameActivity.hasShaders(j.folder)) return; // the shaders alone, then
    }
    run(j, variables, true);
  }

  private static final String SHADERS_ONLY = "CTRN_WARM_ONLY=1";

  // after "Compile shaders"
  private void compiled(Game j) {
    String log = String.valueOf(SaveFiles.tail(new File(Game.base(this), "host.log"), 1 << 20));
    SaveFiles.erase(new File(j.folder, "trial"));
    if (log.contains("GPU pipelines made ahead and kept")) {
      seenTo(j);
      ready(j, "its code and the shaders known so far.");
    } else Toast.makeText(this, "Stopped. The shaders already compiled are kept", Toast.LENGTH_LONG).show();
  }

  private void ready(Game j, String what) {
    view.ask(new Dialog(view, "Ready to play", j.rom.title + " is prepared: " + what).button("Later", Art.GREY, null).button("Play", 0xFF0B7F59, () -> startGame(j)));
  }

  private void play(Game j, boolean look) {
    ActivityManager.MemoryInfo m = new ActivityManager.MemoryInfo();
    getSystemService(ActivityManager.class).getMemoryInfo(m);
    Runnable go = () -> {
      if (look && Cloud.of(this).connected()) newest(j, Cloud.Which.NEWEST);
      else run(j);
    };
    if (!j.rom.newOnly || m.availMem >= NEW_ONLY_NEEDS) go.run();
    else view.ask(new Dialog(view, "Little memory left", "This game was made for the New Nintendo 3DS and needs more memory than the others. This phone has "
        + SaveFiles.sizeText(m.availMem) + " free now, so Android may close the game. Close the other apps before you play.")
        .button("Cancel", Art.GREY, null).button("Play anyway", 0xFF0B7F59, go));
  }

  private static final int LONGEST_LOOK = 4000; // ms; then the game starts as it is
  private Waiting start; // the game about to start; null: none

  private void newest(Game j, Cloud.Which which) {
    if (start != null) return;
    start = new Waiting(j, which);
    if (which == Cloud.Which.NEWEST) {
      start.show("Checking your saves…", "Play now");
      handler.postDelayed(start.late, LONGEST_LOOK);
    } else if (which == Cloud.Which.PHONE) start.show("Keeping this phone’s saves…", "Play now");
    else start.show("Getting the saves you chose…", "Play without them");
    Cloud.of(this).beforeStart(j, which, start);
  }

  // A game about to start, and the panel the player sees meanwhile
  private final class Waiting implements Cloud.Start {
    private final Game j;
    private final Cloud.Which which;
    private final Runnable late = () -> go(null);
    private Dialog panel;
    private volatile boolean over;

    Waiting(Game j, Cloud.Which which) {
      this.j = j;
      this.which = which;
    }

    void show(String title, String without) {
      panel = new Dialog(view, title, j.rom.title) {
        @Override void back() { end(); } // the game does not start
        @Override void beside() {} // (the start button touched twice)
        @Override void decorate(Canvas c) { d.bar(c, new RectF(box.centerX() - 200, box.top + 44, box.centerX() + 200, box.top + 68), -1, t.stripe()); }
      };
      panel.lead = 62;
      view.ask(panel.button(without, Art.INK, this::begin));
    }

    void end() {
      over = true;
      handler.removeCallbacks(late);
      if (start == this) start = null;
      if (view.dialog == panel) view.closeDialog();
    }

    private void begin() {
      end();
      run(j);
    }

    // another page or question took the panel's place: the player went elsewhere
    private boolean left() {
      if (!over && view.dialog != panel) end();
      return over;
    }

    @Override public boolean over() { return over; }

    @Override public void getting() {
      if (left()) return;
      handler.removeCallbacks(late);
      show("Getting your latest saves…", "Play without them");
    }

    @Override public void choose(Dropbox.Remote there) {
      if (left()) return;
      end();
      CloudPage.choose(view, j, there, "Cancel", () -> newest(j, Cloud.Which.PHONE), () -> newest(j, Cloud.Which.CLOUD));
    }

    @Override public void go(String problem) {
      if (left()) return;
      if (problem != null && which == Cloud.Which.CLOUD) { // not with others than the ones chosen
        end();
        Dialog.notice(view, "The saves did not come", problem + " The game was not started, and the saves on this phone are as they were.");
        return;
      }
      if (problem != null) Toast.makeText(MenuActivity.this, "Cloud save: " + problem, Toast.LENGTH_LONG).show();
      begin();
    }
  }

  private int ending; // times waited for that
  private Runnable waiting;
  private static final String SHADERS = "shaders"; // in the marker: the engine compiles them, no game runs

  private void run(Game j) { run(j, j.rom.ds ? new ArrayList<>() : Settings.of(this, j).variables(), false); } // (the variables: for the 3DS engine)

  private void run(Game j, List<String> variables, boolean shaders) {
    // The last game's process still on its way out would take this one, and end with it half started
    if (waiting != null) handler.removeCallbacks(waiting); // (the button pressed again)
    waiting = null;
    Cloud.of(this).starts(j, !shaders);
    boolean moved = CloudSync.SAVES.isLocked(); // its saves may be on their way in or out: a moment
    if (moved || gameProcess(this) && ending < 40) {
      if (!moved) ++ending;
      waiting = () -> run(j, variables, shaders);
      handler.postDelayed(waiting, 200);
      return;
    }
    ending = 0;
    File base = Game.base(this);
    try {
      if (!j.saves().isDirectory() && !j.saves().mkdirs()) throw new IOException("the saves folder was not created");
      // these two would send the engine elsewhere: its own menu, a test's game
      new File(base, "apprendre.txt").delete();
      new File(base, "jeu.txt").delete();
      SaveFiles.write(new File(base, "menu.txt"), j.name + "\n" + String.join("\n", variables) + "\n");
      SaveFiles.write(new File(getFilesDir(), RUNNING), j.name + (shaders ? "\n" + SHADERS + "\n" : "\n"));
    } catch (IOException e) {
      Cloud.of(this).back();
      Dialog.notice(view, "The game did not start", "Could not write to storage: " + e.getMessage());
      return;
    }
    keep("last", j.name);
    Intent i = new Intent().setClassName(this, j.rom.ds ? "trinuki.menu.DsActivity" : "trinuki.menu.GameActivity");
    i.putExtra("game", j.name);
    i.putExtra("shaders", shaders);
    i.putExtra("newOnly", j.rom.newOnly);
    i.putExtra("turn", Settings.of(this, j).value("turn").equals("on"));
    startActivity(i);
  }

  /** The game on now, from its marker, while its process lives; null: none. */
  static String runningNow(Context a) {
    String note = SaveFiles.text(new File(a.getFilesDir(), RUNNING));
    if (note == null) return null;
    return gameProcess(a) ? note.split("\n")[0] : null;
  }

  private static boolean gameProcess(Context a) {
    List<ActivityManager.RunningAppProcessInfo> live = a.getSystemService(ActivityManager.class).getRunningAppProcesses();
    if (live != null) for (ActivityManager.RunningAppProcessInfo p : live) if (p.processName.endsWith(":game")) return true;
    return false;
  }

  static void ended(Activity a) { // the player left the game: no other word needed
    try {
      File f = new File(a.getFilesDir(), RUNNING);
      String note = SaveFiles.text(f);
      if (note != null) SaveFiles.write(f, note.split("\n")[0] + "\nexited\n");
    } catch (IOException e) {
      // the menu will say the game closed
    }
  }

  private void backFromGame() {
    File note = new File(getFilesDir(), RUNNING), lesson = new File(Game.base(this), "apprendre.txt");
    if (!note.isFile() && !lesson.isFile()) {
      Cloud.of(this).back();
      return;
    }
    if (runningNow(this) != null) { // its process is on its way out
      handler.postDelayed(this::backFromGame, 300);
      return;
    }
    String[] said = String.valueOf(SaveFiles.text(note)).split("\n");
    note.delete();
    Cloud.of(this).back(); // (a game started again just below holds its own saves back)
    File again = new File(Game.base(this), GameActivity.AGAIN);
    if (again.isFile()) {
      Game j = game(String.valueOf(SaveFiles.text(again)).trim());
      again.delete();
      if (j != null) {
        startGame(j, false); // the engine's own wish, in the middle of a game
        return;
      }
    }
    if (lesson.isFile()) {
      String[] l = String.valueOf(SaveFiles.text(lesson)).split("\n");
      lesson.delete();
      Game j = game(l[0].trim());
      if (j != null && l.length > 1) {
        learn(j, l[1].trim(), new ArrayList<>(Arrays.asList(l).subList(2, l.length)));
        return;
      }
    }
    Game j = game(said[0]);
    if (j == null) return;
    if (!(view.page() instanceof GamePage && ((GamePage) view.page()).name().equals(j.name))) view.replace(new GamePage(view, j.name));
    else view.page().moved();
    if (said.length > 1 && said[1].equals(SHADERS)) compiled(j);
    if (said.length > 1) {
      learnQuietly(j);
      return;
    }
    // host.log's last word: why it stopped
    Matcher m = Pattern.compile("\\[host\\] stopped after (\\d+) frames: (.*)").matcher(SaveFiles.tail(new File(Game.base(this), "host.log"), 16384));
    String reason = null;
    while (m.find()) reason = m.group(2);
    // or it did not start: no GPU driver it can use, no window
    String[] lines = String.valueOf(SaveFiles.tail(new File(Game.base(this), "host.log"), 4096)).trim().split("\n");
    Matcher unable = Pattern.compile("(?:picanative|window): (.+)").matcher(lines[lines.length - 1].trim());
    // after the first real session that ended well, once: well played, and how to help if one wants to
    if (reason != null && (reason.equals("the game exited") || reason.equals("the window was closed")) && !notes().getBoolean("thanked", false)) {
      Matcher n = Pattern.compile("\\[host\\] stopped after (\\d+) frames").matcher(SaveFiles.tail(new File(Game.base(this), "host.log"), 16384));
      long frames = 0;
      while (n.find()) frames = Long.parseLong(n.group(1));
      if (frames >= THANKS_AFTER) {
        notes().edit().putBoolean("thanked", true).apply();
        view.ask(new Thanks(view, true));
        return;
      }
    }
    if (reason == null && unable.matches()) stopped(j, "The game could not start", (j.rom.ds ? "The engine said: “" : "The graphics engine said: “") + unable.group(1) + "”.");
    else if (reason == null) stopped(j, "The game closed suddenly", "The engine stopped without saying why. A report helps to find out.");
    else if (!reason.equals("the game exited") && !reason.equals("the window was closed"))
      stopped(j, "The game stopped", "The engine said: “" + reason + "”. A report helps to find out why.");
  }

  // what the player asks for comes before the app's own work, which is stopped first: what it compiled so far is kept
  private boolean instead(Runnable asked) {
    if (!Work.busy() || !Work.current().quiet) return false;
    Work.current().stopWork();
    handler.postDelayed(asked, 100);
    return true;
  }

  /** The code a DS game ran for the first time converted too, for the next time: until then it runs slowly. */
  private void learnQuietly(Game j) {
    if (!j.newCode() || Work.busy() || getSystemService(PowerManager.class).isPowerSaveMode()) return;
    Work.prepare(this, j, null, null).quiet = true;
    if (view.page() != null) view.page().moved();
  }

  private void stopped(Game j, String title, String text) {
    view.ask(new Dialog(view, title, text).button("Close", Art.GREY, null).button("Save report", 0xFF0B7F59, () -> saveReport(j)));
  }

  void saveReport(Game j) {
    pending = j.name;
    request(new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("application/zip")
        .putExtra(Intent.EXTRA_TITLE, "trinuki-report-" + new SimpleDateFormat("yyyy-MM-dd-HHmm", Locale.ROOT).format(new Date()) + ".zip"), WRITE_REPORT);
  }

  // the game reached code not translated yet: learnt, compiled, and the game on again with the same settings
  private void learn(Game j, String reason, List<String> variables) {
    int times = notes().getInt("learned", 0) + 1;
    notes().edit().putInt("learned", times).apply();
    view.replace(new GamePage(view, j.name));
    Runnable goes = () -> prepare(j, reason, variables);
    if (times % LEARN_IN_A_ROW != 0) {
      goes.run();
      return;
    }
    view.ask(new Dialog(view, "Keep learning?", "The game has stopped " + times + " times in a row at code not translated yet. Each one takes a new compilation.")
        .button("Stop", Art.GREY, null).button("Continue", 0xFF0B7F59, goes));
  }

  void removeGame(Game j) {
    if (instead(() -> removeGame(j))) return;
    if (Work.busy() && j.name.equals(Work.current().game)) {
      Dialog.notice(view, "The game is being prepared", "Cancel the preparation before removing it.");
      return;
    }
    long bytes = 0;
    for (File f : SaveFiles.walk(j.folder)) bytes += f.length();
    view.ask(new Dialog(view, "Remove “" + j.rom.title + "”?", "The copy of the ROM and the compiled game leave this device (" + SaveFiles.sizeText(bytes)
        + "). Saves and settings are kept for when you add the game again.")
        .button("Cancel", Art.GREY, null).button("Remove", Art.RED, () -> {
          Shortcuts.ended(this, j);
          new Thread(() -> { // hundreds of compiled files may go
            j.removeGame(this);
            runOnUiThread(() -> view.replace());
          }).start();
        }));
  }

  void createShortcut(Game j) {
    if (!Shortcuts.make(this, j))
      Dialog.notice(view, "Shortcuts not supported", "This device's home screen does not accept shortcuts made by apps.");
  }

  // ---- the saves ----

  void exportSaves(Game j) {
    pending = j.name;
    String title = Normalizer.normalize(j.rom.title, Normalizer.Form.NFD).replaceAll("[^A-Za-z0-9]+", "-").replaceAll("^-|-$", "");
    request(new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("application/zip")
        .putExtra(Intent.EXTRA_TITLE, "saves-" + title + "-" + new SimpleDateFormat("yyyy-MM-dd", Locale.ROOT).format(new Date()) + ".zip"), WRITE_ZIP);
  }

  void importSaves(Game j) {
    pending = j.name;
    request(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), OPEN_ZIP);
  }

  void restoreSaves(Game j, File backup) { importZip(j, () -> new FileInputStream(backup)); }

  void eraseSaves(Game j) {
    withSaves(j, () -> {
      if (SaveFiles.backUp(j) == null) return "There were no saves.";
      SaveFiles.erase(j.saves());
      return "The saves were deleted. The backup is in the list.";
    }, true);
  }

  private interface Source { InputStream open() throws IOException; }

  private void importZip(Game j, Source from) {
    withSaves(j, () -> {
      try (InputStream in = from.open()) {
        if (in == null) throw new IOException("The file did not open.");
        int n = SaveFiles.importZip(j, in);
        return n == 1 ? "1 save file is now in the game." : n + " save files are now in the game.";
      }
    }, true);
  }

  private interface Done { String act() throws IOException; }

  private boolean moving;

  private void withSaves(Game j, Done f, boolean changes) { // away from the screen's thread, one at a time, the page brought up to date
    if (moving) return;
    moving = true;
    new Thread(() -> {
      String said, title = "Done";
      CloudSync.SAVES.lock(); // (the cloud's own work with them)
      try {
        said = f.act();
        if (changes) Cloud.of(this).touched(j);
      } catch (IOException | RuntimeException e) {
        title = "It did not work";
        said = e.getMessage() == null ? e.toString() : e.getMessage();
      } finally {
        CloudSync.SAVES.unlock();
      }
      if (changes) Cloud.of(this).back();
      String a = title, b = said;
      runOnUiThread(() -> {
        moving = false;
        if (isDestroyed()) return;
        if (view.page() instanceof SavesPage) {
          view.page().arrive();
          view.page().rebuild();
        }
        Dialog.notice(view, a, b);
      });
    }, "saves").start();
  }
}
