package trinuki.menu;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Process;
import android.os.SystemClock;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// The engine's activity, in a process of its own (:game), with a few things over the game: the touch
// controls, the frame rate, the shaders being compiled, and a way out.
public final class GameActivity extends fr.portnatif.sm3dl.MainActivity implements GameMenu.Over {
  // host.log, each second with CTRN_SHOW_RATES: "[fps] shown 59.9/s, the game 29.9/s, asked 60, ..."
  private static final Pattern RATE = Pattern.compile("\\[fps\\] shown ([0-9.]+)/s");
  // the shaders: those made before the game starts; one ready, with how many were compiling; one the game waited for
  private static final Pattern AHEAD = Pattern.compile("\\] generic pipelines (\\d+)/([1-9]\\d*)");
  private static final Pattern READY = Pattern.compile("pipeline ready after ([0-9.]+) ms \\((\\d+) compiling\\)");
  private static final Pattern MADE = Pattern.compile("\\[picanative\\] (?:specialised|generic) pipeline made in ");
  private static final Pattern EARLIER = Pattern.compile("\\[host\\] ([1-9]\\d*) GPU pipelines of earlier runs");
  private static final Pattern LEFT = Pattern.compile("\\[host\\] earlier pipelines left (\\d+)");
  private static final Pattern TOO_MUCH = Pattern.compile("\\[fps\\] 60 does not hold: the game's own rate is ([0-9]+)");
  private static final Pattern FIRST = Pattern.compile("\\[host\\] first picture after");
  private static final Pattern UNDER_WAY = Pattern.compile("\\[host\\] command list (under way|over)");
  // code its preparation did not find, compiled as the game waits; the game run out of sight to find it (CTRN_TRIAL)
  private static final Pattern NEW_CODE = Pattern.compile("\\[host\\] new code at ");
  private static final String CODE_MADE = "made now, the game goes on";
  private static final Pattern TRIAL = Pattern.compile("\\[host\\] trial (\\d+) of (\\d+) s, (\\d+) pieces");
  private static final String TRIAL_SHADERS = "[host] the trial's shaders";
  private static final Pattern TO_COME = Pattern.compile("\\[picanative\\] (\\d+) shaders left");
  private static final String KNOWN = "pipelines.pnpl.generic";
  private static final String[] LISTS = {"pipelines.pnpl", "pipelines.pnpl.own"}; // the official engine's, and that of engine/
  static final String AGAIN = "again.txt"; // for the menu: the game to start again at once
  private static final int CALM = 15000, ADVICE = 20000; // ms without a shader compiling before 60 FPS is judged; the advice on the screen
  private static final int TRIES = 2;
  private static final int NO_NEWS = 120000; // ms without a word from the engine once the shaders load: given up. One alone took 20 s on a Snapdragon 695
  private static final int NO_NEWS_ONLY = 300000; // ms with no shader ready, when nobody waits to play: a slow phone takes its time
  private static final int LOOK = 250, LINGER = 1500, STUCK = 60000, KEPT = 30, BRIEF = 1000; // ms; one ready sooner than KEPT was not compiled, only read
  private TextView fps, shaders;
  private TouchControls touch;
  private GameMenu paused;
  private View advice; // to leave "Always 60 FPS"
  private boolean advised; // once a game, and once more when the rate is chosen again
  private long compiledAt; // (the reader's thread's)
  private volatile Loading loading; // until the first picture, when there are shaders to load
  private File underWay;
  private int toLoad, loadedOnes; // (the reader's thread's)
  private long lastNews;
  private int pieces; // of new code (the reader's thread's)
  private boolean found; // the trial is over: the shaders it asked for compile
  private boolean only; // the shaders compiled, and back to the menu
  private Settings settings;
  private HandlerThread reader;
  private long readBytes, lastShader, leftSince; // (the reader's thread's, as the next)
  private int waitedFor, made, left; // (left: still compiling, as last told)
  private boolean compiling; // the game waits for one
  private static final long SILENT = 45000;
  private long followedSince;

