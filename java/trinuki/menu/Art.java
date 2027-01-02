package trinuki.menu;

import android.graphics.Bitmap;
import android.graphics.BlurMaskFilter;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.text.Layout;
import android.text.StaticLayout;
import android.text.TextPaint;
import android.text.TextUtils;

import java.util.Locale;
import java.util.HashMap;
import java.util.Map;

// The look: a light grey, glossy console menu, all drawn here. Units: the screen is 720 high (MenuView scales).
final class Art {
  static final int INK = 0xFF3A3B42, GREY = 0xFF62636C, GREEN = 0xFF18B884, ORANGE = 0xFFF0861A, BLUE = 0xFF2E8BEA,
      YELLOW = 0xFFDDB400, SLATE = 0xFF7C8494, RED = 0xFFDB4A3F, PURPLE = 0xFF8A63D2, MARK = 0xFF3FEBAA, MARK_EDGE = 0xFF22C98C, ICON = 0xFF86A3CC;

  private static final Typeface NORMAL = Typeface.create("sans-serif", Typeface.NORMAL), MEDIUM = Typeface.create("sans-serif-medium", Typeface.NORMAL);
  private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
  private final TextPaint tp = new TextPaint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
  private final Path path = new Path();
  private final RectF r = new RectF();
  private final Map<String, Bitmap> readyOnes = new HashMap<>(); // the shapes with soft shadows, drawn once per size
  private float zoomLevel = 1;

  void zoomLevel(float e) {
    if (e == zoomLevel) return;
    zoomLevel = e;
    readyOnes.clear();
  }

  // ---- text ----

  static final int LEFT = 0, CENTERED = 1, RIGHT = 2;

  /** One line, its baseline at y, cut with … past the width (0: no limit). Returns its width. */
  float text(Canvas c, String s, float x, float y, float sizeText, int color, boolean bold, int side, float wide) {
    tp.setTypeface(bold ? MEDIUM : NORMAL);
    tp.setTextSize(sizeText);
    tp.setColor(color);
    if (wide > 0) s = TextUtils.ellipsize(s, tp, wide, TextUtils.TruncateAt.END).toString();
    float w = tp.measureText(s);
    c.drawText(s, x - (side == CENTERED ? w / 2 : side == RIGHT ? w : 0), y, tp);
    return w;
  }

  float measure(String s, float sizeText, boolean bold) {
    tp.setTypeface(bold ? MEDIUM : NORMAL);
    tp.setTextSize(sizeText);
    return tp.measureText(s);
  }

  /** Several lines from the top y; returns the height. */
  float paragraph(Canvas c, String s, float x, float y, float wide, float sizeText, int color, boolean bold, int side, int lines) {
    tp.setTypeface(bold ? MEDIUM : NORMAL);
    tp.setTextSize(sizeText);
    tp.setColor(color);
    StaticLayout l = StaticLayout.Builder.obtain(s, 0, s.length(), tp, (int) wide).setLineSpacing(0, 1.12f)
        .setAlignment(side == CENTERED ? Layout.Alignment.ALIGN_CENTER : Layout.Alignment.ALIGN_NORMAL)
        .setMaxLines(lines).setEllipsize(TextUtils.TruncateAt.END).build();
    if (c != null) {
      c.save();
      c.translate(x, y);
      l.draw(c);
      c.restore();
    }
    return l.getHeight();
  }

  // ---- shapes ----

  void box(Canvas c, RectF q, float radius, int color) {
    p.setStyle(Paint.Style.FILL);
    p.setColor(color);
    c.drawRoundRect(q, radius, radius, p);
  }

  void gradient(Canvas c, RectF q, float radius, int up, int down) {
    p.setStyle(Paint.Style.FILL);
    p.setColor(0xFFFFFFFF);
    p.setShader(new LinearGradient(0, q.top, 0, q.bottom, up, down, Shader.TileMode.CLAMP));
    c.drawRoundRect(q, radius, radius, p);
    p.setShader(null);
  }

