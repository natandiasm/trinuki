package trinuki.menu;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RadialGradient;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.hardware.input.InputManager;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;

// The console's buttons over the game, for a phone without a gamepad. Each group is a view of its own, straight in the
// window: the fingers outside them still reach the game's touch screen, even while others hold a button.
final class TouchControls implements InputManager.InputDeviceListener {
  // picanative/api.h, PN_*
  private static final int A = 1, B = 1 << 1, SELECT = 1 << 2, START = 1 << 3, RIGHT = 1 << 4, LEFT = 1 << 5, UP = 1 << 6,
      DOWN = 1 << 7, R = 1 << 8, L = 1 << 9, KEY_X = 1 << 10, KEY_Y = 1 << 11, ZL = 1 << 14, ZR = 1 << 15;

  private static final int MINT = 0xFF18B884, WHITE = 0xF2FFFFFF;

  /** What the player holds, for the host (patches/ctrnative-touch-controls.patch): PN_* bits, the circle pad and the
   * New 3DS's C-stick, -1 to 1. */
  static native void hold(int buttons, float x, float y, float cx, float cy);

  interface Held { void hold(int buttons, float x, float y, float cx, float cy); }
  enum Console { THE_3DS, NEW_3DS, DS } // what buttons there are

  private final Activity activity;
  private final Held host;
  private final File places; // where the player moved them: "land.L=0.1,0.2", each one's middle as a part of the screen
  private final InputManager devices;
  private final boolean always;
  private final float size, seen;
  private final List<Group> groups = new ArrayList<>();
  private final Stick circle, cStick; // the C-stick: null but in a New 3DS game; a DS has neither
  private int held;
  private String pad = Pads.connected();
  private boolean hidden;       // by the player's button over the game
  private FrameLayout arranger; // while the player moves the buttons
  private final Map<String, float[]> moved = new TreeMap<>();

  /** choice: "auto" (none while a gamepad is there) or "on". size, seen: 1 as they are, less for smaller and fainter ones. */
  TouchControls(Activity activity, Held host, File places, String choice, Console console, float size, float seen) {
    this.activity = activity;
    this.host = host;
    boolean newOnly = console == Console.NEW_3DS, ds = console == Console.DS;
    this.places = places;
    this.size = size;
    this.seen = seen;
    always = choice.equals("on");
    devices = activity.getSystemService(InputManager.class);
    read();
    int bottom = Gravity.BOTTOM, left = Gravity.START, right = Gravity.END;
    circle = ds ? null : new Stick(activity, "Circle pad");
    cStick = newOnly ? new Stick(activity, "C-stick") : null;
    if (ds) add("cross", new Cross(activity), 150, 150, bottom | left, 20, 24);
    else {
      add("circle", circle, 132, 132, bottom | left, 22, 20);
      add("cross", new Cross(activity), 108, 108, bottom | left, 34, 166);
    }
    add("abxy", new Diamond(activity), 164, 164, bottom | right, 18, 20);
    add("l", new Key(activity, "L", L), 92, 44, Gravity.TOP | left, 22, 44);
    add("r", new Key(activity, "R", R), 92, 44, Gravity.TOP | right, 22, 44);
    if (newOnly) { // ZL and ZR beside L and R, towards the middle; the C-stick over A, B, X, Y, as on the console
      add("zl", new Key(activity, "ZL", ZL), 56, 44, Gravity.TOP | left, 122, 44);
      add("zr", new Key(activity, "ZR", ZR), 56, 44, Gravity.TOP | right, 122, 44);
      add("cstick", cStick, 76, 76, bottom | right, 62, 188);
    }
    add("select", new Key(activity, "SELECT", SELECT), 72, 32, bottom | Gravity.CENTER_HORIZONTAL, -44, 8);
    add("start", new Key(activity, "START", START), 72, 32, bottom | Gravity.CENTER_HORIZONTAL, 44, 8);
    add("hide", new Hide(activity), 44, 44, bottom | Gravity.CENTER_HORIZONTAL, 0, 2); // away from what a finger looks for in a hurry
    devices.registerInputDeviceListener(this, null);
    show();
  }

