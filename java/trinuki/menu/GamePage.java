package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

import java.io.File;
import java.util.List;

// A game's own menu, before it runs: start, saves, settings.
final class GamePage extends Page {
  private final String name;
  Game j;
  private boolean ready;
  private Cloud.Status cloud;     // of its saves; null: no cloud save in this build, or nothing to say of it
  private boolean kept;           // an account is connected
  private String saves = "", settings = "", module = "";

  GamePage(MenuView t, String name) {
    super(t);
    this.name = name;
    focus = 0;
  }

  String name() { return name; }

  @Override void arrive() {
    j = null;
    for (Game one : Game.all(t.owner)) if (one.name.equals(name)) j = one;
    if (j == null) return;
    ready = j.ready();
    module = j.newCode() ? "New code was found while you played  ·  it is prepared when you leave the game" : ready ? (j.olderCode(t.owner) ? "Prepared by an earlier version  ·  " : "Prepared on this device  ·  ") + SaveFiles.sizeText(j.module().length()) : "Not prepared on this device yet";
    List<File> f = SaveFiles.walk(j.saves());
    long bytes = 0;
    for (File one : f) bytes += one.length();
    saves = f.isEmpty() ? "No saves yet" : (f.size() == 1 ? "1 file" : f.size() + " files") + "  ·  " + SaveFiles.sizeText(bytes);
    Cloud all = Cloud.of(t.owner);
    kept = all.connected();
    cloud = all.available() ? all.status(j) : null;
    if (cloud == Cloud.Status.NONE) cloud = null;
    if (cloud != null) saves = f.isEmpty() ? CloudPage.text(cloud) : SaveFiles.sizeText(bytes) + "  ·  " + (kept ? CloudPage.text(cloud) : "Only on this phone");
    Settings a = Settings.of(t.owner, j);
    if (j.rom.ds) settings = "3D " + (a.value("ds_scale").equals("auto") ? "automatic" : a.value("ds_scale") + "×") + "  ·  FPS " + (a.value("show_fps").equals("on") ? "on screen" : "hidden");
    else settings = "Picture " + (a.value("scale").equals("auto") ? "automatic" : a.value("scale") + "×") + "  ·  FPS " + (a.value("show_fps").equals("on") ? "on screen" : "hidden");
  }

  @Override void moved() {
    if (!Work.busy()) arrive(); // (else only the progress moved)
    rebuild();
  }

  @Override void build(float x0, float x1) {
    if (j == null) return;
    float l = Math.min(700, (x1 - x0) * .5f), x = x1 - 50 - l;
    Work ta = Work.current();
    boolean preparing = ta != null && !ta.ended && name.equals(ta.game), quiet = preparing && ta.quiet;
    if (preparing && !quiet) button(x, 0, l, "See preparation", Texts.status(ta), Art.Glyph.CLOCK, Art.ORANGE, () -> t.open(new PreparationPage(t)));
    else if (ready) button(x, 0, l, "Start", quiet ? "New code is being prepared. You can play now" : "Play the game", Art.Glyph.PLAY, Art.GREEN, () -> t.owner.startGame(j));
    else button(x, 0, l, "Prepare", "Only the first time. Takes a few minutes", Art.Glyph.WRENCH, Art.ORANGE, () -> t.owner.prepare(j));
    savesButton(x, l);
    button(x, 2, l, "Settings", settings, Art.Glyph.GEAR, Art.SLATE, () -> t.open(new SettingsPage(t, j)));
    hints.add(new Hint('A', "Select", () -> item().does.run()));
    hints.add(new Hint('B', "Back", this::back));
    hints.add(new Hint('X', "Add shortcut", () -> t.owner.createShortcut(j)));
    hints.add(new Hint('Y', "More", this::options));
  }

