package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;
import android.os.SystemClock;
import android.view.KeyEvent;
import android.view.MotionEvent;

import java.io.IOException;

// Which of the gamepad's buttons does each of the console's, for every game: chosen by pressing it.
final class ControllerPage extends Page {
  private int[] map;
  private int learning = -1; // the console's button waiting for one
  private boolean all;       // then the next one
  private long since;        // the press that opened it is not an answer; one button is not taken for two

  ControllerPage(MenuView t) { super(t); }

  @Override void arrive() { map = Pads.read(Settings.shared(t.owner).raw("pad")); }

  @Override void build(float x0, float x1) {
    float left = x0 + 66, wide = (x1 - x0 - 132 - 24) / 2;
    for (int i = 0; i < Pads.NAMES.length; ++i) {
      int which = i;
      float x = left + (i % 2) * (wide + 24), y = 146 + i / 2 * 78;
      items.add(new Item(new RectF(x, y, x + wide, y + 68), Pads.NAMES[i] + ": " + Pads.PLACES[map[i]], () -> learn(which, false), (c, r, focus, held) -> {
        d.keycap(c, r, 20, held);
        d.text(c, Pads.NAMES[which], r.left + 28, r.centerY() + 10, 29, Art.INK, true, Art.LEFT, 0);
        boolean asked = learning == which;
        RectF v = new RectF(r.right - r.width() * .58f, r.top + 9, r.right - 14, r.bottom - 11);
        d.box(c, v, 14, asked ? 0xFFFFE3C4 : 0xFFE9E9ED);
        d.text(c, asked ? "Press a button…" : Pads.PLACES[map[which]], v.centerX(), r.centerY() + 8, 23, asked ? 0xFFB25A00 : map[which] == which ? Art.INK : 0xFF0B7F59, true, Art.CENTERED, v.width() - 16);
      }));
    }
    if (learning >= 0) {
      hints.add(new Hint(' ', "Stop", this::back, false));
      return;
    }
    hints.add(new Hint('A', "Change", () -> item().does.run()));
    hints.add(new Hint('B', "Back", this::back));
    hints.add(new Hint('X', "Set all", () -> learn(0, true)));
    if (!Pads.write(map).isEmpty()) hints.add(new Hint('Y', "Reset", () -> { map = Pads.read(""); keep(); rebuild(); }));
  }

  private void learn(int console, boolean all) {
    if (Pads.connected() == null) {
      Dialog.notice(t, "No gamepad found", "Connect it by Bluetooth or cable, then try again.");
      return;
    }
    learning = focus = console;
    this.all = all;
    since = SystemClock.uptimeMillis();
    rebuild();
  }

  private void taken(int pad) {
    if (pad < 0 || SystemClock.uptimeMillis() - since < 350) return;
    Pads.give(map, learning, pad);
    keep();
    since = SystemClock.uptimeMillis();
    learning = all && learning + 1 < Pads.NAMES.length ? learning + 1 : -1;
    if (learning >= 0) focus = learning;
    rebuild();
  }

  private void keep() {
    try {
      Settings.shared(t.owner).put("pad", Pads.write(map));
    } catch (IOException e) {
      Dialog.notice(t, "Could not save", String.valueOf(e.getMessage()));
    }
  }

  @Override boolean key(int keycode, KeyEvent e) {
    if (learning < 0) return false;
    if (keycode == KeyEvent.KEYCODE_BACK || keycode == KeyEvent.KEYCODE_ESCAPE) return false;
    if (e.getRepeatCount() == 0) taken(Pads.of(keycode));
    return true;
  }

  @Override boolean motion(MotionEvent e) {
    if (learning < 0) return false;
    taken(Pads.of(e));
    return true;
  }

  @Override void back() {
    if (learning < 0) super.back();
    else {
      learning = -1;
      rebuild();
    }
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    String pad = Pads.connected();
    SettingsPage.heading(c, d, "Controller", pad == null ? "No gamepad connected" : pad, x0, x1);
    d.tray(c, new RectF(x0 + 40, 128, x1 - 40, 548));
    paintItems(c, false);
    RectF b = new RectF(x0 + 40, 560, x1 - 40, 634);
    d.gradient(c, b, 22, 0xF5FFFFFF, 0xF0F1F1F5);
    d.paragraph(c, learning >= 0 ? "Press the button of your gamepad that should be the console's " + Pads.NAMES[learning] + "."
        : "The console's buttons and the gamepad's that do them, for every game. The sticks and the D-pad stay as they are.",
        b.left + 26, b.top + 20, b.width() - 52, 23, Art.INK, false, 0, 1);
  }
}
