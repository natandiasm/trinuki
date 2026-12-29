package trinuki.menu;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.RectF;
import android.os.SystemClock;
import android.view.MotionEvent;
import android.view.View;

// Over the game until its first picture, while the shaders of its earlier runs are loaded (or with no game after them): the menu's own look, the
// game's icon, how far it is, and a way to play without waiting.
final class Loading extends View {
  private final Art d = new Art();
  private final Game game; // null: not found, no icon then
  private final Runnable skip;
  private final String doing, leave;
  private final RectF button = new RectF();
  private Bitmap wall;
  private float zoom = 1, shown;
  private int ready, all;
  private boolean held;

  Loading(GameActivity owner, String name, String doing, String leave, Runnable skip) {
    super(owner);
    Game found = null;
    for (Game j : Game.all(owner)) if (j.name.equals(name)) found = j;
    game = found;
    this.skip = skip;
    this.doing = doing;
    this.leave = leave;
    setClickable(true);
    setContentDescription(doing);
  }

  void progress(int ready, int all) {
    this.ready = ready;
    this.all = all;
  }

  @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) {
    if (w <= 0 || h <= 0) return;
    zoom = Math.min(h / 720f, w / 900f);
    d.zoomLevel(zoom);
    wall = d.backdrop(w, h);
  }

  @Override protected void onDraw(Canvas c) {
    if (wall == null) return;
    c.drawBitmap(wall, 0, 0, null);
    c.scale(zoom, zoom);
    float x = getWidth() / zoom / 2, y = getHeight() / zoom / 2;
    RectF card = new RectF(x - 400, y - 190, x + 400, y + 190);
    d.keycap(c, card, 40, false);
    float left = card.left + 48;
    if (game != null) {
      d.icon(c, game, new RectF(left, card.top + 48, left + 144, card.top + 192));
      left += 144 + 36;
    }
    float wide = card.right - 48 - left;
    d.text(c, game == null ? "Loading" : game.rom.title, left, card.top + 100, 42, Art.INK, true, Art.LEFT, wide);
    d.text(c, doing, left, card.top + 150, 28, Art.GREY, false, Art.LEFT, wide);
    float part = all > 0 ? Math.min(1, ready / (float) all) : 0;
    shown += (part - shown) * .2f;
    RectF bar = new RectF(card.left + 48, card.top + 232, card.right - 48, card.top + 270);
    d.bar(c, bar, ready > 0 ? shown : -1, SystemClock.uptimeMillis() % 1600 / 1600f);
    d.text(c, ready > 0 ? Math.min(ready, all) + " of " + all : "Getting ready…", bar.left + 4, card.top + 320, 26, Art.GREY, false, Art.LEFT, 0);
    button.set(card.right - 48 - 190, card.top + 286, card.right - 48, card.top + 346);
    d.keycap(c, button, 18, held);
    d.text(c, leave, button.centerX(), button.centerY() + 9, 27, 0xFF0B7F59, true, Art.CENTERED, 0);
    postInvalidateDelayed(33);
  }

  @Override public boolean onTouchEvent(MotionEvent e) { // all of them: none is for the game under it
    boolean on = button.contains(e.getX() / zoom, e.getY() / zoom);
    if (e.getAction() == MotionEvent.ACTION_DOWN) held = on;
    else if (e.getAction() == MotionEvent.ACTION_CANCEL) held = false;
    else if (e.getAction() == MotionEvent.ACTION_UP) {
      if (held && on) skip.run();
      held = false;
    }
    return true;
  }
}
