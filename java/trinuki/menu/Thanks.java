package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;
import android.os.SystemClock;

// Once, after the first real game session: well played, and how to help the project if one wants to. A gold star over the
// panel, confetti falling around it for a few seconds; nothing asked again afterwards.
final class Thanks extends Dialog {
  static final String DONATE = "https://buymeacoffee.com/natandiasm", REPOSITORY = "https://github.com/natandiasm/trinuki";
  private static final long FALLS = 3200; // ms
  private static final int[] COLORS = {Art.GREEN, Art.ORANGE, Art.BLUE, Art.PURPLE, 0xFFF2C230, 0xFFE8505B};
  private final long since = SystemClock.uptimeMillis();

  private final boolean party; // after the first game session; else asked for from Help

  Thanks(MenuView t, boolean party) {
    super(t, party ? "Well played!" : "Support Trinuki", party
        ? "You just played a 3DS game turned into a native app, right on your phone. Trinuki is free and made in spare time: "
          + "if you like it, a coffee or a star on GitHub helps it keep going. No pressure, and thank you for playing!"
        : "Trinuki is free, open source and made in spare time. If it is useful to you, a coffee or a star on GitHub helps it keep going.");
    this.party = party;
    lead = 96;
    list();
    button("Buy me a coffee", 0xFFD9661C, Art.Glyph.HEART, () -> t.owner.web(DONATE));
    button("Star it on GitHub", Art.INK, Art.Glyph.STAR, () -> t.owner.web(REPOSITORY));
    button(party ? "Maybe later" : "Close", Art.GREY, null);
  }

  @Override void decorate(Canvas c) {
    float age = party ? Math.min(1, (SystemClock.uptimeMillis() - since) / (float) FALLS) : 1, cx = box.centerX(), cy = box.top + 70;
    // the confetti: thrown up from the star, then falling, spinning, fading out
    for (int i = 0; i < 34; ++i) {
      double seed = Math.sin(i * 12.9898) * 43758.5453;
      float r = (float) (seed - Math.floor(seed)), q = (float) ((seed * 7.31) - Math.floor(seed * 7.31));
      float vx = (r - .5f) * 700, vy = -260 - q * 260, t2 = age * 1.6f;
      float x = cx + vx * t2, y = cy + vy * t2 + 520 * t2 * t2;
      if (y > box.bottom - 20 || x < box.left + 10 || x > box.right - 10) continue;
      int color = COLORS[i % COLORS.length], alpha = (int) (255 * (1 - age));
      if (alpha <= 0) continue;
      c.save();
      c.rotate(age * 720 * (r - .5f) + i * 37, x, y);
      d.box(c, new RectF(x - 7, y - 3.5f, x + 7, y + 3.5f), 2, (alpha << 24) | (color & 0xFFFFFF));
      c.restore();
    }
    // the star, a little larger at first, and the small ones beside it
    float grow = 1 + .25f * (float) Math.max(0, Math.cos(age * Math.PI * 1.5)) * (1 - age), side = 92 * grow;
    if (!party) {
      d.badge(c, Art.Glyph.HEART, cx, cy, 92, 0xFFE8505B);
      return;
    }
    d.badge(c, Art.Glyph.STAR, cx, cy, side, 0xFFF2B01E);
    d.drawGlyph(c, Art.Glyph.STAR, cx - 92, cy + 14, 30, 0xFFF2C230);
    d.drawGlyph(c, Art.Glyph.STAR, cx + 94, cy - 6, 38, 0xFFF2C230);
    d.drawGlyph(c, Art.Glyph.HEART, cx + 62, cy + 40, 22, 0xFFE8505B);
    if (age < 1) t.postInvalidateOnAnimation();
  }
}
