package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

import java.io.IOException;
import java.util.List;

// The settings: a game's own, or (no game) the ones every game starts from.
final class SettingsPage extends Page {
  static final float VALUE = 400; // the value's part of a row, with its two arrows
  private static final float HEIGHT = 78, STEP = 90;
  private final Game j;
  private Settings a;

  SettingsPage(MenuView t, Game j) {
    super(t);
    this.j = j;
  }

  @Override void arrive() { a = j == null ? Settings.shared(t.owner) : Settings.of(t.owner, j); }

  @Override void build(float x0, float x1) {
    float e = x0 + 40, f = x1 - 40;
    window = new RectF(e, 128, f, 540);
    List<Settings.Option> options = a.visibleOnes(j == null ? null : j.rom.ds);
    for (int i = 0; i < options.size(); ++i) {
      Settings.Option o = options.get(i);
      float y = window.top + 20 + i * STEP;
      Item it = new Item(new RectF(e + 26, y, f - 26, y + HEIGHT), label(o) + ": " + o.texts[a.index(o)], null, (c, r, focus, held) -> line(c, r, o, focus));
      it.scrolls = true;
      it.less = () -> change(o, -1);
      it.more = () -> change(o, 1);
      items.add(it);
    }
    limit = Math.max(0, 40 + options.size() * STEP - (STEP - HEIGHT) - window.height());
    hints.add(new Hint('A', "Change", () -> item().more.run()));
    hints.add(new Hint('B', "Back", this::back));
    if (a.hasOwn()) hints.add(new Hint('Y', j == null ? "Reset" : "Use shared", this::reset));
  }

  // among one game's settings, which console they are for goes without saying
  private String label(Settings.Option o) { return j != null ? o.name.replace(" (DS)", "") : o.name; }

  private void change(Settings.Option o, int step) {
    if (o.key.equals("pad")) {
      t.open(new ControllerPage(t));
      return;
    }
    try {
      a.change(o, step);
    } catch (IOException e) {
      Dialog.notice(t, "Could not save", String.valueOf(e.getMessage()));
    }
    rebuild();
    t.announceForAccessibility(item().name);
  }

  private void reset() {
    t.ask(new Dialog(t, j == null ? "Back to the defaults?" : "Use the shared settings?",
        j == null ? "The shared settings go back to their factory values." : "This game will follow the app's shared settings.")
        .button("Cancel", Art.GREY, null).button("Yes", Art.GREEN, () -> {
          try {
            a.reset();
          } catch (IOException e) {
            Dialog.notice(t, "Could not save", String.valueOf(e.getMessage()));
          }
          rebuild();
        }));
  }

  private void line(Canvas c, RectF r, Settings.Option o, boolean focus) {
    d.keycap(c, r, 22, false);
    boolean changed = a.ownValue(o);
    d.text(c, label(o), r.left + 30, r.centerY() + 10, 29, Art.INK, true, Art.LEFT, r.width() - VALUE - 40);
    RectF v = new RectF(r.right - VALUE + 60, r.top + 11, r.right - 66, r.bottom - 13);
    d.box(c, v, 14, focus ? 0xFFDDF8EC : 0xFFE9E9ED);
    d.text(c, o.texts[a.index(o)], v.centerX(), r.centerY() + 9, 26, changed ? 0xFF0B7F59 : Art.INK, true, Art.CENTERED, v.width() - 16);
    arrow(c, r.right - VALUE + 30, r.centerY() - 1, true);
    arrow(c, r.right - 34, r.centerY() - 1, false);
  }

  private void arrow(Canvas c, float x, float y, boolean leftSide) {
    c.save();
    if (leftSide) c.rotate(180, x, y);
    d.drawGlyph(c, Art.Glyph.PLAY, x, y, 34, 0xFF6F9FC4);
    c.restore();
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    heading(c, d, j == null ? "Shared settings" : "Settings", j == null ? "For every game" : j.rom.title, x0, x1);
    d.tray(c, window);
    c.save();
    c.clipRect(window.left + 3, window.top + 4, window.right - 3, window.bottom - 4);
    paintItems(c, true);
    c.restore();
    scrollBar(c, this);
    // what the chosen one does
    RectF b = new RectF(x0 + 40, 554, x1 - 40, 634);
    d.gradient(c, b, 22, 0xF5FFFFFF, 0xF0F1F1F5);
    Settings.Option o = a.visibleOnes(j == null ? null : j.rom.ds).get(focus);
    d.paragraph(c, o.over, b.left + 26, b.top + 11, b.width() - 52, 23, Art.INK, false, 0, 2);
    paintItems(c, false);
  }

  /** A page's title, under the status bar. */
  static void heading(Canvas c, Art d, String title, String under, float x0, float x1) {
    float w = d.text(c, title, x0 + 62, 106, 37, Art.INK, true, Art.LEFT, 0);
    d.text(c, under, x0 + 62 + w + 24, 105, 27, Art.GREY, false, Art.LEFT, x1 - x0 - w - 160);
  }

  static void scrollBar(Canvas c, Page p) {
    if (p.limit <= 0) return;
    float tall = p.window.height() - 48, part = p.window.height() / (p.window.height() + p.limit), y = p.window.top + 24 + tall * (1 - part) * p.scroll / p.limit;
    p.d.box(c, new RectF(p.window.right - 14, y, p.window.right - 7, y + tall * part), 4, 0xFF9FA0A8);
  }
}
