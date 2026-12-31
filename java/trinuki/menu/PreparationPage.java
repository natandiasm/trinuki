package trinuki.menu;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.graphics.Canvas;
import android.graphics.RectF;

// The work under way: a ROM copied in, or a game prepared. It goes on when the page is left.
final class PreparationPage extends Page {
  private Work ta = Work.current();
  private Game j;

  PreparationPage(MenuView t) { super(t); }

  @Override void arrive() {
    ta = Work.current();
    if (ta != null && ta.game != null) for (Game one : Game.all(t.owner)) if (one.name.equals(ta.game)) j = one;
  }

  @Override void back() {
    if (ta != null && ta.ended) Work.dismiss();
    t.exit();
  }

  @Override void moved() {
    if (ta != null && ta.ended && ta.error != null && items.isEmpty()) rebuild();
  }

  @Override void build(float x0, float x1) {
    if (ta == null) return;
    if (ta.ended) {
      if (ta.kind == Work.Kind.PREPARE) {
        hints.add(new Hint('A', "Try again", this::again, false));
        hints.add(new Hint('Y', "Copy details", this::copyLog));
      }
    } else {
      hints.add(new Hint('X', "Cancel", this::stopWork));
    }
    hints.add(new Hint('B', "Back", this::back));
    if (ta.ended && ta.kind == Work.Kind.PREPARE) {
      float l = 330;
      items.add(new Item(new RectF(x1 - 74 - l, 520, x1 - 74, 594), "Try again", this::again, (c, r, f, a) -> {
        d.keycap(c, r, 22, a);
        d.text(c, "Try again", r.centerX(), r.centerY() + 10, 29, 0xFF0B7F59, true, Art.CENTERED, 0);
      }));
    }
  }

  private void again() {
    if (j == null) return;
    t.exit();
    t.owner.prepare(j);
  }

  private void copyLog() {
    t.owner.getSystemService(ClipboardManager.class).setPrimaryClip(ClipData.newPlainText("Trinuki", String.join("\n", ta.lastLines(200))));
    Dialog.notice(t, "Copied", "The end of the log is on the clipboard. All of it is in preparation.log.");
  }

  private void stopWork() {
    boolean copying = ta.kind == Work.Kind.IMPORT;
    t.ask(new Dialog(t, copying ? "Cancel the copy?" : "Cancel the preparation?",
        copying ? "The game will not be added." : "What was already compiled is kept for next time.")
        .button("Continue", 0xFF0B7F59, null).button("Cancel", Art.RED, ta::stopWork));
  }

  static final int SHADERS = 4, NEW_CODE = 5;

  /** The steps of a preparation, now at the one of that number; where they end. */
  static float steps(Canvas c, Art d, float x, float y, int phase, float wide) { return steps(c, d, x, y, phase, wide, false); }

  private static float steps(Canvas c, Art d, float x, float y, int phase, float wide, boolean ds) {
    String[] steps = ds ? new String[] {"Unpack the tools", "Translate the DS code", "Compile for this device", "Link the module", "Finish"} : new String[] {"Unpack the tools", "Translate the 3DS code", "Compile for this device", "Link the module", "Compile the shaders", "Find new code", "Finish"};
    for (int i = 0; i < steps.length; ++i, y += 37) {
      boolean finished = i < phase, now = i == phase;
      RectF o = new RectF(x, y - 16, x + 32, y + 16);
      d.box(c, o, 16, finished ? Art.GREEN : now ? Art.ORANGE : 0xFFC2BFBA);
      if (finished) d.drawGlyph(c, Art.Glyph.CHECK, o.centerX(), o.centerY(), 25, 0xFFFFFFFF);
      else d.text(c, String.valueOf(i + 1), o.centerX(), y + 8, 21, 0xFFFFFFFF, true, Art.CENTERED, 0);
      d.text(c, steps[i], x + 50, y + 9, 26, now || finished ? Art.INK : 0xFF7E7C78, now, Art.LEFT, wide - 60);
    }
    return y;
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    if (ta == null) return;
    boolean copying = ta.kind == Work.Kind.IMPORT, failed = ta.ended && ta.error != null;
    float cutout = x0 + (x1 - x0) * .36f, middle = (x0 + 30 + cutout) / 2, wide = cutout - x0 - 60;
    if (j != null) GamePage.label(c, d, j, middle, 118, 230, wide);
    else {
      RectF q = new RectF(middle - 115, 118, middle + 115, 348);
      d.keycap(c, q, 34, false);
      q.inset(34, 34);
      d.stamp(c, Art.Glyph.CARD, q, Art.ORANGE);
      d.paragraph(c, ta.title, middle - wide / 2, 376, wide, 32, Art.INK, true, Art.CENTERED, 3);
    }
    if (!ta.ended)
      d.paragraph(c, copying ? "You can leave the app: the copy goes on." : "You can leave the app: the preparation goes on, with its progress in the notifications.",
          middle - wide / 2, 548, wide, 22, Art.GREY, false, Art.CENTERED, 3);

    RectF b = new RectF(cutout + 20, 90, x1 - 40, 616);
    d.tray(c, b);
    float e = b.left + 40, l = b.width() - 80;
    if (failed) {
      d.drawGlyph(c, Art.Glyph.FAILURE, e + 24, b.top + 50, 54, Art.RED);
      d.text(c, copying ? "The ROM was not added" : "The preparation stopped", e + 66, b.top + 62, 35, Art.INK, true, Art.LEFT, l - 66);
      float tall = d.paragraph(c, ta.error, e, b.top + 92, l, 26, Art.INK, false, 0, 6);
      if (copying) return;
      RectF m = new RectF(e, b.top + 104 + tall, b.right - 40, 506);
      d.box(c, m, 14, 0xFFF7F6F4);
      d.edge(c, m, 14, 2, 0xFFC6C3BD);
      int lines = (int) ((m.height() - 20) / 25);
      String[] tail = ta.lastLines(lines);
      for (int i = 0; i < tail.length; ++i) d.text(c, tail[i], m.left + 16, m.top + 30 + i * 25, 19, 0xFF4C4D55, false, Art.LEFT, m.width() - 32);
      paintItems(c, false);
      return;
    }
    d.text(c, copying ? "Adding the game" : ta.after != null ? "Learning new code" : "Preparing the game", e, b.top + 62, 36, Art.INK, true, Art.LEFT, l);
    float y = b.top + 112;
    if (!copying) {
      // the module's last touches are part of its linking; the shaders and the new code come once this work ended (Loading)
      y = steps(c, d, e, y, ta.ended ? 4 : Math.min(ta.phase.ordinal() - 1, 3), l, j != null && j.rom.ds);
      y += 12;
    } else y = b.top + 220;
    d.bar(c, new RectF(e, y, b.right - 40, y + 38), ta.part(), ta.part() < 0 ? t.stripe() : 0);
    d.text(c, ta.ended ? "Done" : Texts.status(ta), e, y + 78, 27, Art.INK, true, Art.LEFT, l);
    String[] last = ta.lastLines(1);
    if (!copying && last.length > 0) d.text(c, last[0], e, y + 110, 20, Art.GREY, false, Art.LEFT, l);
    paintItems(c, false);
  }
}
