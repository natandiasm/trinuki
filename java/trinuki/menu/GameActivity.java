package trinuki.menu;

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
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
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

// The engine's activity, in a process of its own (:game), with two things over the game: the frame rate, and a way out.
public final class GameActivity extends fr.portnatif.sm3dl.MainActivity {
  // host.log, each second with CTRN_RATE_FRAMES=60: "[fps] shown 59.9/s, the game 29.9/s, asked 60, ..."
  private static final Pattern RATE = Pattern.compile("\\[fps\\] shown ([0-9.]+)/s");
  private TextView fps;
  private TouchControls touch;
  private FrameLayout paused;
  private HandlerThread reader;
  private long readBytes;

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
    String asked = asked(new File(base, "menu.txt")); // (the engine takes the file away)
    super.onCreate(saved);
    refresh(asked);
    String controls = getIntent().getStringExtra("touch");
    if (controls != null && !controls.equals("off")) touch = new TouchControls(this, controls, getIntent().getFloatExtra("touch_size", 1), getIntent().getFloatExtra("touch_seen", 1));
    if (getIntent().getBooleanExtra("fps", false)) showFps(new File(base, "host.log"));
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
  private void refresh(String asked) {
    android.view.Display.Mode now = getWindowManager().getDefaultDisplay().getMode(), best = null;
    int rate = asked.matches("[0-9]+") ? Integer.parseInt(asked) : 60;
    boolean highest = asked.equals("auto");
    for (android.view.Display.Mode m : getWindowManager().getDefaultDisplay().getSupportedModes()) {
      if (m.getPhysicalWidth() != now.getPhysicalWidth() || m.getPhysicalHeight() != now.getPhysicalHeight()) continue;
      if (best == null) { best = m; continue; }
      boolean even = even(m, rate), was = even(best, rate), faster = m.getRefreshRate() > best.getRefreshRate();
      if (even != was ? even : (highest || !even) == faster) best = m;
    }
    if (best == null) return;
    android.view.WindowManager.LayoutParams p = getWindow().getAttributes();
    p.preferredDisplayModeId = best.getModeId();
    getWindow().setAttributes(p);
  }

  private static boolean even(android.view.Display.Mode m, int rate) {
    float times = m.getRefreshRate() / rate;
    return times > 0.97f && Math.abs(times - Math.round(times)) < 0.03f;
  }

  private int dp(float n) { return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, n, getResources().getDisplayMetrics())); }

  private static GradientDrawable backdrop(int color, int edge, float radius) {
    GradientDrawable g = new GradientDrawable();
    g.setColor(color);
    g.setCornerRadius(radius);
    if (edge != 0) g.setStroke(Math.max(2, Math.round(radius / 5)), edge);
    return g;
  }

  private void showFps(File log) {
    fps = new TextView(this);
    fps.setText("– FPS");
    fps.setTextColor(0xFF3A3B42);
    fps.setTextSize(15);
    fps.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
    fps.setPadding(dp(11), dp(3), dp(11), dp(4));
    fps.setBackground(backdrop(0xE6F4F4F7, 0xFF3FEBAA, dp(11)));
    FrameLayout.LayoutParams where = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START);
    where.setMargins(dp(12), dp(10), 0, 0);
    addContentView(fps, where);
    reader = new HandlerThread("fps");
    reader.start();
    Handler h = new Handler(reader.getLooper());
    h.post(new Runnable() {
      @Override public void run() {
        String rate = latest(log);
        if (rate != null) runOnUiThread(() -> fps.setText(rate + " FPS"));
        h.postDelayed(this, 500);
      }
    });
  }

  private String latest(File log) { // what was written since the last look
    try (RandomAccessFile r = new RandomAccessFile(log, "r")) {
      long tail = r.length();
      if (tail <= readBytes) return null;
      byte[] b = new byte[(int) Math.min(8192, tail - readBytes)];
      r.seek(tail - b.length);
      r.readFully(b);
      Matcher m = RATE.matcher(new String(b, StandardCharsets.UTF_8));
      String found = null;
      while (m.find()) found = String.format(Locale.ROOT, "%.0f", Double.parseDouble(m.group(1)));
      if (found != null) readBytes = tail; // (a line half written: looked at again)
      return found;
    } catch (IOException e) {
      return null; // not there yet
    }
  }

  // ---- the way out: Android's back button, which the engine takes for a key and drops ----

  @Override public boolean dispatchKeyEvent(KeyEvent e) {
    if (e.getKeyCode() == KeyEvent.KEYCODE_BACK) {
      if (e.getAction() == KeyEvent.ACTION_UP && !e.isCanceled()) {
        if (paused == null) ask();
        else resumeGame();
      }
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
    paused = new FrameLayout(this);
    paused.setBackgroundColor(0x8C32333E);
    paused.setClickable(true);
    LinearLayout box = new LinearLayout(this);
    box.setOrientation(LinearLayout.VERTICAL);
    box.setPadding(dp(24), dp(18), dp(24), dp(18));
    box.setBackground(backdrop(0xFFF6F6F9, 0, dp(18)));
    TextView title = new TextView(this);
    title.setText("Leave the game?");
    title.setTextSize(19);
    title.setTextColor(0xFF3A3B42);
    title.setGravity(Gravity.CENTER);
    title.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
    box.addView(title);
    TextView text = new TextView(this);
    text.setText("Anything you did not save inside the game is lost.");
    text.setTextSize(14);
    text.setTextColor(0xFF62636C);
    text.setGravity(Gravity.CENTER);
    text.setPadding(0, dp(8), 0, dp(16));
    box.addView(text);
    LinearLayout buttons = new LinearLayout(this);
    View stays = button("Continue", 0xFF0B7F59, this::resumeGame);
    buttons.addView(stays);
    buttons.addView(button("Leave to the menu", 0xFFDB4A3F, this::exit));
    box.addView(buttons);
    paused.addView(box, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
    addContentView(paused, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    stays.requestFocus();
  }

  private View button(String name, int color, Runnable does) {
    Button b = new Button(this);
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
    s.addState(new int[] {android.R.attr.state_pressed}, backdrop(0xFFE4E4E8, 0xFF22C98C, dp(14)));
    s.addState(new int[] {android.R.attr.state_focused}, backdrop(Color.WHITE, 0xFF3FEBAA, dp(14)));
    s.addState(new int[0], backdrop(Color.WHITE, 0xFFC4C4CA, dp(14)));
    b.setBackground(s);
    b.setOnClickListener(v -> does.run());
    LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(dp(176), dp(52));
    p.setMargins(dp(6), 0, dp(6), 0);
    b.setLayoutParams(p);
    return b;
  }

  private void resumeGame() {
    if (paused != null) ((ViewGroup) paused.getParent()).removeView(paused);
    paused = null;
  }

  private void exit() {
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
        Thread.sleep(3000);
      } catch (InterruptedException e) {
        // now, then
      }
      Process.killProcess(Process.myPid());
    });
    ender.start();
  }
}
