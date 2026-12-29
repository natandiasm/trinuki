package trinuki.menu;

import android.animation.ValueAnimator;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Insets;
import android.graphics.RectF;
import android.hardware.input.InputManager;
import android.os.BatteryManager;
import android.os.SystemClock;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SoundEffectConstants;
import android.view.VelocityTracker;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.WindowInsets;
import android.widget.OverScroller;

import java.util.Locale;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;

// The menu's one view: the pages, one over the other, drawn on a screen 720 high whatever the device's, and the touches,
// keys and gamepad's buttons given to the one in front.
final class MenuView extends View {
  final Art d = new Art();
  final MenuActivity owner;
  private final List<Page> stack = new ArrayList<>();
  Dialog dialog;                  // over the page, alone to answer
  Page.Item pressed;
  private Page.Hint pressedHint;
  float zoomLevel = 1, w = 1280, x0 = 0, x1 = 1280; // x0, x1: inside the notch and the rounded corners
  private Bitmap backdrop;
  private final OverScroller inertia;
  private VelocityTracker velocity;
  private float downX, downY, lastX, lastY;
  private boolean dragging;
  private boolean pad = Pads.connected() != null; // the buttons' letters are only for those who have them
  private final boolean animates = ValueAnimator.areAnimatorsEnabled();

  MenuView(MenuActivity owner) {
    super(owner);
    this.owner = owner;
    inertia = new OverScroller(owner);
    setFocusable(true);
    setFocusableInTouchMode(true);
    setDefaultFocusHighlightEnabled(false);
  }

  private final InputManager.InputDeviceListener pads = new InputManager.InputDeviceListener() {
    @Override public void onInputDeviceAdded(int id) { look(); }
    @Override public void onInputDeviceRemoved(int id) { look(); }
    @Override public void onInputDeviceChanged(int id) { look(); }
    private void look() {
      String name = Pads.connected();
      boolean before = pad;
      pad = name != null;
      if (pad != before) tell(pad ? "Controller connected" : "Controller disconnected", pad ? name + "  ·  buttons set automatically. Tap to change them" : "The buttons are on the screen in games");
      invalidate();
    }
  };

  @Override protected void onAttachedToWindow() {
    super.onAttachedToWindow();
    owner.getSystemService(InputManager.class).registerInputDeviceListener(pads, null);
  }

  @Override protected void onDetachedFromWindow() {
    owner.getSystemService(InputManager.class).unregisterInputDeviceListener(pads);
    super.onDetachedFromWindow();
  }

  @Override public boolean onGenericMotionEvent(MotionEvent e) {
    Page p = front();
    return p != null && p.motion(e) || super.onGenericMotionEvent(e);
  }

  // ---- a word at the top, for a few seconds ----

  private static final int SHOWN = 5000, SLIDE = 220;
  private final RectF word = new RectF();
  private String wordTitle, wordText;
  private long wordSince;

  private void tell(String title, String text) {
    wordTitle = title;
    wordText = text;
    wordSince = SystemClock.uptimeMillis();
    announceForAccessibility(Words.of(title));
    invalidate();
  }

  private void word(Canvas c) {
    long age = SystemClock.uptimeMillis() - wordSince;
    if (wordTitle == null || age > SHOWN) {
      wordTitle = null;
      word.setEmpty();
      return;
    }
    float in = animates ? Math.min(1, Math.min(age, SHOWN - age) / (float) SLIDE) : 1, wide = Math.min(760, x1 - x0 - 80);
    in = 1 - (1 - in) * (1 - in);
    float middle = (x0 + x1) / 2, y = 14 - (1 - in) * 120;
    word.set(middle - wide / 2, y, middle + wide / 2, y + 92);
    RectF shade = new RectF(word);
    shade.inset(-4, -4);
    d.box(c, shade, 30, 0x40000010);
    d.gradient(c, word, 26, 0xFFFDFDFE, 0xFFEDEDF1);
    d.edge(c, word, 26, 4, pad ? 0xFF3FEBAA : 0xFFB9BAC2);
    d.text(c, wordTitle, word.left + 34, word.top + 40, 29, Art.INK, true, Art.LEFT, wide - 68);
    d.text(c, wordText, word.left + 34, word.top + 72, 22, Art.GREY, false, Art.LEFT, wide - 68);
    if (animates && (age < SLIDE || age > SHOWN - SLIDE)) postInvalidateOnAnimation();
    else postInvalidateDelayed(Math.max(1, SHOWN - SLIDE - age));
  }

