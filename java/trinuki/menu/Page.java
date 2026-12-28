package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

import java.util.ArrayList;
import java.util.List;

// A page of the menu: what can be chosen in it, where the cursor is, and its drawing. MenuView feeds it touches and keys.
abstract class Page {
  interface Painter { void paint(Canvas c, RectF r, boolean focus, boolean pressed); }

  static final class Item {
    final RectF r;
    final String name;       // said to a screen reader
    final Runnable does;      // null: only looked at
    final Painter painter;
    Runnable less, more;    // left and right, for a setting
    boolean scrolls;            // moves with the page's scrolling
    boolean twoTaps;      // a touch chooses it, a second one opens it (the games)

    Item(RectF r, String name, Runnable does, Painter painter) {
      this.r = r;
      this.name = name;
      this.does = does;
      this.painter = painter;
    }
  }

  static final class Hint { // a button and what it does, at the bottom; touched too
    final char button;
    final String text;
    final Runnable does;
    final boolean padOnly;   // what a tap on the item does already: only told to those with a gamepad
    final RectF r = new RectF();
    Hint(char button, String text, Runnable does) { this(button, text, does, button == 'A'); }
    Hint(char button, String text, Runnable does, boolean padOnly) {
      this.padOnly = padOnly;
      this.button = button;
      this.text = text;
      this.does = does;
    }
  }

  final MenuView t;
  final Art d;
  final List<Item> items = new ArrayList<>();
  final List<Hint> hints = new ArrayList<>(); // the first at the right
  int focus;
  RectF window;               // where the scrolling items show
  boolean sideways;            // scrolls sideways
  float scroll, target, limit;

  Page(MenuView t) {
    this.t = t;
    this.d = t.d;
  }

  /** The items made again for this width (and what they show looked up). */
  abstract void build(float x0, float x1);
  abstract void draw(Canvas c, float w, float x0, float x1);
  /** The page comes to the front, the first time or again. */
  void arrive() {}
  /** The work in the background moved on. */
  void moved() {}
  void back() { t.exit(); }
  /** A key or a stick for the page itself, before the menu's own use of it; true: taken. */
  boolean key(int keycode, android.view.KeyEvent e) { return false; }
  boolean motion(android.view.MotionEvent e) { return false; }
  boolean frame() { return true; } // the wall and the status bar drawn behind

  final void rebuild() {
    items.clear();
    hints.clear();
    limit = 0;
    build(t.x0, t.x1);
    focus = Math.max(0, Math.min(focus, items.size() - 1));
    target = Math.max(0, Math.min(target, limit));
    scroll = Math.max(0, Math.min(scroll, limit));
    t.invalidate();
  }

  final RectF onScreen(Item i) {
    RectF r = new RectF(i.r);
    if (i.scrolls) r.offset(sideways ? -scroll : 0, sideways ? 0 : -scroll);
    return r;
  }

  final void show(Item i) { // scrolled until the item is whole in the window
    if (!i.scrolls || window == null) return;
    float a = sideways ? i.r.left - window.left : i.r.top - window.top, b = sideways ? i.r.right - window.right : i.r.bottom - window.bottom, slack = 24;
    if (target > a - slack) target = a - slack;
    if (target < b + slack) target = b + slack;
    target = Math.max(0, Math.min(target, limit));
  }

  final void paintItems(Canvas c, boolean scrollers) {
    Item marked = null;
    for (int i = 0; i < items.size(); ++i) {
      Item it = items.get(i);
      if (it.scrolls != scrollers) continue;
      RectF r = onScreen(it);
      if (scrollers && window != null && (r.right < window.left - 30 || r.left > window.right + 30 || r.bottom < window.top - 30 || r.top > window.bottom + 30)) continue;
      it.painter.paint(c, r, i == focus, t.pressed == it);
      if (i == focus) marked = it;
    }
    if (marked != null) d.mark(c, onScreen(marked), t.pulse());
  }

  final Item item() { return items.isEmpty() ? null : items.get(focus); }
}
