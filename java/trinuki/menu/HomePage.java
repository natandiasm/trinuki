package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

import java.util.ArrayList;
import java.util.List;

// The home page: the games as tiles in the tray, the tools above, the chosen game's name below.
final class HomePage extends Page {
  private static final float TOP_BAR = 164, BACKDROP = 612;
  private List<Game> games = new ArrayList<>();
  private String chosen;       // the chosen tile's game; null: the one that adds
  private boolean first = true;
  private int firstTile;      // the first tile, among the items

  HomePage(MenuView t) {
    super(t);
    sideways = true;
    chosen = t.owner.remember("last", null);
  }

  void choose(String name) { chosen = name; }

  @Override void arrive() {
    keepFocus();
    games = Game.all(t.owner);
    first = true;
  }

  private void keepFocus() {
    if (!items.isEmpty() && focus >= firstTile) chosen = focus - firstTile < games.size() ? games.get(focus - firstTile).name : null;
  }

  private int lines() { return Integer.parseInt(t.owner.remember("rows", "2")); }

  private void zoom(int step) {
    int n = Math.max(1, Math.min(3, lines() + step));
    if (n == lines()) return;
    t.owner.keep("rows", String.valueOf(n));
    target = scroll = 0;
    rebuild();
  }

  private Game current() {
    int i = focus - firstTile;
    return i >= 0 && i < games.size() ? games.get(i) : null;
  }

  @Override void back() { t.owner.moveTaskToBack(true); }

  @Override void build(float x0, float x1) {
    // the tools, as stickers
    toolStep(new RectF(x0 + 14, 62, x0 + 176, 146), "Shared settings", () -> t.open(new SettingsPage(t, null)),
        (c, r, f, a) -> d.drawGlyph(c, Art.Glyph.HOUSE, r.centerX() + 2, r.centerY(), 74, Art.ICON));
    float middle = (x0 + x1) / 2;
    Cloud cloud = Cloud.of(t.owner);
    float at = middle - (cloud.available() ? 225 : 150);
    badge(at, "Add game", Art.Glyph.PLUS, Art.GREEN, t.owner::chooseRom);
    badge(at + 150, "Saves of the selected game", Art.Glyph.CARD, Art.ORANGE, () -> {
      Game j = fromMenu();
      if (j == null) Dialog.notice(t, "No games yet", "Add a game to see its saves.");
      else t.open(new SavesPage(t, j));
    });
    if (cloud.available()) cloudBadge(cloud, at + 300);
    badge(at + (cloud.available() ? 450 : 300), "Help", Art.Glyph.HELP, cloud.available() ? Art.SLATE : Art.BLUE, () -> t.open(new HelpPage(t)));
    int n = lines();
    toolStep(new RectF(x1 - 190, 62, x1 - 104, 146), "Larger tiles", () -> zoom(-1),
        (c, r, f, a) -> d.drawGlyph(c, Art.Glyph.FEWER_TILES, r.centerX(), r.centerY(), 56, n > 1 ? Art.ICON : 0xFFC3CBDA));
    toolStep(new RectF(x1 - 98, 62, x1 - 12, 146), "Smaller tiles", () -> zoom(1),
        (c, r, f, a) -> d.drawGlyph(c, Art.Glyph.MORE_TILES, r.centerX(), r.centerY(), 62, n < 3 ? Art.ICON : 0xFFC3CBDA));

    // the tray: by columns, as many places as fill it, some empty
    firstTile = items.size();
    float tall = BACKDROP - TOP_BAR, gap = n == 1 ? 40 : n == 2 ? 28 : 20, edge = n == 1 ? 62 : 26, side = (tall - 2 * edge - (n - 1) * gap) / n;
    float beginning = x0 + 40 + 44;
    window = new RectF(x0 + 40, TOP_BAR, t.w + 60, BACKDROP);
    int columns = (int) Math.ceil((x1 - beginning) / (side + gap)), least = columns * n, places = Math.max(least, (games.size() / n + 1) * n);
    for (int i = 0; i < places; ++i) {
      float x = beginning + i / n * (side + gap), y = TOP_BAR + edge + i % n * (side + gap);
      RectF r = new RectF(x, y, x + side, y + side);
      Item it;
      if (i < games.size()) {
        Game j = games.get(i);
        boolean ready = j.ready();
        it = new Item(r, j.rom.title + ", " + j.rom.consoleName(), () -> openGame(j), (c, q, f, a) -> tile(c, q, j, ready, a));
        it.twoTaps = true;
      } else if (i == games.size()) {
        it = new Item(r, "Add game", t.owner::chooseRom, (c, q, f, a) -> {
          d.keycap(c, q, q.width() * .17f, a);
          float k = q.width() * .17f;
          RectF m = new RectF(q.left + k, q.top + k, q.right - k, q.bottom - k);
          d.stamp(c, Art.Glyph.PLUS, m, Art.GREEN);
        });
      } else {
        it = new Item(r, "Empty slot", null, (c, q, f, a) -> d.emptySlot(c, q, q.width() * .17f));
      }
      it.scrolls = true;
      items.add(it);
    }
    limit = Math.max(0, beginning + (places + n - 1) / n * (side + gap) + 20 - x1);
    if (places <= least) limit = 0;

    if (first) { // the cursor where it was: on that game
      first = false;
      focus = firstTile;
      for (int i = 0; i < games.size(); ++i) if (games.get(i).name.equals(chosen)) focus = firstTile + i;
      show(items.get(focus));
      scroll = target;
    }
    hints.add(new Hint('A', "Open", () -> { if (item().does != null) item().does.run(); }));
    hints.add(new Hint('X', "Add", t.owner::chooseRom));
    hints.add(new Hint('Y', "Settings", () -> t.open(new SettingsPage(t, current()))));
  }