  void edge(Canvas c, RectF q, float radius, float thickness, int color) {
    p.setStyle(Paint.Style.STROKE);
    p.setStrokeWidth(thickness);
    p.setColor(color);
    c.drawRoundRect(q, radius, radius, p);
    p.setStyle(Paint.Style.FILL);
  }

  private void shadow(Canvas c, RectF q, float radius, float goesDown, float blur, int color) {
    p.setMaskFilter(new BlurMaskFilter(blur, BlurMaskFilter.Blur.NORMAL));
    c.save();
    c.translate(0, goesDown);
    box(c, q, radius, color);
    c.restore();
    p.setMaskFilter(null);
  }

  private interface Artwork { void at(Canvas c, RectF q); }

  // a shape with its soft shadow (which only a bitmap's canvas draws), kept at the screen's own pixels
  private void ready(Canvas c, String name, RectF q, float slack, Artwork d) {
    String key = name + Math.round(q.width() * 4) + "x" + Math.round(q.height() * 4);
    Bitmap b = readyOnes.get(key);
    if (b == null) {
      if (readyOnes.size() > 60) readyOnes.clear();
      b = Bitmap.createBitmap((int) Math.ceil((q.width() + 2 * slack) * zoomLevel), (int) Math.ceil((q.height() + 2 * slack) * zoomLevel), Bitmap.Config.ARGB_8888);
      Canvas k = new Canvas(b);
      k.scale(zoomLevel, zoomLevel);
      d.at(k, new RectF(slack, slack, slack + q.width(), slack + q.height()));
      readyOnes.put(key, b);
    }
    r.set(q.left - slack, q.top - slack, q.left - slack + b.getWidth() / zoomLevel, q.top - slack + b.getHeight() / zoomLevel);
    p.setColor(0xFFFFFFFF); // (its transparency would be the picture's)
    c.drawBitmap(b, null, r, p);
  }

  /** The wall behind everything: pale rounded blocks in rows that open towards the edges. */
  Bitmap backdrop(int wide, int heightNow) {
    Bitmap b = Bitmap.createBitmap(wide, heightNow, Bitmap.Config.ARGB_8888);
    Canvas c = new Canvas(b);
    float s = heightNow / 720f, w = wide / s;
    c.scale(s, s);
    gradient(c, new RectF(0, 0, w, 720), 0, 0xFFF3F3F7, 0xFFCFCFDC);
    for (int line = -1; line < 5; ++line)
      for (int i = -8; i <= 8; ++i) {
        float far = Math.abs(i) / 6f, cx = w / 2 + i * 178 * (1 + far * .16f), side = 138 + 26 * far, cy = 96 + line * 176 + (line - 1.5f) * far * 16;
        c.save();
        c.translate(cx, cy);
        c.skew(0, i * .012f * (line < 2 ? 1 : -1));
        float dx = i <= 0 ? 12 : -12;
        r.set(-side / 2 + dx, -side / 2 + 11, side / 2 + dx, side / 2 + 11);
        gradient(c, new RectF(r), 26, 0x38FFFFFF, 0x1CFFFFFF);
        r.set(-side / 2, -side / 2, side / 2, side / 2);
        gradient(c, new RectF(r), 26, 0x70FFFFFF, 0x30FFFFFF);
        c.restore();
      }
    return b;
  }

  /** The beige tray the tiles lie in. */
  void tray(Canvas c, RectF q) {
    ready(c, "tray", q, 26, (k, z) -> {
      shadow(k, z, 34, 5, 8, 0x55000020);
      box(k, z, 34, 0xFFF6F4F0);
      RectF d = new RectF(z.left + 2, z.top + 3, z.right - 2, z.bottom - 3);
      gradient(k, d, 32, 0xFFDAD6D0, 0xFFE0DDD7);
      edge(k, new RectF(z.left + 1, z.top + 1, z.right - 1, z.bottom - 1), 33, 1.5f, 0x30685F50);
    });
  }

