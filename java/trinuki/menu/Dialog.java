package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

import java.util.ArrayList;
import java.util.List;

// A question over the page: a white panel, its text, its buttons (two side by side, more one under the other).
class Dialog extends Page {
  final String title, text;
  final RectF box = new RectF();
  private final List<String> names = new ArrayList<>();
  private final List<Runnable> actions = new ArrayList<>();
  private final List<Integer> colors = new ArrayList<>();
  private final List<Art.Glyph> glyphs = new ArrayList<>();
  float lead;              // room above the title, for what decorate() draws
  private boolean vertical;

  Dialog(MenuView t, String title, String text) {
    super(t);
    this.title = title;
    this.text = text;
  }

  Dialog button(String name, int color, Runnable does) { return button(name, color, null, does); }

  Dialog button(String name, int color, Art.Glyph glyph, Runnable does) {
    glyphs.add(glyph);
    names.add(name);
    colors.add(color);
    actions.add(does);
    return this;
  }

  Dialog list() {
    vertical = true;
    return this;
  }

  /** The cursor on that button at first: a question that destroys starts on the way out. */
  Dialog begin(int button) {
    focus = button;
    return this;
  }

  static void notice(MenuView t, String title, String text) { t.ask(new Dialog(t, title, text).button("OK", Art.INK, null)); }

  @Override void back() { t.closeDialog(); }

  /** A touch beside the panel. */
  void beside() { back(); }

  @Override void build(float x0, float x1) {
    float middle = (x0 + x1) / 2, wide = vertical ? 700 : 800, inner = wide - 96;
    float textTall = text.isEmpty() ? 0 : d.paragraph(null, text, 0, 0, inner, 27, 0, false, 0, 10) + 14;
    int n = names.size();
    float buttons = vertical ? n * 88 : 88, tall = lead + 104 + textTall + buttons + 26;
    box.set(middle - wide / 2, 360 - tall / 2, middle + wide / 2, 360 + tall / 2);
    float y = box.top + lead + 104 + textTall;
    for (int i = 0; i < n; ++i) {
      float l = vertical ? inner : (inner - 24 * (n - 1)) / n;
      RectF r = vertical ? new RectF(middle - inner / 2, y + i * 88, middle + inner / 2, y + i * 88 + 74)
          : new RectF(middle - inner / 2 + i * (l + 24), y, middle - inner / 2 + i * (l + 24) + l, y + 76);
      String name = names.get(i);
      int color = colors.get(i);
      Runnable does = actions.get(i);
      Art.Glyph glyph = glyphs.get(i);
      items.add(new Item(r, name, () -> {
        t.closeDialog();
        if (does != null) does.run();
      }, (c, q, f, held) -> {
        d.keycap(c, q, 22, held);
        if (glyph == null) {
          d.text(c, name, q.centerX(), q.centerY() + 10, 29, color, true, Art.CENTERED, q.width() - 30);
          return;
        }
        float across = d.measure(name, 29, true), x = q.centerX() - (across + 46) / 2;
        d.drawGlyph(c, glyph, x + 17, q.centerY(), 34, color);
        d.text(c, name, x + 46, q.centerY() + 10, 29, color, true, Art.LEFT, q.width() - 90);
      }));
    }
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    d.box(c, new RectF(0, 0, w, 720), 0, 0x8C32333E);
    RectF b = new RectF(box);
    b.inset(-5, -5);
    d.box(c, b, 41, 0x40000010);
    d.gradient(c, box, 36, 0xFFFDFDFE, 0xFFEAEAEF);
    decorate(c);
    d.text(c, title, box.centerX(), box.top + lead + 66, 35, Art.INK, true, Art.CENTERED, box.width() - 70);
    if (!text.isEmpty()) d.paragraph(c, text, box.left + 48, box.top + lead + 92, box.width() - 96, 27, Art.GREY, false, Art.CENTERED, 10);
    paintItems(c, false);
  }

  /** Drawn on the panel before its title, in the room `lead` leaves. */
  void decorate(Canvas c) {}
}