  private void options() {
    Dialog q = new Dialog(t, j.rom.title, "").list();
    q.button("Add shortcut to home screen", Art.INK, () -> t.owner.createShortcut(j));
    if (ready && !j.rom.ds && GameActivity.hasShaders(j.folder)) q.button("Compile shaders", Art.INK, () -> t.owner.compileShaders(j));
    if (ready) q.button("Prepare again", Art.INK, () -> t.owner.prepare(j));
    q.button("Save problem report", Art.INK, () -> t.owner.saveReport(j));
    q.button("Remove game from this device", Art.RED, () -> t.owner.removeGame(j));
    t.ask(q.button("Cancel", Art.GREY, null));
  }

  // with the cloud's mark at its right
  private void savesButton(float x, float l) {
    Runnable does = () -> t.open(new SavesPage(t, j));
    if (cloud == null) {
      button(x, 1, l, "Saves", saves, Art.Glyph.CARD, Art.BLUE, does);
      return;
    }
    int color = kept ? CloudPage.color(cloud) : Art.BLUE;
    items.add(new Item(new RectF(x, 268, x + l, 406), "Saves. " + saves, does, (c, r, focus, a) -> {
      d.keycap(c, r, 34, a);
      d.stamp(c, Art.Glyph.CARD, new RectF(r.left + 24, r.top + 21, r.left + 116, r.top + 113), Art.BLUE);
      d.text(c, "Saves", r.left + 144, r.top + 66, 42, Art.INK, true, Art.LEFT, r.width() - 230);
      d.text(c, saves, r.left + 144, r.top + 104, 25, color, false, Art.LEFT, r.width() - 230);
      d.drawGlyph(c, Art.Glyph.CLOUD, r.right - 50, r.centerY() - 3, 44, Art.BLUE);
      d.seal(c, kept ? CloudPage.glyph(cloud) : Art.Glyph.PLUS, r.right - 32, r.centerY() + 11, 24, !kept ? Art.BLUE : cloud == Cloud.Status.SAVED ? Art.GREEN : color);
    }));
  }

  private void button(float x, int n, float l, String name, String under, Art.Glyph f, int color, Runnable does) {
    float y = 104 + n * 164;
    items.add(new Item(new RectF(x, y, x + l, y + 138), name + ". " + under, does, (c, r, focus, a) -> {
      d.keycap(c, r, 34, a);
      d.stamp(c, f, new RectF(r.left + 24, r.top + 21, r.left + 116, r.top + 113), color);
      d.text(c, name, r.left + 144, r.top + 66, 42, Art.INK, true, Art.LEFT, r.width() - 170);
      d.text(c, under, r.left + 144, r.top + 104, 25, Art.GREY, false, Art.LEFT, r.width() - 170);
    }));
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    if (j == null) return;
    float l = Math.min(700, (x1 - x0) * .5f), middle = x0 + (x1 - 50 - l - x0) / 2 + 6, wide = x1 - 50 - l - x0 - 70;
    label(c, d, j, middle, 104, 266, wide);
    d.paragraph(c, module, middle - wide / 2, 556, wide, 23, ready ? 0xFF12805D : 0xFFB05E08, true, Art.CENTERED, 2);
    paintItems(c, false);
  }

  /** The game shown large: its tile, its name, who made it. */
  static void label(Canvas c, Art d, Game j, float middle, float y, float side, float wide) {
    RectF q = new RectF(middle - side / 2, y, middle + side / 2, y + side);
    float k = side * .14f;
    d.keycap(c, q, side * .15f, false);
    d.icon(c, j, new RectF(q.left + k, q.top + k - 3, q.right - k, q.bottom - k - 3));
    d.console(c, j, q.left + k - 14, q.top + k + 2, 40);
    float tall = d.paragraph(c, j.rom.title, middle - wide / 2, y + side + 28, wide, 38, Art.INK, true, Art.CENTERED, 2);
    d.text(c, j.rom.consoleName() + (j.rom.publisher.isEmpty() ? "" : "  ·  " + j.rom.publisher), middle, y + side + 28 + tall + 30, 25, Art.GREY, false, Art.CENTERED, wide);
  }
}