  /** A glossy white key: the tiles, the rows, the buttons. */
  void keycap(Canvas c, RectF q, float radius, boolean pressedItem) {
    ready(c, (pressedItem ? "keycapHeld" : "keycap") + radius, q, 16, (k, z) -> {
      float heightNow = Math.max(3, Math.min(z.height() * .035f, 8));
      if (!pressedItem) shadow(k, z, radius, heightNow + 1, 5, 0x60000010);
      box(k, z, radius, 0xFF9B9B9F); // its thickness, seen below
      RectF face = new RectF(z.left + 1, z.top, z.right - 1, z.bottom - heightNow * .5f);
      box(k, face, radius, 0xFFFFFFFF);
      face.inset(2.5f, 2.5f);
      gradient(k, face, radius - 2.5f, pressedItem ? 0xFFE6E6E9 : 0xFFFCFCFD, pressedItem ? 0xFFEDEDEF : 0xFFF3F3F4);
      if (!pressedItem) { // the lower edge turns away from the light
        k.save();
        k.clipRect(face.left, face.bottom - Math.min(30, z.height() * .16f), face.right, face.bottom);
        RectF foot = new RectF(face.left, face.bottom - Math.min(30, z.height() * .16f) - 2 * radius, face.right, face.bottom);
        Path so = new Path();
        so.addRoundRect(face, radius - 2.5f, radius - 2.5f, Path.Direction.CW);
        k.clipPath(so);
        p.setShader(new LinearGradient(0, face.bottom - Math.min(30, z.height() * .16f), 0, face.bottom, 0x00D8D8DC, 0xFFDCDCE0, Shader.TileMode.CLAMP));
        k.drawRect(foot, p);
        p.setShader(null);
        k.restore();
      }
    });
  }

  /** An empty place of the tray. */
  void emptySlot(Canvas c, RectF q, float radius) {
    ready(c, "emptySlot", q, 4, (k, z) -> {
      box(k, z, radius * .55f, 0xFFCBC9C7);
      RectF d = new RectF(z);
      d.inset(3, 3);
      box(k, d, radius * .5f, 0xFFD4D2D0);
      d.set(z);
      d.inset(z.width() * .15f, z.width() * .15f);
      edge(k, d, 12, z.width() * .03f, 0xFFBBB9B8);
      box(k, d, 11, 0xFFD8D6D4);
    });
  }

  /** The place chosen: four green corners around it. */
  void mark(Canvas c, RectF q, float pulse) {
    float outside = 9 + 3 * pulse;
    r.set(q.left - outside, q.top - outside, q.right + outside, q.bottom + outside);
    float longPress = Math.min(56, r.height() * .36f), thick = Math.min(19, longPress * .36f), curve = Math.min(34, longPress * .62f), inner = curve * .5f;
    path.rewind();
    path.moveTo(0, longPress);
    path.lineTo(0, curve);
    path.quadTo(0, 0, curve, 0);
    path.lineTo(longPress, 0);
    path.lineTo(longPress - thick * .9f, thick);
    path.lineTo(thick + inner, thick);
    path.quadTo(thick, thick, thick, thick + inner);
    path.lineTo(thick, longPress - thick * .9f);
    path.close();
    float[] corners = {r.left, r.top, 1, 1, r.right, r.top, -1, 1, r.left, r.bottom, 1, -1, r.right, r.bottom, -1, -1};
    p.setStrokeJoin(Paint.Join.ROUND);
    for (int i = 0; i < 16; i += 4) {
      c.save();
      c.translate(corners[i], corners[i + 1]);
      c.scale(corners[i + 2], corners[i + 3]);
      p.setStyle(Paint.Style.STROKE);
      for (int glow = 0; glow < 4; ++glow) {
        p.setStrokeWidth(17 - 4 * glow);
        p.setColor(0x1C4CF5B4);
        c.drawPath(path, p);
      }
      p.setStyle(Paint.Style.FILL);
      p.setColor(MARK);
      c.drawPath(path, p);
      p.setStyle(Paint.Style.STROKE);
      p.setStrokeWidth(2.5f);
      p.setColor(MARK_EDGE);
      c.drawPath(path, p);
      p.setStyle(Paint.Style.FILL);
      c.restore();
    }
  }

