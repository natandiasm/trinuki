package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

// How it works, in a few lines.
final class HelpPage extends Page {
  private static final String[][] POINTS = {
    {"1", "Add", "Pick a DS or 3DS game dumped from your own console: .nds, .3ds, .cci, .cxi, .cia, .3dsx or a .zip with one. The app makes a copy of it."},
    {"2", "Prepare", "This device translates the game and compiles a program of its own. Slow the first time; instant afterwards."},
    {"3", "Play", "Use the buttons on the screen or a gamepad. The bottom screen takes touches. Android's Back button lets you leave."},
    {"4", "If the game stops", "When it reaches code not translated yet, the app learns it, recompiles what changed and starts the game again. A DS game goes on, slower there, until prepared again."},
  };

  private final String version;

  HelpPage(MenuView t) {
    super(t);
    version = "Trinuki " + t.owner.version() + (t.owner.ponpoko() ? "  ·  Ponpoko graphics engine, based on picanative" : "");
  }

  @Override void build(float x0, float x1) {
    hints.add(new Hint('B', "Back", this::back));
    hints.add(new Hint('Y', "Console keys", t.owner::keys));
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    SettingsPage.heading(c, d, "Help", "", x0, x1);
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
    d.text(c, version, x0 + 62, 686, 23, Art.GREY, false, Art.LEFT, 0);
  }
}