  void close() {
    devices.unregisterInputDeviceListener(this);
    release();
    for (Group g : groups) if (g.getParent() != null) ((ViewGroup) g.getParent()).removeView(g);
  }

  private int dp(float n) { return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, n, activity.getResources().getDisplayMetrics())); }

  private void add(String name, Group g, int w, int h, int gravity, int x, int y) {
    // small screens: the two groups on the left would meet
    float fit = Math.min(1, activity.getResources().getConfiguration().smallestScreenWidthDp / 360f) * size;
    FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(dp(w * fit), dp(h * fit), gravity);
    if ((gravity & Gravity.HORIZONTAL_GRAVITY_MASK) == Gravity.CENTER_HORIZONTAL) p.setMargins(x > 0 ? dp(2 * x) : 0, 0, x < 0 ? dp(-2 * x) : 0, dp(y));
    else p.setMargins(dp(x * fit), dp(y * fit), dp(x * fit), dp(y * fit));
    g.key = name;
    g.setAlpha(seen);
    g.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> place(g));
    groups.add(g);
    activity.addContentView(g, p);
  }

  private void show() {
    boolean wanted = always || pad == null || arranging();
    for (Group g : groups) {
      boolean shown = wanted && (!hidden || arranging() || g instanceof Hide);
      if (!shown) g.release();
      g.setVisibility(shown ? View.VISIBLE : View.GONE);
      g.invalidate();
    }
  }

  // ---- where they are: the player's own places, for the screen on its side and upright ----

  private static final class Area {
    final int w, h;
    Area(View v) {
      View all = (View) v.getParent();
      w = all.getWidth();
      h = all.getHeight();
    }
    String key(Group g) { return (w > h ? "land." : "port.") + g.key; }
  }

  private void place(Group g) {
    Area a = new Area(g);
    float[] at = moved.get(a.key(g));
    if (at == null || a.w == 0 || a.h == 0) {
      g.setTranslationX(0);
      g.setTranslationY(0);
    } else put(g, a, at[0] * a.w, at[1] * a.h);
  }

  /** Its middle there, all of it on the screen. */
  private static void put(Group g, Area a, float x, float y) {
    float w = g.getWidth() / 2f, h = g.getHeight() / 2f;
    g.setTranslationX(Math.max(w, Math.min(a.w - w, x)) - w - g.getLeft());
    g.setTranslationY(Math.max(h, Math.min(a.h - h, y)) - h - g.getTop());
  }

  private void read() {
    String text = SaveFiles.text(places);
    if (text != null) for (String line : text.split("\n")) {
      String[] p = line.split("[=,]");
      try {
        if (p.length == 3) moved.put(p[0], new float[] {Float.parseFloat(p[1]), Float.parseFloat(p[2])});
      } catch (NumberFormatException e) {
        // that one stays where it is by default
      }
    }
  }

  private void write() {
    StringBuilder s = new StringBuilder();
    for (Map.Entry<String, float[]> e : moved.entrySet()) s.append(String.format(Locale.ROOT, "%s=%.4f,%.4f\n", e.getKey(), e.getValue()[0], e.getValue()[1]));
    try {
      SaveFiles.write(places, s.toString());
    } catch (IOException e) {
      Toast.makeText(activity, "Could not save: " + e.getMessage(), Toast.LENGTH_LONG).show();
    }
  }

  boolean arranging() { return arranger != null; }

  /** The buttons follow the finger instead of being pressed, until "Done". */
  void arrange() {
    release();
    arranger = new FrameLayout(activity);
    arranger.setBackgroundColor(0x8C32333E);
    arranger.setClickable(true);
    LinearLayout box = new LinearLayout(activity);
    box.setOrientation(LinearLayout.VERTICAL);
    box.setGravity(Gravity.CENTER_HORIZONTAL);
    box.setPadding(dp(14), dp(12), dp(14), dp(12));
    box.setBackground(GameActivity.backdrop(0xFFF6F6F9, 0, dp(18)));
    TextView text = new TextView(activity);
    text.setText("Drag each button to where you want it.");
    text.setTextSize(15);
    text.setTextColor(0xFF3A3B42);
    text.setPadding(0, 0, 0, dp(10));
    box.addView(text);
    LinearLayout row = new LinearLayout(activity);
    row.addView(GameActivity.button(activity, "Reset", 0xFFDB4A3F, () -> {
      moved.clear();
      for (Group g : groups) place(g);
    }));
    row.addView(GameActivity.button(activity, "Done", 0xFF0B7F59, this::arranged));
    for (int i = 0; i < 2; ++i) row.getChildAt(i).getLayoutParams().width = dp(120);
    box.addView(row);
    arranger.addView(box, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
    activity.addContentView(arranger, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
    for (Group g : groups) {
      g.bringToFront();
      g.setAlpha(1);
    }
    show();
  }

  void arranged() {
    ((ViewGroup) arranger.getParent()).removeView(arranger);
    arranger = null;
    for (Group g : groups) g.setAlpha(seen);
    write();
    show();
  }

  @Override public void onInputDeviceAdded(int id) { look(); }
  @Override public void onInputDeviceRemoved(int id) { look(); }
  @Override public void onInputDeviceChanged(int id) { look(); }

  private void look() {
    String now = Pads.connected();
    if ((now == null) != (pad == null)) Toast.makeText(activity, now != null ? "Controller connected: " + now : "Controller disconnected", Toast.LENGTH_SHORT).show();
    pad = now;
    show();
  }

  /** Everything let go: a dialog is over the game. */
  void release() { for (Group g : groups) g.release(); }

  private void tell() {
    int all = 0;
    for (Group g : groups) all |= g.down;
    if ((all & ~held) != 0) groups.get(0).performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
    held = all;
    try {
      host.hold(all, circle == null ? 0 : circle.padX, circle == null ? 0 : circle.padY, cStick == null ? 0 : cStick.padX, cStick == null ? 0 : cStick.padY);
    } catch (UnsatisfiedLinkError e) { // the engine is not loaded yet
      android.util.Log.w("Trinuki", "touch controls: " + e.getMessage());
    }
  }

  private abstract class Group extends View {
    final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    final Path path = new Path(), arm = new Path();
    final RectF box = new RectF();
    String key;
    int down;
    private float fromX, fromY; // while it is moved: the finger, from its middle

    Group(Context c) {
      super(c);
      paint.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
      paint.setTextAlign(Paint.Align.CENTER);
    }

    /** The buttons under a finger. */
    abstract int at(float x, float y);

    /** Whether a finger here is for the controls. Elsewhere in their square it goes to the game: the bottom screen may be under it. */
    boolean covers(float x, float y) { return at(x, y) != 0; }

    void moved(MotionEvent e, int leaving) {
      int now = 0;
      for (int i = 0; i < e.getPointerCount(); ++i) if (i != leaving) now |= at(e.getX(i), e.getY(i));
      set(now);
    }

    void set(int now) {
      if (now == down) return;
      down = now;
      invalidate();
      tell();
    }

    void release() { set(0); }

    private boolean drag(MotionEvent e) {
      Area a = new Area(this);
      if (e.getActionMasked() == MotionEvent.ACTION_DOWN) {
        fromX = e.getRawX() - getX() - getWidth() / 2f;
        fromY = e.getRawY() - getY() - getHeight() / 2f;
      } else if (e.getActionMasked() == MotionEvent.ACTION_MOVE) {
        put(this, a, e.getRawX() - fromX, e.getRawY() - fromY);
        moved.put(a.key(this), new float[] {(getX() + getWidth() / 2f) / a.w, (getY() + getHeight() / 2f) / a.h});
      }
      return true;
    }

    @Override public boolean onTouchEvent(MotionEvent e) {
      if (arranging()) return drag(e);
      if (e.getActionMasked() == MotionEvent.ACTION_DOWN && !covers(e.getX(), e.getY())) return false;
      switch (e.getActionMasked()) {
        case MotionEvent.ACTION_DOWN: case MotionEvent.ACTION_POINTER_DOWN: case MotionEvent.ACTION_MOVE: moved(e, -1); break;
        case MotionEvent.ACTION_POINTER_UP: moved(e, e.getActionIndex()); break;
        case MotionEvent.ACTION_UP: case MotionEvent.ACTION_CANCEL: release(); break;
        default: break;
      }
      return true;
    }

    /** A button like glass: a soft shadow, light from above, a thin rim; pressed, lit in its color and a little smaller. */
    void shape(Canvas c, float x, float y, float w, float h, float round, boolean on, int color) {
      path.rewind();
      box.set(x, y, x + w, y + h);
      path.addRoundRect(box, round, round, Path.Direction.CW);
      glass(c, on, color);
    }

    void glass(Canvas c, boolean on, int color) { // what is in path; box: where it is
      paint.setStyle(Paint.Style.FILL);
      if (!on) {
        paint.setColor(0x2E000000);
        c.save();
        c.translate(0, dp(2));
        c.drawPath(path, paint);
        c.restore();
      }
      paint.setColor(0xFF000000); // the shader's own colors, whole
      paint.setShader(on ? new LinearGradient(0, box.top, 0, box.bottom, alpha(lighter(color), 0xE6), alpha(color, 0xD9), Shader.TileMode.CLAMP)
          : new LinearGradient(0, box.top, 0, box.bottom, 0x9E50525E, 0x9E24252C, Shader.TileMode.CLAMP));
      c.drawPath(path, paint);
      paint.setStyle(Paint.Style.STROKE);
      paint.setStrokeWidth(dp(1.4f));
      paint.setShader(new LinearGradient(0, box.top, 0, box.bottom, on ? 0xF2FFFFFF : 0xA6FFFFFF, on ? 0x8CFFFFFF : 0x2EFFFFFF, Shader.TileMode.CLAMP));
      c.drawPath(path, paint);
      paint.setShader(null);
      paint.setStyle(Paint.Style.FILL);
    }

    void letters(Canvas c, String text, float x, float y, float size, int color) {
      paint.setStyle(Paint.Style.FILL);
      paint.setTextSize(size);
      y -= (paint.ascent() + paint.descent()) / 2;
      paint.setColor(0x66000000); // to be read over a light picture too
      c.drawText(text, x, y + dp(1), paint);
      paint.setColor(color);
      c.drawText(text, x, y, paint);
    }
  }

  private static int alpha(int color, int a) { return color & 0xFFFFFF | a << 24; }
  private static int lighter(int color) {
    int out = 0xFF;
    for (int at = 16; at >= 0; at -= 8) out = out << 8 | (color >> at & 0xFF) + (255 - (color >> at & 0xFF)) * 2 / 5;
    return out;
  }

  private final class Key extends Group {
    private final String name;
    private final int bit;

    Key(Context c, String name, int bit) {
      super(c);
      this.name = name;
      this.bit = bit;
      setContentDescription(name);
    }

    @Override int at(float x, float y) { return bit; }

    @Override protected void onDraw(Canvas c) {
      boolean on = down != 0, small = name.length() > 2;
      float m = dp(on ? 3.5f : 2.5f), w = getWidth(), h = getHeight();
      shape(c, m, m, w - 2 * m, h - 2 * m, small ? h / 2 : h * .36f, on, MINT);
      paint.setLetterSpacing(small ? .08f : 0);
      letters(c, name, w / 2, h / 2, dp((small ? 10.5f : name.length() > 1 ? 16 : 19) * size), WHITE);
    }
  }

  // Not one of the console's: the others away, to reach the game's touch screen under them, and back.
  private final class Hide extends Group {
    Hide(Context c) {
      super(c);
      setContentDescription("Hide or show the touch buttons");
    }

    @Override int at(float x, float y) { return 0; }
    @Override boolean covers(float x, float y) { return true; }
    @Override void moved(MotionEvent e, int leaving) {
      if (e.getActionMasked() != MotionEvent.ACTION_DOWN) return;
      hidden = !hidden;
      performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
      show();
    }

    @Override protected void onDraw(Canvas c) { // an eye, struck through while the buttons are away
      float w = getWidth(), m = dp(4), s = w * .23f, x = w / 2;
      shape(c, m, m, w - 2 * m, w - 2 * m, w / 2, false, MINT);
      paint.setStyle(Paint.Style.STROKE);
      paint.setStrokeCap(Paint.Cap.ROUND);
      paint.setColor(WHITE);
      paint.setStrokeWidth(dp(2));
      Path eye = new Path();
      eye.moveTo(x - s, x);
      eye.quadTo(x, x - s * 1.5f, x + s, x);
      eye.quadTo(x, x + s * 1.5f, x - s, x);
      eye.close();
      c.drawPath(eye, paint);
      if (hidden) c.drawLine(x - s * .85f, x + s * .85f, x + s * .85f, x - s * .85f, paint);
      paint.setStyle(Paint.Style.FILL);
      c.drawCircle(x, x, s * .3f, paint);
    }
  }

  // A, B, X, Y where the console has them. A finger between two holds both: run and jump with one thumb.
  private final class Diamond extends Group {
    private final int[] bits = {A, B, KEY_X, KEY_Y};
    private final String[] names = {"A", "B", "X", "Y"};
    private final int[] colors = {0xFFE5484D, 0xFFE8A317, 0xFF3B8BEB, 0xFF2FAE66}; // red, yellow, blue, green, as on the console
    private final float[] dx = {1, 0, 0, -1}, dy = {0, 1, -1, 0};

    Diamond(Context c) {
      super(c);
      setContentDescription("A, B, X, Y");
    }

    @Override int at(float x, float y) {
      float w = getWidth() / 2f, reach = w * .52f;
      int found = 0;
      for (int i = 0; i < 4; ++i) if (Math.hypot(x - w - dx[i] * w * .64f, y - w - dy[i] * w * .64f) < reach) found |= bits[i];
      return found;
    }

    @Override protected void onDraw(Canvas c) {
      float w = getWidth() / 2f;
      for (int i = 0; i < 4; ++i) {
        boolean on = (down & bits[i]) != 0;
        float r = w * (on ? .32f : .335f), x = w + dx[i] * w * .64f, y = w + dy[i] * w * .64f;
        shape(c, x - r, y - r, 2 * r, 2 * r, r, on, colors[i]);
        letters(c, names[i], x, y, w * .36f, on ? WHITE : lighter(colors[i]));
      }
    }
  }

  private final class Cross extends Group {
    Cross(Context c) {
      super(c);
      setContentDescription("D-pad");
    }

    @Override boolean covers(float x, float y) { return true; } // its middle too: a thumb often lands there first

    @Override int at(float x, float y) {
      float w = getWidth() / 2f, h = (x - w) / w, v = (y - w) / w;
      if (Math.hypot(h, v) < .2f) return 0;
      int found = 0; // eight ways: a diagonal from 22.5 degrees off an arm
      if (Math.abs(h) > Math.abs(v) * .414f) found |= h > 0 ? RIGHT : LEFT;
      if (Math.abs(v) > Math.abs(h) * .414f) found |= v > 0 ? DOWN : UP;
      return found;
    }

    @Override protected void onDraw(Canvas c) {
      // one cross, its arms lit alone
      float w = getWidth(), a = w * .34f, b = w - a, m = dp(2.5f), round = dp(8), x = w / 2;
      path.rewind();
      box.set(a, m, b, w - m);
      path.addRoundRect(box, round, round, Path.Direction.CW);
      arm.rewind();
      box.set(m, a, w - m, b);
      arm.addRoundRect(box, round, round, Path.Direction.CW);
      path.op(arm, Path.Op.UNION);
      box.set(m, m, w - m, w - m);
      glass(c, false, MINT);
      int[] bits = {UP, RIGHT, DOWN, LEFT};
      for (int i = 0; i < 4; ++i) {
        boolean on = (down & bits[i]) != 0;
        c.save();
        c.rotate(90 * i, x, x);
        if (on) {
          float in = dp(3.5f);
          paint.setStyle(Paint.Style.FILL);
          paint.setColor(alpha(MINT, 0xD9));
          c.drawRoundRect(a + in, m + in, b - in, a + in, round - in / 2, round - in / 2, paint);
        }
        float t = w * .052f, y = w * .165f; // an arrow
        arm.rewind();
        arm.moveTo(x, y - t);
        arm.lineTo(x + t * 1.25f, y + t * .8f);
        arm.lineTo(x - t * 1.25f, y + t * .8f);
        arm.close();
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(on ? WHITE : 0xB3FFFFFF);
        c.drawPath(arm, paint);
        c.restore();
      }
    }
  }

  private final class Stick extends Group {
    float padX, padY;

    Stick(Context c, String name) {
      super(c);
      setContentDescription(name);
    }

    @Override int at(float x, float y) { return 0; }
    @Override boolean covers(float x, float y) { return Math.hypot(x - getWidth() / 2f, y - getHeight() / 2f) <= getWidth() / 2f; }

    @Override void moved(MotionEvent e, int leaving) {
      if (leaving == 0) return; // (the first finger gone: the next one takes over at its next move)
      float w = getWidth() / 2f, reach = w * .62f, x = (e.getX() - w) / reach, y = (w - e.getY()) / reach;
      float far = (float) Math.hypot(x, y);
      if (far > 1) { x /= far; y /= far; }
      if (far < .12f) x = y = 0;
      put(x, y);
    }

    @Override void release() { put(0, 0); }

    private void put(float x, float y) {
      if (x == padX && y == padY) return;
      padX = x;
      padY = y;
      invalidate();
      tell();
    }

    @Override protected void onDraw(Canvas c) {
      float w = getWidth() / 2f, m = dp(2), k = w * .5f, reach = w * .44f, x = w + padX * reach, y = w - padY * reach;
      boolean on = padX != 0 || padY != 0;
      // a hollow, darker towards its edge, and the disc in it
      paint.setStyle(Paint.Style.FILL);
      paint.setColor(0xFF000000);
      paint.setShader(new RadialGradient(w, w, w - m, new int[] {0x40303138, 0x59303138, 0x8C1C1D22}, new float[] {0, .7f, 1}, Shader.TileMode.CLAMP));
      c.drawCircle(w, w, w - m, paint);
      paint.setShader(null);
      paint.setStyle(Paint.Style.STROKE);
      paint.setStrokeWidth(dp(1.4f));
      paint.setColor(on ? alpha(MINT, 0xCC) : 0x59FFFFFF);
      c.drawCircle(w, w, w - m, paint);
      shape(c, x - k, y - k, 2 * k, 2 * k, k, on, MINT);
      paint.setStyle(Paint.Style.STROKE);
      paint.setStrokeWidth(dp(1.2f));
      paint.setColor(on ? 0x8CFFFFFF : 0x33FFFFFF); // the disc's dish
      c.drawCircle(x, y, k * .66f, paint);
    }
  }
}