  /** A game's own icon on its tile, or its first letters when it has none. */
  void icon(Canvas c, Game j, RectF q) {
    r.set(q);
    r.inset(-2, -2);
    box(c, r, 11, 0xFFD9D9DE);
    if (j.rom.icon == null) {
      gradient(c, q, 9, 0xFF6FB3F2, 0xFF2E7BD6);
      String s = j.rom.title.substring(0, Math.min(2, j.rom.title.length())).toUpperCase(Locale.ENGLISH);
      text(c, s, q.centerX(), q.centerY() + q.height() * .16f, q.height() * .44f, 0xFFFFFFFF, true, CENTERED, 0);
      return;
    }
    c.save();
    Path so = new Path();
    so.addRoundRect(q, 9, 9, Path.Direction.CW);
    c.clipPath(so);
    p.setColor(0xFFFFFFFF);
    c.drawBitmap(j.rom.icon, null, q, p);
    c.restore();
  }

  /** The console a game is for, on a tag whose left middle is there: DS blue, 3DS red. */
  void console(Canvas c, Game j, float x, float y, float tall) {
    String s = j.rom.console();
    float wide = measure(s, tall * .66f, true) + tall * .8f;
    RectF q = new RectF(x, y - tall / 2, x + wide, y + tall / 2);
    box(c, q, tall * .36f, 0xFFFFFFFF);
    q.inset(tall * .08f, tall * .08f);
    box(c, q, tall * .3f, j.rom.ds ? 0xFF2468B4 : 0xFFC93A3A);
    text(c, s, q.centerX(), y + tall * .235f, tall * .66f, 0xFFFFFFFF, true, CENTERED, 0);
  }

  /** A bar that fills; share under 0: a stripe going by (momento). */
  void bar(Canvas c, RectF q, float part, float moment) {
    float radius = q.height() / 2;
    box(c, q, radius, 0xFFB9B8BC);
    RectF d = new RectF(q);
    d.inset(3, 3);
    box(c, d, radius - 3, 0xFFE4E3E6);
    float w = d.width();
    if (part >= 0) {
      if (part < .005f) return;
      d.right = d.left + Math.max(d.height(), w * part);
    } else {
      float x = d.left + (w + w * .3f) * moment - w * .3f;
      d.set(Math.max(d.left, x), d.top, Math.min(d.right, x + w * .3f), d.bottom);
      if (d.width() < d.height()) return;
    }
    gradient(c, d, radius - 3, 0xFF62F2BC, 0xFF1FC78B);
  }

  // ---- the small drawings: in a square of 100, centred on (cx, cy) ----

  enum Glyph { PLUS, CARD, HELP, HOUSE, FEWER_TILES, MORE_TILES, PLAY, GEAR, EXIT, ENTER, TRASH, WRENCH, SHORTCUT, CHECK, PLAIN_HOUSE, FAILURE, CLOCK, HEART, STAR, PAGE, CLOUD }

