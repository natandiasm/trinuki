package trinuki.menu;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.hardware.input.InputManager;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.Toast;

import java.util.ArrayList;
import java.util.List;

// The console's buttons over the game, for a phone without a gamepad. Each group is a view of its own, straight in the
// window: the fingers outside them still reach the game's touch screen, even while others hold a button.
final class TouchControls implements InputManager.InputDeviceListener {
  // picanative/api.h, PN_*
  private static final int A = 1, B = 1 << 1, SELECT = 1 << 2, START = 1 << 3, RIGHT = 1 << 4, LEFT = 1 << 5, UP = 1 << 6,
      DOWN = 1 << 7, R = 1 << 8, L = 1 << 9, KEY_X = 1 << 10, KEY_Y = 1 << 11;

  /** What the player holds, for the host (patches/ctrnative-touch-controls.patch): PN_* bits, the circle pad, -1 to 1. */
  private static native void hold(int buttons, float x, float y);

  private final Activity activity;
  private final InputManager devices;
  private final boolean always;
  private final float size, seen;
  private final List<Group> groups = new ArrayList<>();
  private float padX, padY;
  private int held;
  private String pad = Pads.connected();

  /** choice: "auto" (none while a gamepad is there) or "on". size, seen: 1 as they are, less for smaller and fainter ones. */
  TouchControls(Activity activity, String choice, float size, float seen) {
    this.activity = activity;
    this.size = size;
    this.seen = seen;
    always = choice.equals("on");
    devices = activity.getSystemService(InputManager.class);
    int bottom = Gravity.BOTTOM, left = Gravity.START, right = Gravity.END;
    add(new CirclePad(activity), 132, 132, bottom | left, 22, 20);
    add(new Cross(activity), 108, 108, bottom | left, 34, 166);
    add(new Diamond(activity), 164, 164, bottom | right, 18, 20);
    add(new Key(activity, "L", L), 92, 44, Gravity.TOP | left, 22, 44);
    add(new Key(activity, "R", R), 92, 44, Gravity.TOP | right, 22, 44);
    add(new Key(activity, "SELECT", SELECT), 72, 32, bottom | Gravity.CENTER_HORIZONTAL, -44, 8);
    add(new Key(activity, "START", START), 72, 32, bottom | Gravity.CENTER_HORIZONTAL, 44, 8);
    devices.registerInputDeviceListener(this, null);
    show();
  }

  void close() { devices.unregisterInputDeviceListener(this); }

  private int dp(float n) { return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, n, activity.getResources().getDisplayMetrics())); }

  private void add(Group g, int w, int h, int gravity, int x, int y) {
    // small screens: the two groups on the left would meet
    float fit = Math.min(1, activity.getResources().getConfiguration().smallestScreenWidthDp / 360f) * size;
    FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(dp(w * fit), dp(h * fit), gravity);
    if ((gravity & Gravity.HORIZONTAL_GRAVITY_MASK) == Gravity.CENTER_HORIZONTAL) p.setMargins(x > 0 ? dp(2 * x) : 0, 0, x < 0 ? dp(-2 * x) : 0, dp(y));
    else p.setMargins(dp(x * fit), dp(y * fit), dp(x * fit), dp(y * fit));
    g.setAlpha(seen);
    groups.add(g);
    activity.addContentView(g, p);
  }

  private void show() {
    boolean shown = always || pad == null;
    for (Group g : groups) {
      if (!shown) g.release();
      g.setVisibility(shown ? View.VISIBLE : View.GONE);
    }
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
      hold(all, padX, padY);
    } catch (UnsatisfiedLinkError e) { // the engine is not loaded yet
      android.util.Log.w("Trinuki", "touch controls: " + e.getMessage());
    }
  }

  private abstract class Group extends View {
    final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    int down;

    Group(Context c) {
      super(c);
      paint.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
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

    @Override public boolean onTouchEvent(MotionEvent e) {
      if (e.getActionMasked() == MotionEvent.ACTION_DOWN && !covers(e.getX(), e.getY())) return false;
      switch (e.getActionMasked()) {
        case MotionEvent.ACTION_DOWN: case MotionEvent.ACTION_POINTER_DOWN: case MotionEvent.ACTION_MOVE: moved(e, -1); break;
        case MotionEvent.ACTION_POINTER_UP: moved(e, e.getActionIndex()); break;
        case MotionEvent.ACTION_UP: case MotionEvent.ACTION_CANCEL: release(); break;
        default: break;
      }
      return true;
    }

    void shape(Canvas c, float x, float y, float w, float h, float round, boolean on, String text, float size) {
      paint.setStyle(Paint.Style.FILL);
      paint.setColor(on ? 0xB33FEBAA : 0x66303138);
      c.drawRoundRect(x, y, x + w, y + h, round, round, paint);
      paint.setStyle(Paint.Style.STROKE);
      paint.setStrokeWidth(dp(1.5f));
      paint.setColor(0xA6FFFFFF);
      c.drawRoundRect(x, y, x + w, y + h, round, round, paint);
      if (text == null) return;
      paint.setStyle(Paint.Style.FILL);
      paint.setColor(0xF2FFFFFF);
      paint.setTextSize(size);
      c.drawText(text, x + w / 2, y + h / 2 - (paint.ascent() + paint.descent()) / 2, paint);
    }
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
      float m = dp(1);
      shape(c, m, m, getWidth() - 2 * m, getHeight() - 2 * m, getHeight() / 2f, down != 0, name, dp((name.length() > 1 ? 12 : 18) * size));
    }
  }

  // A, B, X, Y where the console has them. A finger between two holds both: run and jump with one thumb.
  private final class Diamond extends Group {
    private final int[] bits = {A, B, KEY_X, KEY_Y};
    private final String[] names = {"A", "B", "X", "Y"};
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
      float w = getWidth() / 2f, r = w * .34f;
      for (int i = 0; i < 4; ++i)
        shape(c, w + dx[i] * w * .64f - r, w + dy[i] * w * .64f - r, 2 * r, 2 * r, r, (down & bits[i]) != 0, names[i], r);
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
      float w = getWidth(), a = w / 3, m = dp(1), round = dp(5);
      shape(c, a, m, a, a - m, round, (down & UP) != 0, null, 0);
      shape(c, a, 2 * a, a, a - m, round, (down & DOWN) != 0, null, 0);
      shape(c, m, a, a - m, a, round, (down & LEFT) != 0, null, 0);
      shape(c, 2 * a, a, a - m, a, round, (down & RIGHT) != 0, null, 0);
    }
  }

  private final class CirclePad extends Group {
    CirclePad(Context c) {
      super(c);
      setContentDescription("Circle pad");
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
      float w = getWidth() / 2f, m = dp(1), k = w * .5f, reach = w * .46f;
      shape(c, m, m, 2 * (w - m), 2 * (w - m), w, false, null, 0);
      shape(c, w + padX * reach - k, w - padY * reach - k, 2 * k, 2 * k, k, padX != 0 || padY != 0, null, 0);
    }
  }
}