  private Game fromMenu() {
    if (current() != null) return current();
    keepFocus();
    for (Game j : games) if (j.name.equals(chosen)) return j;
    return games.isEmpty() ? null : games.get(0);
  }

  private void openGame(Game j) {
    t.owner.keep("last", j.name);
    t.open(new GamePage(t, j.name));
  }

  private void toolStep(RectF r, String name, Runnable does, Painter p) {
    items.add(new Item(r, name, does, (c, q, f, a) -> {
      if (a) d.box(c, q, 18, 0x22000000);
      p.paint(c, q, f, a);
    }));
  }

  private void badge(float x, String name, Art.Glyph f, int color, Runnable does) {
    items.add(new Item(new RectF(x - 46, 60, x + 46, 148), name, does, (c, q, focused, a) -> d.badge(c, f, q.centerX(), q.centerY(), a ? 62 : 68, color)));
  }

  private void cloudBadge(Cloud cloud, float x) {
    items.add(new Item(new RectF(x - 46, 60, x + 46, 148), CLOUD, () -> t.open(new CloudPage(t)), (c, q, focused, a) -> {
      float side = a ? 62 : 68;
      if (cloud.connected()) d.badge(c, Art.Glyph.CLOUD, q.centerX(), q.centerY(), side, Art.BLUE);
      else d.badgeCalling(c, Art.Glyph.CLOUD, q.centerX(), q.centerY(), side, Art.BLUE, t.owner.remember(CloudPage.SEEN, "").isEmpty() ? t.pulse() : 0);
    }));
  }

  private static final String CLOUD = "Cloud save";