  @Override protected void onCreate(Bundle saved) {
    File base = getExternalFilesDir(null);
    if (base == null || !new File(base, "menu.txt").isFile()) {
      // brought back by the system after its process ended, with no game to run: the menu, not the engine's own
      startActivity(new Intent(this, MenuActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK));
      finish();
      Runtime.getRuntime().exit(0);
    }
    // the last run's output, set aside here rather than by the engine: what is read below is this run's
    new File(base, "host.log").renameTo(new File(base, "host.log.1"));
    // The engine makes pipelines of the earlier runs before its first picture: seconds from the cache, but minutes
    // when it has to compile them. loading.txt counts the starts that did not get to its end: one may only have been
    // closed, after two (or one given up on) the next goes without the loading, the pipelines then made while it plays.
    // The list itself stays: losing it is every shader met anew
    String name = String.valueOf(getIntent().getStringExtra("game"));
    File game = new File(base, name);
    underWay = new File(game, "loading.txt");
    only = getIntent().getBooleanExtra("shaders", false); // stopped as one likes: the lists stay
    int failed = only ? 0 : failedStarts();
    boolean without = failed >= TRIES;
    underWay.delete();
    boolean earlier = new File(game, LISTS[0]).length() > 0 || new File(game, LISTS[1]).length() > 100; // (less: its heading alone)
    // a new game's: those the preparation knows it draws with
    boolean ahead = only || !without && (earlier || new File(game, KNOWN).length() > 0);
    if (ahead && !only) {
      try {
        SaveFiles.write(underWay, failed + 1 + "\n");
      } catch (IOException e) {
        ahead = false; // no way to know it failed: without it, then
      }
    }
    if (!ahead)
      try {
        Os.setenv("PN_NO_KNOWN", "1", true); // the engine's: none of them before the first picture
        Os.setenv("PN_WARM_LATER", "1", true);
        new File(game, LISTS[0]).delete(); // the official engine's, which knows no such thing
      } catch (ErrnoException e) {
        // they are made, with nothing said meanwhile
      }
    String asked = asked(new File(base, "menu.txt")); // (the engine takes the file away)
    super.onCreate(saved);
    refresh(this, asked);
    Settings.displayRate(getWindowManager().getDefaultDisplay());
    settings = Settings.of(this, game);
    fps = pill("– FPS", 0xFF3FEBAA, Gravity.TOP | Gravity.START);
    draw();
    shaders = pill("", 0xFF6FB6E8, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
    if (ahead) {
      loading = only ? new Loading(this, name, "Compiling shaders", "Skip", true, this::skip)
          : new Loading(this, name, earlier ? "Loading shaders" : "Preparing shaders, first time only", "Skip", false, this::skip);
      if (only) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
      addContentView(loading, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
      wholeScreen();
    }
    follow(new File(base, "host.log"));
  }

  /** The engine does it with its window, which comes after the loading. */
  private void wholeScreen() {
    getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
  }

  @Override public void onWindowFocusChanged(boolean has) {
    super.onWindowFocusChanged(has);
    if (has && loading != null) wholeScreen();
  }

  /** Whether there is any to compile before playing. */
  static boolean hasShaders(File game) {
    return new File(game, LISTS[0]).length() > 0 || new File(game, LISTS[1]).length() > 100 || new File(game, KNOWN).length() > 0;
  }

  /** For an older version's list, of shaders not kept. */
  static void forgetShaders(File game) {
    for (String list : LISTS) new File(game, list).delete();
  }

  private void loaded() {
    underWay.delete();
    if (loading == null) return;
    ((ViewGroup) loading.getParent()).removeView(loading);
    loading = null;
  }

  private int failedStarts() {
    String said = SaveFiles.text(underWay);
    try {
      return said == null ? 0 : Integer.parseInt(said.trim());
    } catch (NumberFormatException e) {
      return 1;
    }
  }

  // The engine takes a shader that was compiling when its process ended for one that crashed the driver, and after a second
  // time never compiles it again (engine/src/renderer.cpp, making_file). Not when it is the player who leaves
  private void forgive() {
    File[] kept = underWay == null ? null : new File(underWay.getParentFile(), "cache").listFiles((d, n) -> n.startsWith("making-"));
    if (kept != null) for (File f : kept) f.delete();
  }

  @Override protected void onStop() { // out of sight: Android may end the process from now on
    super.onStop();
    forgive();
  }

  private void skip() {
    forgive();
    skipLoading();
  }

  /** The engine cannot be told to stop loading: started again, without the loading. */
  private void skipLoading() {
    if (loading == null) return;
    if (only) { // each is kept as soon as it is ready
      finish();
      Process.killProcess(Process.myPid());
      return;
    }
    try {
      SaveFiles.write(underWay, TRIES + "\n");
      SaveFiles.write(new File(getExternalFilesDir(null), AGAIN), getIntent().getStringExtra("game") + "\n");
    } catch (IOException e) {
      return;
    }
    finish();
    Process.killProcess(Process.myPid());
  }

  /** What is over the game, as the settings are now. */
  private void draw() {
    fps.setVisibility(settings.value("show_fps").equals("on") ? View.VISIBLE : View.GONE);
    if (touch != null) touch.close();
    String controls = settings.value("touch");
    touch = controls.equals("off") ? null : new TouchControls(this, TouchControls::hold, new File(getExternalFilesDir(null), "touch.txt"), controls,
        getIntent().getBooleanExtra("newOnly", false) ? TouchControls.Console.NEW_3DS : TouchControls.Console.THE_3DS,
        Integer.parseInt(settings.value("touch_size")) / 100f, Integer.parseInt(settings.value("touch_seen")) / 100f);
    if (paused != null) paused.bringToFront();
  }

  /** A script and its $1, $2, $3, run for the engine (patches/ctrnative-new-code.patch): its exit code, -1 when it took too long. */
  private static int run(String[] words, String log, int seconds) throws IOException, InterruptedException {
    java.lang.Process p = new ProcessBuilder("/system/bin/sh", "-c", words[0], "sh", words[1], words[2], words[3])
        .redirectErrorStream(true).redirectInput(new File("/dev/null")).redirectOutput(new File(log)).start();
    if (p.waitFor(seconds, java.util.concurrent.TimeUnit.SECONDS)) return p.exitValue();
    p.destroyForcibly();
    return -1;
  }

  /** The settings as menu.txt has them, for the engine to take during the game (patches/ctrnative-game-menu.patch). */
  private static native void change(String variables);

  private void changed(String key) {
    if (key.equals("show_fps") || key.startsWith("touch")) {
      draw();
      return;
    }
    if (key.equals("fps")) {
      refresh(this, settings.value("fps"));
      advised = false;
      closeAdvice();
    }
    try {
      change(String.join("\n", settings.variables()));
    } catch (UnsatisfiedLinkError e) { // the engine is not loaded yet
      android.util.Log.w("Trinuki", "settings: " + e.getMessage());
    }
  }

  // the engine asks for any orientation, once it runs (SDL): the game then turned upright in a phone held so, small and
  // under controls made for a wide screen
  @Override public void setRequestedOrientation(int asked) {
    super.setRequestedOrientation(getIntent().getBooleanExtra("turn", false) ? asked : ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);
  }

  private static String asked(File menu) {
    String text = SaveFiles.text(menu);
    Matcher m = Pattern.compile("(?m)^CTRN_FPS=(\\S*)$").matcher(text == null ? "" : text);
    return m.find() ? m.group(1) : "";
  }

  // The display at a rate the pictures share evenly: many phones keep an app they do not know at 60. Automatic: the
  // highest multiple of 60 (the game's 30 and 60 are even on it), else the highest. A rate chosen: the lowest multiple of
  // it, which leaves the GPU the longest and spares the battery. Only a wish: the system may keep another.
  static void refresh(Activity a, String asked) {
    android.view.Display.Mode now = a.getWindowManager().getDefaultDisplay().getMode(), best = null;
    int rate = asked.matches("[0-9]+") ? Integer.parseInt(asked) : 60;
    boolean highest = asked.equals("auto");
    for (android.view.Display.Mode m : a.getWindowManager().getDefaultDisplay().getSupportedModes()) {
      if (m.getPhysicalWidth() != now.getPhysicalWidth() || m.getPhysicalHeight() != now.getPhysicalHeight()) continue;
      if (best == null) { best = m; continue; }
      boolean even = even(m, rate), was = even(best, rate), faster = m.getRefreshRate() > best.getRefreshRate();
      if (even != was ? even : (highest || !even) == faster) best = m;
    }
    if (best == null) return;
    android.view.WindowManager.LayoutParams p = a.getWindow().getAttributes();
    p.preferredDisplayModeId = best.getModeId();
    a.getWindow().setAttributes(p);
  }

  private static boolean even(android.view.Display.Mode m, int rate) {
    float times = m.getRefreshRate() / rate;
    return times > 0.97f && Math.abs(times - Math.round(times)) < 0.03f;
  }

  @Override public int dp(float n) { return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, n, getResources().getDisplayMetrics())); }