  void drawGlyph(Canvas c, Glyph f, float cx, float cy, float side, int color) {
    c.save();
    c.translate(cx - side / 2, cy - side / 2);
    c.scale(side / 100, side / 100);
    p.setColor(color);
    p.setStyle(Paint.Style.FILL);
    p.setStrokeCap(Paint.Cap.ROUND);
    p.setStrokeJoin(Paint.Join.ROUND);
    p.setStrokeWidth(11);
    path.rewind();
    switch (f) {
      case PLUS:
        c.drawRoundRect(41, 14, 59, 86, 7, 7, p);
        c.drawRoundRect(14, 41, 86, 59, 7, 7, p);
        break;
      case CARD: // a memory card with its label
        path.addRoundRect(20, 10, 80, 90, 9, 9, Path.Direction.CW);
        clipping(c, () -> { c.drawRoundRect(30, 48, 70, 80, 5, 5, p); for (int i = 0; i < 4; ++i) c.drawRoundRect(30 + i * 11, 18, 36 + i * 11, 36, 2, 2, p); });
        break;
      case HELP:
        p.setStyle(Paint.Style.STROKE);
        path.moveTo(32, 36);
        path.cubicTo(32, 8, 70, 10, 69, 35);
        path.cubicTo(68, 50, 50, 48, 50, 64);
        c.drawPath(path, p);
        p.setStyle(Paint.Style.FILL);
        c.drawCircle(50, 84, 7.5f, p);
        break;
      case HOUSE:
      case PLAIN_HOUSE:
        path.moveTo(50, 8);
        path.lineTo(92, 46);
        path.lineTo(79, 46);
        path.lineTo(79, 82);
        path.lineTo(21, 82);
        path.lineTo(21, 46);
        path.lineTo(8, 46);
        path.close();
        c.drawPath(path, p);
        p.setColor(0xFFF4F4F6);
        c.drawRoundRect(40, 52, 60, 82, 3, 3, p);
        if (f == Glyph.HOUSE) { // and the wrench over it
          c.save();
          c.translate(56, 48);
          c.scale(.52f, .52f);
          p.setStyle(Paint.Style.STROKE);
          p.setStrokeWidth(18);
          key();
          c.drawPath(path, p);
          p.setStyle(Paint.Style.FILL_AND_STROKE);
          p.setStrokeWidth(1);
          p.setColor(color);
          c.drawPath(path, p);
          c.restore();
        }
        break;
      case FEWER_TILES:
        c.drawRoundRect(18, 18, 82, 82, 14, 14, p);
        break;
      case MORE_TILES:
        for (int i = 0; i < 4; ++i) c.drawRoundRect(16 + i % 2 * 38, 16 + i / 2 * 38, 46 + i % 2 * 38, 46 + i / 2 * 38, 8, 8, p);
        break;
      case PLAY:
        p.setStyle(Paint.Style.FILL_AND_STROKE);
        path.moveTo(32, 22);
        path.lineTo(78, 50);
        path.lineTo(32, 78);
        path.close();
        c.drawPath(path, p);
        break;
      case GEAR:
        for (int i = 0; i < 8; ++i) {
          c.save();
          c.rotate(i * 45, 50, 50);
          c.drawRoundRect(41, 6, 59, 30, 5, 5, p);
          c.restore();
        }
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(18);
        c.drawCircle(50, 50, 24, p);
        break;
      case EXIT:
      case ENTER:
        p.setStyle(Paint.Style.STROKE);
        path.moveTo(18, 60);
        path.lineTo(18, 84);
        path.lineTo(82, 84);
        path.lineTo(82, 60);
        path.moveTo(50, 14);
        path.lineTo(50, 62);
        if (f == Glyph.EXIT) {
          path.moveTo(30, 33);
          path.lineTo(50, 13);
          path.lineTo(70, 33);
        } else {
          path.moveTo(30, 43);
          path.lineTo(50, 63);
          path.lineTo(70, 43);
        }
        c.drawPath(path, p);
        break;
      case TRASH:
        c.drawRoundRect(16, 20, 84, 31, 5, 5, p);
        c.drawRoundRect(38, 9, 62, 24, 5, 5, p);
        path.moveTo(23, 37);
        path.lineTo(77, 37);
        path.lineTo(71, 90);
        path.lineTo(29, 90);
        path.close();
        clipping(c, () -> { c.drawRoundRect(39, 46, 46, 80, 3, 3, p); c.drawRoundRect(54, 46, 61, 80, 3, 3, p); });
        break;
      case WRENCH:
        key();
        c.drawPath(path, p);
        break;
      case SHORTCUT: // a tile, and an arrow out of it
        p.setStyle(Paint.Style.STROKE);
        path.moveTo(48, 20);
        path.lineTo(20, 20);
        path.lineTo(20, 80);
        path.lineTo(80, 80);
        path.lineTo(80, 52);
        path.moveTo(50, 50);
        path.lineTo(82, 18);
        path.moveTo(62, 16);
        path.lineTo(84, 16);
        path.lineTo(84, 38);
        c.drawPath(path, p);
        break;
      case CHECK:
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(15);
        path.moveTo(20, 54);
        path.lineTo(42, 75);
        path.lineTo(80, 28);
        c.drawPath(path, p);
        break;
      case FAILURE:
        path.moveTo(50, 12);
        path.lineTo(92, 86);
        path.lineTo(8, 86);
        path.close();
        p.setStyle(Paint.Style.FILL_AND_STROKE);
        c.drawPath(path, p);
        p.setStyle(Paint.Style.FILL);
        p.setColor(0xFFFFFFFF);
        c.drawRoundRect(45, 36, 55, 64, 5, 5, p);
        c.drawCircle(50, 75, 6, p);
        break;
      case CLOCK:
        p.setStyle(Paint.Style.STROKE);
        c.drawCircle(50, 50, 36, p);
        path.moveTo(50, 28);
        path.lineTo(50, 52);
        path.lineTo(66, 60);
        c.drawPath(path, p);
        break;
      case HEART:
        path.moveTo(50, 88);
        path.cubicTo(18, 66, 6, 48, 8, 32);
        path.cubicTo(10, 14, 36, 6, 50, 28);
        path.cubicTo(64, 6, 90, 14, 92, 32);
        path.cubicTo(94, 48, 82, 66, 50, 88);
        path.close();
        c.drawPath(path, p);
        break;
      case STAR:
        star(50, 52, 44, 19);
        c.drawPath(path, p);
        break;
      case PAGE: // a sheet with its corner folded and lines of text
        path.moveTo(22, 8);
        path.lineTo(62, 8);
        path.lineTo(80, 26);
        path.lineTo(80, 92);
        path.lineTo(22, 92);
        path.close();
        clipping(c, () -> { for (int i = 0; i < 4; ++i) c.drawRoundRect(32, 38 + i * 13, i == 3 ? 56 : 70, 44 + i * 13, 3, 3, p); });
        break;
      case CLOUD:
        path.moveTo(28, 80);
        path.cubicTo(12, 80, 5, 69, 5, 58);
        path.cubicTo(5, 47, 13, 39, 24, 38);
        path.cubicTo(28, 24, 39, 17, 51, 17);
        path.cubicTo(66, 17, 77, 27, 79, 41);
        path.cubicTo(89, 43, 95, 50, 95, 60);
        path.cubicTo(95, 72, 86, 80, 75, 80);
        path.close();
        c.drawPath(path, p);
        break;
    }
    p.setStyle(Paint.Style.FILL);
    c.restore();
  }

