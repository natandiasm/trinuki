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
  private final boolean preparing; // the last steps of a preparation, on a page like its own
  private int seconds, enough, pieces;
  private int most, left = -1; // the shaders that run asked for: how many at first, and still to compile

  Loading(GameActivity owner, String name, String doing, String leave, boolean preparing, Runnable skip) {
    super(owner);
    Game found = null;
    for (Game j : Game.all(owner)) if (j.name.equals(name)) found = j;
    game = found;
    this.skip = skip;
    this.doing = doing;
    this.leave = leave;
    this.preparing = preparing;
    setClickable(true);
    setContentDescription(doing);
  }

  void progress(int ready, int all) {
    this.ready = ready;
    this.all = all;
  }

  /** The shaders are done: the game runs out of sight, its new code compiled. */
  void newCode(int seconds, int enough, int pieces) {
    this.seconds = seconds;
    this.enough = enough;
    this.pieces = pieces;
  }

  /** The game is over out of sight: the shaders it asked for compile. */
  void foundShaders(int left) {
    this.left = left;
    most = Math.max(most, left + 1);
  }

  // as PreparationPage has it
  private void drawPreparation(Canvas c) {
    float w = getWidth() / zoom, cutout = w * .36f, middle = (30 + cutout) / 2, wide = cutout - 60;
    if (game != null) GamePage.label(c, d, game, middle, 118, 230, wide);
    d.paragraph(c, enough > 0 ? "The game runs out of sight, so that it stops less when you play. Your saves are not touched." : "Keep the app open: this part stops when you leave it.",
        middle - wide / 2, 548, wide, 22, Art.GREY, false, Art.CENTERED, 4);
    RectF b = new RectF(cutout + 20, 90, w - 40, 616);
    d.tray(c, b);
    float e = b.left + 40, l = b.width() - 80;
    d.text(c, "Preparing the game", e, b.top + 62, 36, Art.INK, true, Art.LEFT, l);
    float y = 12 + PreparationPage.steps(c, d, e, b.top + 112, enough > 0 ? PreparationPage.NEW_CODE : PreparationPage.SHADERS, l);
    float part = left >= 0 ? 1 - left / (float) most : enough > 0 ? Math.min(1, seconds / (float) enough) : ready > 0 && all > 0 ? Math.min(1, ready / (float) all) : -1;
    if (part >= 0) shown = part < shown ? part : shown + (part - shown) * .2f;
    d.bar(c, new RectF(e, y, b.right - 40, y + 38), part < 0 ? -1 : shown, SystemClock.uptimeMillis() % 1600 / 1600f);
    String said = left >= 0 ? "New shaders: " + left + " left" : enough > 0 ? pieces == 0 ? "Looking for new code" : "New code: " + pieces + (pieces == 1 ? " piece" : " pieces") + " compiled"
        : ready > 0 ? "Compiling shaders: " + Math.min(ready, all) + " of " + all : "Getting ready…";
    d.text(c, said, e, y + 78, 27, Art.INK, true, Art.LEFT, l - 200);
    button.set(b.right - 40 - 170, y + 50, b.right - 40, y + 102);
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
    if (preparing) {
      drawPreparation(c);
      d.keycap(c, button, 18, held);
      d.text(c, leave, button.centerX(), button.centerY() + 9, 26, 0xFF0B7F59, true, Art.CENTERED, 0);
      postInvalidateDelayed(33);
      return;
    }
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
