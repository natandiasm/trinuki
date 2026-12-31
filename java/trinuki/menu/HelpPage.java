package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

// How it works, in a few lines.
final class HelpPage extends Page {
  private static final String[][] POINTS = {
    {"1", "Add", "Pick a DS or 3DS game dumped from your own console: .nds, .3ds, .cci, .cxi, .cia, .3dsx or a .zip with one. The app makes a copy of it."},
    {"2", "Prepare", "This device translates the game and compiles a program of its own. Slow the first time; instant afterwards."},
    {"3", "Play", "Use the buttons on the screen or a gamepad. The bottom screen takes touches. Android's Back button lets you leave."},
    {"4", "If the game stops", "At code not translated yet, the app learns it, rebuilds and restarts the game. A DS game only slows down there."},
  };

  private final String version;

  HelpPage(MenuView t) {
    super(t);
    version = "Trinuki " + t.owner.version() + (t.owner.ponpoko() ? "  ·  Ponpoko graphics engine, based on picanative" : "");
  }

  @Override void build(float x0, float x1) {
    button(new RectF(x0 + 40, 640, x0 + 340, 706), "Support Trinuki", Art.Glyph.HEART, 0xFFE8505B, () -> t.ask(new Thanks(t, false)));
    button(new RectF(x0 + 356, 640, x0 + 676, 706), "Licenses and credits", Art.Glyph.PAGE, Art.BLUE, () -> t.open(new Credits(t)));
    hints.add(new Hint('A', "Select", () -> { if (item() != null) item().does.run(); }));
    hints.add(new Hint('B', "Back", this::back));
    hints.add(new Hint('Y', "Console keys", t.owner::keys));
  }

  private void button(RectF r, String name, Art.Glyph glyph, int color, Runnable does) {
    items.add(new Item(r, name, does, (c, q, focus, held) -> {
      d.keycap(c, q, 22, held);
      d.drawGlyph(c, glyph, q.left + 36, q.centerY(), 34, color);
      d.text(c, name, q.left + 64, q.centerY() + 9, 25, Art.INK, true, Art.LEFT, q.width() - 80);
    }));
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    SettingsPage.heading(c, d, "Help", version, x0, x1);
    RectF b = new RectF(x0 + 40, 128, x1 - 40, 620);
    d.tray(c, b);
    for (int i = 0; i < POINTS.length; ++i) {
      RectF r = new RectF(b.left + 26, b.top + 20 + i * 115, b.right - 26, b.top + 20 + i * 115 + 102);
      d.keycap(c, r, 24, false);
      RectF n = new RectF(r.left + 22, r.top + 18, r.left + 84, r.top + 80);
      d.box(c, n, 14, new int[] {Art.GREEN, Art.ORANGE, Art.BLUE, Art.PURPLE}[i]);
      d.text(c, POINTS[i][0], n.centerX(), n.centerY() + 13, 38, 0xFFFFFFFF, true, Art.CENTERED, 0);
      d.text(c, POINTS[i][1], r.left + 108, r.top + 34, 28, Art.INK, true, Art.LEFT, 0);
      d.paragraph(c, POINTS[i][2], r.left + 108, r.top + 41, r.width() - 130, 22, Art.GREY, false, 0, 2);
    }
    paintItems(c, false);
  }
}