  /** Five points around (x, y) into path. */
  void star(float x, float y, float outer, float inner) {
    path.rewind();
    for (int i = 0; i < 10; ++i) {
      double a = Math.PI * i / 5 - Math.PI / 2;
      float r = i % 2 == 0 ? outer : inner, px = x + (float) Math.cos(a) * r, py = y + (float) Math.sin(a) * r;
      if (i == 0) path.moveTo(px, py);
      else path.lineTo(px, py);
    }
    path.close();
  }

  private void key() { // a wrench, its head up to the right
    path.rewind();
    path.moveTo(10, 78);
    path.lineTo(50, 38);
    path.cubicTo(44, 20, 58, 4, 78, 8);
    path.lineTo(64, 22);
    path.lineTo(67, 34);
    path.lineTo(79, 37);
    path.lineTo(93, 23);
    path.cubicTo(97, 43, 81, 57, 63, 51);
    path.lineTo(23, 91);
    path.cubicTo(13, 97, 4, 88, 10, 78);
    path.close();
  }

  // the shape, with holes through it
  private void clipping(Canvas c, Runnable holes) {
    c.saveLayer(0, 0, 100, 100, null);
    c.drawPath(path, p);
    p.setXfermode(new android.graphics.PorterDuffXfermode(android.graphics.PorterDuff.Mode.CLEAR));
    holes.run();
    p.setXfermode(null);
    c.restore();
  }

  /** A coloured glyph with the white rim of a sticker, as the console's toolbar has them. */
  void badge(Canvas c, Glyph f, float cx, float cy, float side, int color) {
    r.set(cx - side * .62f, cy - side * .62f, cx + side * .62f, cy + side * .62f);
    box(c, r, side * .34f, 0xF8FFFFFF);
    r.inset(side * .09f, side * .09f);
    edge(c, r, side * .26f, side * .085f, color);
    drawGlyph(c, f, cx, cy, side * .66f, color);
  }

