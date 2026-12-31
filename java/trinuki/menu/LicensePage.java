package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;
import android.text.Layout;
import android.text.StaticLayout;
import android.text.TextPaint;
import android.view.KeyEvent;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;

// One license's full text, from the APK's assets/licenses, scrolled by touch or with the gamepad.
final class LicensePage extends Page {
  private final String name, license, text;
  private StaticLayout laid;
  private float laidFor = -1;

  LicensePage(MenuView t, String name, String license, String file) {
    super(t);
    this.name = name;
    this.license = license;
    String s;
    try (InputStream in = t.owner.getAssets().open("licenses/" + file)) {
      ByteArrayOutputStream out = new ByteArrayOutputStream();
      byte[] b = new byte[8192];
      for (int n; (n = in.read(b)) > 0;) out.write(b, 0, n);
      s = out.toString(StandardCharsets.UTF_8.name());
    } catch (IOException e) {
      s = "The text could not be read: " + e.getMessage();
    }
    text = s.replace("\r\n", "\n").replace("\t", "    ");
  }

  @Override void build(float x0, float x1) {
    window = new RectF(x0 + 40, 128, x1 - 40, 640);
    float wide = window.width() - 70;
    if (laid == null || laidFor != wide) {
      TextPaint tp = new TextPaint(android.graphics.Paint.ANTI_ALIAS_FLAG);
      tp.setTextSize(19);
      tp.setColor(Art.INK);
      tp.setTypeface(android.graphics.Typeface.MONOSPACE);
      laid = StaticLayout.Builder.obtain(text, 0, text.length(), tp, (int) wide).setAlignment(Layout.Alignment.ALIGN_NORMAL).setLineSpacing(0, 1.1f).build();
      laidFor = wide;
    }
    limit = Math.max(0, laid.getHeight() + 44 - window.height());
    hints.add(new Hint('B', "Back", this::back));
  }

  @Override boolean key(int keycode, KeyEvent e) {
    if (e.getAction() != KeyEvent.ACTION_DOWN) return false;
    float step = keycode == KeyEvent.KEYCODE_DPAD_DOWN ? 90 : keycode == KeyEvent.KEYCODE_DPAD_UP ? -90
        : keycode == KeyEvent.KEYCODE_BUTTON_R1 || keycode == KeyEvent.KEYCODE_PAGE_DOWN ? window.height() - 60
        : keycode == KeyEvent.KEYCODE_BUTTON_L1 || keycode == KeyEvent.KEYCODE_PAGE_UP ? 60 - window.height() : 0;
    if (step == 0) return false;
    target = Math.max(0, Math.min(limit, target + step));
    t.invalidate();
    return true;
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    SettingsPage.heading(c, d, name, license, x0, x1);
    d.tray(c, window);
    c.save();
    c.clipRect(window.left + 3, window.top + 4, window.right - 3, window.bottom - 4);
    c.translate(window.left + 35, window.top + 22 - scroll);
    laid.draw(c);
    c.restore();
    SettingsPage.scrollBar(c, this);
  }
}