  // ---- the pages ----

  Page front() { return dialog != null ? dialog : page(); }
  Page page() { return stack.isEmpty() ? null : stack.get(stack.size() - 1); }

  void open(Page p) {
    dialog = null;
    stack.add(p);
    p.arrive();
    p.rebuild();
    say(p.item());
  }

  /** Back to the page below; the first one stays. */
  void exit() {
    dialog = null;
    if (stack.size() < 2) return;
    stack.remove(stack.size() - 1);
    page().arrive();
    page().rebuild();
  }

  /** Only the first page left, then these over it. */
  void replace(Page... p) {
    dialog = null;
    while (stack.size() > 1) stack.remove(stack.size() - 1);
    if (p.length == 0) page().arrive();
    for (Page single : p) open(single);
    page().rebuild();
  }

  void ask(Dialog q) {
    dialog = q;
    q.rebuild();
    announceForAccessibility(Words.of(q.title) + ". " + Words.of(q.text));
  }

  void closeDialog() {
    dialog = null;
    invalidate();
  }

  void rebuild() {
    if (page() != null) page().rebuild();
    if (dialog != null) dialog.rebuild();
  }

  // ---- drawing ----

  @Override protected void onSizeChanged(int lw, int lh, int a, int b) {
    if (lh <= 0 || lw <= 0) return;
    zoomLevel = lh / 720f;
    w = lw / zoomLevel;
    d.zoomLevel(zoomLevel);
    backdrop = d.backdrop(lw, lh);
    margins(getRootWindowInsets());
    rebuild();
  }

  @Override public WindowInsets onApplyWindowInsets(WindowInsets i) {
    margins(i);
    rebuild();
    return i;
  }

  private void margins(WindowInsets i) {
    x0 = 0;
    x1 = w;
    if (i == null || i.getDisplayCutout() == null) return;
    Insets s = i.getDisplayCutout().getSafeInsetLeft() + i.getDisplayCutout().getSafeInsetRight() > 0
        ? Insets.of(i.getDisplayCutout().getSafeInsetLeft(), 0, i.getDisplayCutout().getSafeInsetRight(), 0) : Insets.NONE;
    x0 = s.left / zoomLevel;
    x1 = w - s.right / zoomLevel;
  }

  private static final int BREATH = 1200;
  private long stirred;    // the player's last move
  private boolean stripe;  // one was drawn: it goes on moving

  /** 0..1 and back, twice after each of the player's moves: the cursor breathes, then rests. Nothing is redrawn then. */
  float pulse() {
    if (!breathes()) return 0;
    return .5f - .5f * (float) Math.cos((SystemClock.uptimeMillis() - stirred) / (double) BREATH * 2 * Math.PI);
  }

  private boolean breathes() { return animates && SystemClock.uptimeMillis() - stirred < 2 * BREATH; }

  /** 0..1 again and again: a stripe that goes by, while the length of the work is not known. */
  float stripe() {
    stripe = true;
    return SystemClock.uptimeMillis() % 1600 / 1600f;
  }

  @Override protected void onDraw(Canvas c) {
    Page p = page();
    if (p == null) return;
    stripe = false;
    scrollTo(p);
    if (backdrop != null) c.drawBitmap(backdrop, 0, 0, null);
    c.scale(zoomLevel, zoomLevel);
    statusBar(c);
    p.draw(c, w, x0, x1);
    hints(c, p);
    if (dialog != null) dialog.draw(c, w, x0, x1);
    word(c);
    if (stripe) postInvalidateDelayed(animates ? 66 : 500);
    else if (breathes()) postInvalidateDelayed(33);
  }