  private void tile(Canvas c, RectF q, Game j, boolean ready, boolean pressed) {
    float k = q.width() * .17f;
    d.keycap(c, q, k, pressed);
    RectF m = new RectF(q.left + k, q.top + k - 2, q.right - k, q.bottom - k - 2);
    d.icon(c, j, m);
    float tag = Math.max(24, q.width() * .15f);
    d.console(c, j, m.left - tag * .3f, m.top + tag * .2f, tag);
    Work ta = Work.current();
    if (ta != null && !ta.ended && j.name.equals(ta.game)) d.bar(c, new RectF(m.left - 6, m.bottom - 12, m.right + 6, m.bottom + 12), ta.part(), ta.part() < 0 ? t.stripe() : 0);
    else if (!ready) { // still to be prepared
      float s = q.width() * .25f;
      RectF b = new RectF(m.right - s * .72f, m.bottom - s * .72f, m.right + s * .28f, m.bottom + s * .28f);
      d.box(c, b, s, 0xFFFFFFFF);
      b.inset(3, 3);
      d.gradient(c, b, s, 0xFFFFB04A, Art.ORANGE);
      d.drawGlyph(c, Art.Glyph.WRENCH, b.centerX(), b.centerY(), s * .6f, 0xFFFFFFFF);
    }
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    tab(c, new RectF(-40, 56, x0 + 184, 150));
    tab(c, new RectF(x1 - 200, 56, w + 40, 150));
    d.box(c, new RectF(x1 - 101, 72, x1 - 99, 136), 1, 0xFFC4C4CA);
    d.tray(c, new RectF(x0 + 40, TOP_BAR, w + 60, BACKDROP));
    c.save();
    c.clipRect(x0 + 42, TOP_BAR - 14, w, BACKDROP + 14);
    paintItems(c, true);
    c.restore();
    paintItems(c, false);
    for (Item i : items) // over the cursor's corners
      if (i.name.equals(CLOUD)) {
        Cloud cloud = Cloud.of(t.owner);
        if (cloud.connected()) {
          boolean works = cloud.working(), waits = cloud.attention();
          d.seal(c, works ? Art.Glyph.CLOCK : waits ? null : Art.Glyph.CHECK, i.r.centerX() + 35, 69, 34, works ? Art.BLUE : waits ? Art.ORANGE : Art.GREEN);
          continue;
        }
        RectF s = new RectF(i.r.centerX() + 13, 54, i.r.centerX() + 93, 84);
        d.box(c, new RectF(s.left - 3, s.top - 3, s.right + 3, s.bottom + 3), 18, 0xFFFFFFFF);
        d.box(c, s, 15, Art.BLUE);
        d.text(c, "Set up", s.centerX(), 76, 20, 0xFFFFFFFF, true, Art.CENTERED, 0);
      }

    // the name of what is chosen, in a bubble
    Game j = current();
    Item it = item();
    String name = j != null ? j.rom.title : it.name, under;
    Work ta = Work.current();
    if (j == null) under = it.name.equals("Add game") ? "DS and 3DS games: .nds, .3ds, .cia, .3dsx and others" : !it.name.equals(CLOUD) ? "" : Cloud.of(t.owner).summary();
    else if (ta != null && !ta.ended && j.name.equals(ta.game)) under = Texts.status(ta);
    else under = j.rom.console() + "  ·  " + (j.ready() ? "Ready to play" : "Needs preparing") + (j.rom.publisher.isEmpty() ? "" : "  ·  " + j.rom.publisher);
    float wide = Math.min(620, x1 - x0 - 760);
    RectF b = new RectF(x0 + 40, 630, x0 + 40 + wide, 710);
    d.box(c, new RectF(b.left, b.top + 3, b.right, b.bottom + 3), 24, 0x30000020);
    d.gradient(c, b, 24, 0xFFFFFFFF, 0xFFF1F1F5);
    d.text(c, name, b.left + 26, under.isEmpty() ? 680 : 666, 29, Art.INK, true, Art.LEFT, wide - 52);
    if (!under.isEmpty()) d.text(c, under, b.left + 26, 697, 22, Art.GREY, false, Art.LEFT, wide - 52);
  }

  private void tab(Canvas c, RectF r) {
    RectF s = new RectF(r);
    s.offset(0, 3);
    d.box(c, s, 26, 0x2A000020);
    d.gradient(c, r, 26, 0xFFEDEDF0, 0xFFE4E4E6);
    d.edge(c, r, 26, 2, 0xB0FFFFFF);
  }
}