  static GradientDrawable backdrop(int color, int edge, float radius) {
    GradientDrawable g = new GradientDrawable();
    g.setColor(color);
    g.setCornerRadius(radius);
    if (edge != 0) g.setStroke(Math.max(2, Math.round(radius / 5)), edge);
    return g;
  }

  private TextView pill(String text, int edge, int place) {
    TextView t = new TextView(this);
    t.setText(text);
    t.setTextColor(0xFF3A3B42);
    t.setTextSize(15);
    t.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
    t.setPadding(dp(11), dp(3), dp(11), dp(4));
    t.setBackground(backdrop(0xE6F4F4F7, edge, dp(11)));
    t.setVisibility(View.GONE);
    FrameLayout.LayoutParams where = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, place);
    where.setMargins(dp(12), dp(10), dp(12), 0);
    addContentView(t, where);
    return t;
  }

  private void follow(File log) {
    followedSince = SystemClock.uptimeMillis();
    reader = new HandlerThread("host.log");
    reader.start();
    Handler h = new Handler(reader.getLooper());
    h.post(new Runnable() {
      @Override public void run() {
        try {
          look(written(log));
        } catch (RuntimeException e) { // a line of the log that is not as expected: never the end of the game
          Log.w("trinuki", "host.log", e);
        }
        h.postDelayed(this, LOOK);
      }
    });
  }

  private void look(String text) {
    if (loading != null) {
      look1(text);
      return;
    }
    String rate = null, note = null, own = null;
    for (String line : text.split("\n")) {
      Matcher m;
      if ((m = RATE.matcher(line)).find()) rate = String.format(Locale.ROOT, "%.0f FPS", Double.parseDouble(m.group(1)));
      else if ((m = AHEAD.matcher(line)).find()) note = "Preparing shaders: " + m.group(1) + " of " + m.group(2);
      else if ((m = EARLIER.matcher(line)).find()) note = "Loading shaders: " + m.group(1);
      else if ((m = LEFT.matcher(line)).find()) note = "Preparing shaders: " + m.group(1) + " left";
      else if (NEW_CODE.matcher(line).find()) note = "New code: compiling…";
      else if (line.contains(CODE_MADE)) note = "New code: " + ++pieces + (pieces == 1 ? " piece" : " pieces") + " compiled";
      else if ((m = TOO_MUCH.matcher(line)).find()) own = m.group(1);
      else if ((m = READY.matcher(line)).find()) {
        if (Double.parseDouble(m.group(1)) >= KEPT) compiledAt = SystemClock.uptimeMillis();
        if (Double.parseDouble(m.group(1)) >= KEPT) ++made;
      } else if ((m = TO_COME.matcher(line)).find()) {
        left = Integer.parseInt(m.group(1));
        if (left == 0) leftSince = 0;
        else if (leftSince == 0) leftSince = SystemClock.uptimeMillis();
        if (left > 0 && SystemClock.uptimeMillis() - leftSince >= BRIEF) note = "Compiling shaders: " + left + " left";
        else if (left == 0 && lastShader != 0) note = made > 0 ? "Shaders ready: " + made + " new" : "Shaders ready";
      } else if (MADE.matcher(line).find()) {
        ++waitedFor;
        note = compilingNote();
      } else if ((m = UNDER_WAY.matcher(line)).find()) {
        compiling = !m.group(1).equals("over");
        note = compilingNote();
      }
    }
    long now = SystemClock.uptimeMillis();
    boolean over = note == null && !compiling && lastShader != 0 && now - lastShader > (left > 0 ? STUCK : LINGER); // there as long as some compile
    if (note != null) lastShader = now;
    if (over) {
      lastShader = 0;
      waitedFor = made = left = 0;
    }
    if (own != null && now - compiledAt > CALM) { // (shaders compiling slow any rate down, for a time only)
      String rateOfItsOwn = own;
      runOnUiThread(() -> advise(rateOfItsOwn));
    }
    if (rate == null && note == null && !over) return;
    String shownRate = rate, shownNote = note;
    runOnUiThread(() -> {
      if (shownRate != null && fps != null) fps.setText(shownRate);
      if (shownNote != null) shaders.setText(shownNote);
      if (shownNote != null || over) shaders.setVisibility(over ? View.GONE : View.VISIBLE);
    });
  }

  // while the shaders of the earlier runs load
  private void look1(String text) {
    long now = SystemClock.uptimeMillis();
    boolean first = false;
    for (String line : text.split("\n")) {
      Matcher m;
      if ((m = EARLIER.matcher(line)).find()) toLoad = Integer.parseInt(m.group(1));
      else if (line.contains(TRIAL_SHADERS)) found = true;
      else if ((m = READY.matcher(line)).find()) {
        ++loadedOnes;
        if (found) {
          int more = Integer.parseInt(m.group(2)) - 1;
          runOnUiThread(() -> {
            if (loading != null) loading.foundShaders(more);
          });
        }
      }
      else if (FIRST.matcher(line).find()) first = !only; // (out of sight then)
      else if ((m = TRIAL.matcher(line)).find()) {
        int seconds = Integer.parseInt(m.group(1)), enough = Integer.parseInt(m.group(2)), some = Integer.parseInt(m.group(3));
        runOnUiThread(() -> {
          if (loading != null) loading.newCode(seconds, enough, some);
        });
      }
    }
    if (!text.isEmpty() || toLoad == 0) lastNews = now; // before they start to load: the game's own start, long on some phones
    boolean over = first, stuck = now - lastNews > (only ? NO_NEWS_ONLY : NO_NEWS);
    boolean silent = readBytes == 0 && now - followedSince > SILENT; // no log to go by (refused by the storage): the game is under it
    int ready = loadedOnes, all = toLoad;
    runOnUiThread(() -> {
      if (loading == null) return;
      loading.progress(ready, all);
      if (over || silent && !only) loaded();
      else if (stuck) skipLoading();
    });
  }

  /** "Always 60 FPS" slows the game down here: says so, and offers the game's own rate. */
  private void advise(String own) {
    if (advised || paused != null || touch != null && touch.arranging()) return;
    advised = true;
    LinearLayout box = new LinearLayout(this);
    box.setOrientation(LinearLayout.VERTICAL);
    box.setPadding(dp(14), dp(10), dp(14), dp(12));
    box.setBackground(backdrop(0xF5F6F6F9, 0xFF3FEBAA, dp(18)));
    box.setClickable(true);
    TextView said = new TextView(this);
    said.setText("60 FPS is too much for this phone here, so the game is running slow. The original rate (" + own + " FPS) would play better.");
    said.setTextColor(0xFF3A3B42);
    said.setTextSize(15);
    said.setGravity(Gravity.CENTER);
    said.setPadding(dp(4), 0, dp(4), dp(8));
    box.addView(said);
    LinearLayout answers = new LinearLayout(this);
    answers.setGravity(Gravity.CENTER);
    answers.addView(button("Keep 60 FPS", 0xFF62636C, this::closeAdvice));
    answers.addView(button("Use original", 0xFF0B7F59, this::originalRate));
    box.addView(answers);
    FrameLayout.LayoutParams where = new FrameLayout.LayoutParams(dp(420), ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
    where.setMargins(0, dp(10), 0, 0);
    addContentView(box, where);
    advice = box;
    box.postDelayed(() -> {
      if (advice == box) closeAdvice();
    }, ADVICE);
  }

  private void closeAdvice() {
    if (advice != null) ((ViewGroup) advice.getParent()).removeView(advice);
    advice = null;
  }

  private void originalRate() {
    closeAdvice();
    try {
      settings.put("fps", "original");
    } catch (IOException e) {
      android.widget.Toast.makeText(this, "Could not save: " + e.getMessage(), android.widget.Toast.LENGTH_LONG).show();
      return;
    }
    changed("fps");
  }

  private String compilingNote() { return waitedFor == 0 ? "Compiling shaders…" : "Compiling shaders… " + waitedFor + " ready"; }

  /** The whole lines written since the last look; of a great many, the last ones. */
  private String written(File log) {
    try (RandomAccessFile r = new RandomAccessFile(log, "r")) {
      long end = r.length();
      if (end <= readBytes) return "";
      byte[] b = new byte[(int) Math.min(1 << 16, end - readBytes)];
      r.seek(end - b.length);
      r.readFully(b);
      int whole = b.length;
      while (whole > 0 && b[whole - 1] != '\n') --whole;
      readBytes = end - b.length + whole;
      return new String(b, 0, whole, StandardCharsets.UTF_8);
    } catch (IOException e) {
      return ""; // not there yet
    }
  }

  // ---- the way out: Android's back button, which the engine takes for a key and drops ----

  @Override public boolean dispatchKeyEvent(KeyEvent e) {
    if (e.getKeyCode() == KeyEvent.KEYCODE_BACK) {
      if (e.getAction() == KeyEvent.ACTION_UP && !e.isCanceled()) {
        if (loading != null) exit();
        else if (touch != null && touch.arranging()) touch.arranged();
        else if (paused == null) ask();
        else resumeGame();
      }
      return true;
    }
    if (loading != null) {
      if (e.getKeyCode() == KeyEvent.KEYCODE_BUTTON_A && e.getAction() == KeyEvent.ACTION_UP) skip();
      return true;
    }
    if (paused != null) { // the gamepad's: A chooses (as the buttons know it), B goes on
      if (e.getKeyCode() == KeyEvent.KEYCODE_BUTTON_B) {
        if (e.getAction() == KeyEvent.ACTION_UP) resumeGame();
        return true;
      }
      return getWindow().superDispatchKeyEvent(e);
    }
    return super.dispatchKeyEvent(e);
  }

  private void ask() {
    if (touch != null) touch.release();
    closeAdvice(); // the menu has the same choice
    paused = new GameMenu(this, this, settings, false, this::changed);
    addContentView(paused, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    paused.focus();
  }

  @Override public void moveButtons() {
    resumeGame();
    touch.arrange();
  }

  static StateListDrawable rowBackdrop(float radius) {
    StateListDrawable s = new StateListDrawable();
    s.addState(new int[] {android.R.attr.state_focused}, backdrop(Color.WHITE, 0xFF3FEBAA, radius));
    s.addState(new int[0], backdrop(Color.WHITE, 0xFFD9D9DE, radius));
    return s;
  }

  private View button(String name, int color, Runnable does) { return button(this, name, color, does); }

  static View button(Activity a, String name, int color, Runnable does) {
    float dp = a.getResources().getDisplayMetrics().density;
    Button b = new Button(a);
    b.setText(name);
    b.setAllCaps(false);
    b.setTextSize(16);
    b.setTextColor(color);
    b.setStateListAnimator(null);
    b.setFocusableInTouchMode(true);
    b.setOnTouchListener((v, e) -> { // focused as the finger lands: else its first touch would only do that
      if (e.getAction() == MotionEvent.ACTION_DOWN) v.requestFocus();
      return false;
    });
    StateListDrawable s = new StateListDrawable();
    s.addState(new int[] {android.R.attr.state_pressed}, backdrop(0xFFE4E4E8, 0xFF22C98C, Math.round(14 * dp)));
    s.addState(new int[] {android.R.attr.state_focused}, backdrop(Color.WHITE, 0xFF3FEBAA, Math.round(14 * dp)));
    s.addState(new int[0], backdrop(Color.WHITE, 0xFFC4C4CA, Math.round(14 * dp)));
    b.setBackground(s);
    b.setOnClickListener(v -> does.run());
    LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(Math.round(176 * dp), Math.round(52 * dp));
    p.setMargins(Math.round(6 * dp), 0, Math.round(6 * dp), 0);
    b.setLayoutParams(p);
    return b;
  }

  @Override public void resumeGame() {
    if (paused != null) ((ViewGroup) paused.getParent()).removeView(paused);
    paused = null;
  }

  @Override public void exit() {
    MenuActivity.ended(this);
    finish(); // SDL asks the engine to stop, which ends the process and starts the menu again
  }

  @Override protected void onDestroy() {
    super.onDestroy();
    if (reader != null) reader.quit();
    if (touch != null) touch.close();
    // an engine that does not stop would keep this process, unfit for another game: a little time, then the end
    Thread ender = new Thread(() -> {
      try {
        Thread.sleep(only ? 200 : 3000);
      } catch (InterruptedException e) {
        // now, then
      }
      forgive();
      Process.killProcess(Process.myPid());
    });
    ender.start();
  }
}