  private void scrollTo(Page p) {
    if (!inertia.isFinished()) {
      inertia.computeScrollOffset();
      p.scroll = p.target = p.sideways ? inertia.getCurrX() : inertia.getCurrY();
      postInvalidateOnAnimation();
    } else if (Math.abs(p.target - p.scroll) > .5f && !dragging) {
      p.scroll = animates ? p.scroll + (p.target - p.scroll) * .28f : p.target;
      postInvalidateOnAnimation();
    }
  }

  // the console's upper strip: the app's name, the free space, the date, the time, the battery
  private void statusBar(Canvas c) {
    float e = x0 + 24, f = x1 - 24;
    RectF r = new RectF(e, 9, e + 280, 51);
    d.gradient(c, r, 12, 0xFFE9EAEA, 0xFFDDDEDD);
    d.edge(c, r, 12, 2, 0xCCFFFFFF);
    d.text(c, "Trinuki", r.centerX(), 39, 27, DARK_GREY, true, Art.CENTERED, 0);
    d.drawGlyph(c, Art.Glyph.CARD, e + 318, 30, 36, Art.YELLOW);
    outline(c, freeSpace, e + 342, 40, 27, Art.LEFT);

    BatteryManager bat = owner.getSystemService(BatteryManager.class);
    d.battery(c, f - 68, 12, bat.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY), bat.isCharging());
    Date now = new Date();
    String day = new SimpleDateFormat(Words.of("M/d (EEE)"), Words.locale()).format(now);
    float x = f - 88;
    x -= outline(c, new SimpleDateFormat("HH:mm", Locale.ENGLISH).format(now), x, 41, 31, Art.RIGHT) + 26;
    outline(c, day, x, 41, 28, Art.RIGHT);
  }

  private static final int DARK_GREY = 0xFF55565E;
  String freeSpace = "";

  private float outline(Canvas c, String s, float x, float y, float sizeText, int side) {
    return d.text(c, s, x, y, sizeText, Art.INK, true, side, 0);
  }

  // the buttons at the bottom right, in the tab the console's upper screen has there
  private void hints(Canvas c, Page p) {
    float x = x1 - 26, y = 678;
    for (Page.Hint q : p.hints) x -= wide(q);
    if (x == x1 - 26) return;
    RectF tab = new RectF(x - 30, 640, w + 40, 760);
    d.box(c, tab, 34, 0x8CF6F6FB);
    d.edge(c, tab, 34, 2, 0x99FFFFFF);
    x = x1 - 26;
    for (Page.Hint q : p.hints) {
      float l = wide(q);
      if (l == 0) {
        q.r.setEmpty();
        continue;
      }
      q.r.set(x - l, 636, x, 720);
      if (q == pressedHint) d.box(c, new RectF(x - l + 6, 646, x - 6, 714), 20, 0x3318B884);
      if (!pad || q.button == ' ') {
        d.text(c, q.text, x - l / 2, y + 9, 26, Art.INK, true, Art.CENTERED, 0);
        x -= l;
        continue;
      }
      float cx = x - l + 38;
      RectF b = new RectF(cx - 18, y - 18, cx + 18, y + 18);
      d.box(c, b, 18, 0xFFF9F9FB);
      d.edge(c, b, 18, 3.5f, 0xFF5B5C64);
      d.text(c, String.valueOf(q.button), cx, y + 9, 25, 0xFF5B5C64, true, Art.CENTERED, 0);
      d.text(c, q.text, cx + 28, y + 9, 26, Art.INK, true, Art.LEFT, 0);
      x -= l;
    }
  }

  private float wide(Page.Hint q) {
    if (!pad || q.button == ' ') return q.padOnly ? 0 : d.measure(q.text, 26, true) + 60;
    return 38 + 28 + d.measure(q.text, 26, true) + 20;
  }

  // ---- touch ----

  @Override public boolean onTouchEvent(MotionEvent e) {
    stirred = SystemClock.uptimeMillis();
    Page p = front();
    if (p == null) return false;
    float x = e.getX() / zoomLevel, y = e.getY() / zoomLevel;
    if (e.getActionMasked() == MotionEvent.ACTION_DOWN && word.contains(x, y)) { // (the rest of this touch finds nothing pressed)
      wordTitle = null;
      word.setEmpty();
      release();
      if (pad && dialog == null && !(p instanceof ControllerPage)) open(new ControllerPage(this));
      return true;
    }
    switch (e.getActionMasked()) {
      case MotionEvent.ACTION_DOWN:
        inertia.forceFinished(true);
        p.target = p.scroll;
        velocity = VelocityTracker.obtain();
        velocity.addMovement(e);
        downX = lastX = x;
        downY = lastY = y;
        dragging = false;
        pressed = item(p, x, y);
        pressedHint = pressed == null ? hint(p, x, y) : null;
        invalidate();
        return true;
      case MotionEvent.ACTION_MOVE:
        if (velocity != null) velocity.addMovement(e);
        float moved = p.sideways ? x - downX : y - downY, slack = ViewConfiguration.get(owner).getScaledTouchSlop() / zoomLevel;
        if (!dragging && Math.abs(moved) > slack && p.limit > 0 && p.window != null && p.window.contains(downX, downY)) {
          dragging = true;
          pressed = null;
        } else if (!dragging && Math.hypot(x - downX, y - downY) > slack * 3) {
          pressed = null;
          pressedHint = null;
        }
        if (dragging) p.scroll = p.target = Math.max(0, Math.min(p.limit, p.scroll - (p.sideways ? x - lastX : y - lastY)));
        lastX = x;
        lastY = y;
        invalidate();
        return true;
      case MotionEvent.ACTION_UP:
        Page.Item i = pressed;
        Page.Hint q = pressedHint;
        if (dragging && velocity != null) {
          velocity.addMovement(e);
          velocity.computeCurrentVelocity(1000);
          int v = (int) (-(p.sideways ? velocity.getXVelocity() : velocity.getYVelocity()) / zoomLevel), max = (int) p.limit;
          if (p.sideways) inertia.fling((int) p.scroll, 0, v, 0, 0, max, 0, 0);
          else inertia.fling(0, (int) p.scroll, 0, v, 0, 0, 0, max);
        }
        release();
        if (i != null) tap(p, i, x);
        else if (q != null) {
          playSoundEffect(SoundEffectConstants.CLICK);
          q.does.run();
        } else if (!dragging && p == dialog && !dialog.box.contains(x, y)) dialog.back();
        dragging = false;
        return true;
      case MotionEvent.ACTION_CANCEL:
        release();
        dragging = false;
        return true;
      default:
        return true;
    }
  }

  private void release() {
    pressed = null;
    pressedHint = null;
    if (velocity != null) velocity.recycle();
    velocity = null;
    invalidate();
  }

  private void tap(Page p, Page.Item i, float x) {
    boolean already = p.item() == i;
    p.focus = Math.max(0, p.items.indexOf(i));
    playSoundEffect(SoundEffectConstants.CLICK);
    if (i.less != null && x < i.r.right && x > i.r.right - SettingsPage.VALUE) { // the value's two arrows
      (x < i.r.right - SettingsPage.VALUE / 2 ? i.less : i.more).run();
      return;
    }
    if (i.less != null || i.does == null || i.twoTaps && !already) {
      say(i);
      invalidate();
      return;
    }
    i.does.run();
  }

  private Page.Item item(Page p, float x, float y) {
    for (int n = p.items.size() - 1; n >= 0; --n) {
      Page.Item i = p.items.get(n);
      if (i.scrolls && p.window != null && !p.window.contains(x, y)) continue;
      RectF r = p.onScreen(i);
      r.inset(-6, -6);
      if (r.contains(x, y)) return i;
    }
    return null;
  }

  private static Page.Hint hint(Page p, float x, float y) {
    for (Page.Hint q : p.hints) if (q.r.contains(x, y)) return q;
    return null;
  }

  // ---- keys and the gamepad (a stick's moves reach a view as the arrows' keys) ----

  @Override public boolean onKeyDown(int keycap, KeyEvent e) {
    Page p = front();
    if (p == null) return super.onKeyDown(keycap, e);
    if (p.key(keycap, e)) return true;
    stirred = SystemClock.uptimeMillis();
    inertia.forceFinished(true);
    switch (keycap) {
      case KeyEvent.KEYCODE_DPAD_LEFT: move(p, -1, 0); return true;
      case KeyEvent.KEYCODE_DPAD_RIGHT: move(p, 1, 0); return true;
      case KeyEvent.KEYCODE_DPAD_UP: move(p, 0, -1); return true;
      case KeyEvent.KEYCODE_DPAD_DOWN: move(p, 0, 1); return true;
      default: break;
    }
    char button;
    switch (keycap) {
      case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER: case KeyEvent.KEYCODE_NUMPAD_ENTER: case KeyEvent.KEYCODE_SPACE:
        button = 'A'; break;
      case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_BACK: case KeyEvent.KEYCODE_ESCAPE:
        button = 'B'; break;
      case KeyEvent.KEYCODE_BUTTON_X: case KeyEvent.KEYCODE_X: button = 'X'; break;
      case KeyEvent.KEYCODE_BUTTON_Y: case KeyEvent.KEYCODE_Y: button = 'Y'; break;
      default: return super.onKeyDown(keycap, e);
    }
    if (e.getRepeatCount() > 0) return true;
    playSoundEffect(SoundEffectConstants.CLICK);
    if (button == 'B') {
      p.back();
      return true;
    }
    Page.Item i = p.item();
    if (button == 'A' && i != null) {
      if (i.more != null) i.more.run();
      else if (i.does != null) i.does.run();
      return true;
    }
    for (Page.Hint q : p.hints) if (q.button == button) { q.does.run(); break; }
    return true;
  }

  private void move(Page p, int dx, int dy) {
    Page.Item from = p.item();
    if (from == null) return;
    if (dx != 0 && from.less != null) {
      (dx < 0 ? from.less : from.more).run();
      return;
    }
    RectF a = p.onScreen(from);
    Page.Item best = null;
    float smallest = Float.MAX_VALUE;
    for (Page.Item i : p.items) {
      if (i == from) continue;
      RectF b = p.onScreen(i);
      float front = dx != 0 ? (b.centerX() - a.centerX()) * dx : (b.centerY() - a.centerY()) * dy;
      float gap = dx > 0 ? b.left - a.right : dx < 0 ? a.left - b.right : dy > 0 ? b.top - a.bottom : a.top - b.bottom;
      if (front <= 1 || gap < -Math.min(dx != 0 ? a.width() : a.height(), dx != 0 ? b.width() : b.height()) / 2) continue;
      float side = dx != 0 ? Math.max(0, Math.max(b.top - a.bottom, a.top - b.bottom)) : Math.max(0, Math.max(b.left - a.right, a.left - b.right));
      float tilted = dx != 0 ? Math.abs(b.centerY() - a.centerY()) : Math.abs(b.centerX() - a.centerX());
      float cost = Math.max(0, gap) + side * 4 + tilted * .3f;
      if (cost < smallest) {
        smallest = cost;
        best = i;
      }
    }
    if (best == null) return;
    playSoundEffect(dx < 0 ? SoundEffectConstants.NAVIGATION_LEFT : dx > 0 ? SoundEffectConstants.NAVIGATION_RIGHT : dy < 0 ? SoundEffectConstants.NAVIGATION_UP : SoundEffectConstants.NAVIGATION_DOWN);
    p.focus = p.items.indexOf(best);
    p.show(best);
    say(best);
    invalidate();
  }

  private void say(Page.Item i) {
    if (i == null) return;
    setContentDescription(Words.aloud(i.name));
    announceForAccessibility(Words.aloud(i.name));
  }
}