  /** The same filled with its colour, and a halo that grows with the pulse: one that calls. */
  void badgeCalling(Canvas c, Glyph f, float cx, float cy, float side, int color, float pulse) {
    float halo = side * (.66f + .14f * pulse);
    box(c, new RectF(cx - halo, cy - halo, cx + halo, cy + halo), side * .4f, color & 0xFFFFFF | 0x48000000);
    r.set(cx - side * .62f, cy - side * .62f, cx + side * .62f, cy + side * .62f);
    box(c, r, side * .34f, 0xF8FFFFFF);
    r.inset(side * .06f, side * .06f);
    stamp(c, f, new RectF(r), color);
  }

  /** A small round mark over something else; no glyph: an exclamation mark. */
  void seal(Canvas c, Glyph f, float cx, float cy, float side, int color) {
    r.set(cx - side / 2, cy - side / 2, cx + side / 2, cy + side / 2);
    r.inset(-side * .09f, -side * .09f);
    box(c, r, side, 0xFFFFFFFF);
    r.inset(side * .09f, side * .09f);
    box(c, r, side / 2, color);
    if (f != null) drawGlyph(c, f, cx, cy, side * .64f, 0xFFFFFFFF);
    else text(c, "!", cx, cy + side * .28f, side * .8f, 0xFFFFFFFF, true, CENTERED, 0);
  }

  /** A square of colour with a white glyph: the big buttons' icons. */
  void stamp(Canvas c, Glyph f, RectF q, int color) {
    float[] hsv = new float[3];
    Color.colorToHSV(color, hsv);
    hsv[1] *= .72f;
    hsv[2] = Math.min(1, hsv[2] * 1.18f);
    int light = Color.HSVToColor(hsv);
    box(c, q, q.width() * .16f, blend(color, 0xFF000000, .12f));
    r.set(q.left + 2, q.top + 2, q.right - 2, q.bottom - 2);
    gradient(c, new RectF(r), q.width() * .14f, light, color);
    drawGlyph(c, f, q.centerX(), q.centerY(), q.width() * .62f, 0xFFFFFFFF);
  }

  static int blend(int a, int b, float amount) {
    int s = 0xFF;
    for (int d = 16; d >= 0; d -= 8) s = s << 8 | Math.round((a >> d & 255) * (1 - amount) + (b >> d & 255) * amount);
    return s;
  }

  /** The battery: a dark frame with its bars of colour, a bolt when it charges. */
  void battery(Canvas c, float x, float y, int percent, boolean charging) {
    p.setColor(INK);
    c.drawRoundRect(x, y + 11, x + 8, y + 25, 3, 3, p);
    r.set(x + 6, y, x + 66, y + 36);
    box(c, r, 6, INK);
    r.inset(4.5f, 4.5f);
    box(c, r, 3, 0xFFFFFFFF);
    r.inset(3, 3);
    float filled = r.width() * Math.max(4, percent) / 100f;
    r.left = r.right - filled;
    gradient(c, new RectF(r), 1, percent <= 15 ? 0xFFF07A6A : 0xFF7FD0F5, percent <= 15 ? 0xFFD8402F : 0xFF3C9BE0);
    if (charging) {
      path.rewind();
      path.moveTo(x + 40, y + 3);
      path.lineTo(x + 27, y + 20);
      path.lineTo(x + 36, y + 20);
      path.lineTo(x + 32, y + 33);
      path.lineTo(x + 46, y + 15);
      path.lineTo(x + 37, y + 15);
      path.close();
      p.setStyle(Paint.Style.STROKE);
      p.setStrokeWidth(4);
      p.setColor(0xFFFFFFFF);
      c.drawPath(path, p);
      p.setStyle(Paint.Style.FILL);
      p.setColor(0xFFF0A010);
      c.drawPath(path, p);
    }
  }
}
