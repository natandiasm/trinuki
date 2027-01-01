package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

import java.util.ArrayList;
import java.util.List;

// Cloud save: what it is and one button, until an account is connected; then the account.
final class CloudPage extends Page {
  static final String SEEN = "cloudSeen"; // the home page calls for attention until this page was opened once
  private final Cloud cloud;
  private List<Game> games = new ArrayList<>();

  CloudPage(MenuView t) {
    super(t);
    cloud = Cloud.of(t.owner);
  }

  @Override void arrive() {
    t.owner.keep(SEEN, "yes");
    games = Game.all(t.owner);
    cloud.lookUp();
  }

  @Override void moved() { rebuild(); }

  @Override void build(float x0, float x1) {
    float middle = (x0 + x1) / 2;
    if (cloud.connected()) button(new RectF(middle - 240, 498, middle + 240, 584), "Disconnect", 30, Art.RED, () -> t.ask(new Dialog(t, "Disconnect this account?",
        "New saves will stay only on this phone. The ones already in your Dropbox stay there.").button("Cancel", Art.GREY, null).button("Disconnect", Art.RED, cloud::disconnect)));
    else if (!cloud.connecting()) button(new RectF(middle - 240, 498, middle + 240, 594), "Connect Dropbox", 36, 0xFF0B7F59, t.owner::signIn);
    if (!items.isEmpty()) hints.add(new Hint('A', "Select", () -> item().does.run()));
    hints.add(new Hint('B', "Back", this::back));
  }

  private void button(RectF r, String name, float size, int color, Runnable does) {
    items.add(new Item(r, name, does, (c, q, focus, a) -> {
      d.keycap(c, q, 28, a);
      d.text(c, name, q.centerX(), q.centerY() + size / 3, size, color, true, Art.CENTERED, q.width() - 40);
    }));
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    float middle = (x0 + x1) / 2;
    boolean in = cloud.connected() && !cloud.connecting();
    SettingsPage.heading(c, d, "Cloud save", in ? "Your Dropbox account" : "Not set up", x0, x1);
    if (in) account(c, middle);
    else invitation(c, middle);
    paintItems(c, false);
  }

  // the cloud among the player's own games
  private void invitation(Canvas c, float middle) {
    float[] away = {-146, 146, -264, 264};
    for (int i = Math.min(away.length, games.size()) - 1; i >= 0; --i) {
      RectF q = tile(c, middle + away[i], i < 2 ? 140 : 112);
      d.icon(c, games.get(i), q);
    }
    d.stamp(c, Art.Glyph.CLOUD, tile(c, middle, 214), Art.BLUE);
    d.text(c, "Take your saves with you", middle, 416, 44, Art.INK, true, Art.CENTERED, 0);
    d.text(c, "Every game, backed up to your own Dropbox.", middle, 456, 26, Art.GREY, false, Art.CENTERED, 0);
    if (cloud.connecting()) {
      d.bar(c, new RectF(middle - 240, 520, middle + 240, 546), -1, t.stripe());
      d.text(c, "Connecting…", middle, 590, 26, Art.GREY, false, Art.CENTERED, 0);
    } else d.text(c, "ROMs are never sent", middle, 634, 21, Art.GREY, false, Art.CENTERED, 0);
  }

  private RectF tile(Canvas c, float x, float side) {
    RectF q = new RectF(x - side / 2, 254 - side / 2, x + side / 2, 254 + side / 2);
    float k = side * .17f;
    d.keycap(c, q, k, false);
    return new RectF(q.left + k, q.top + k - 2, q.right - k, q.bottom - k - 2);
  }

  private void account(Canvas c, float middle) {
    RectF b = new RectF(middle - 330, 140, middle + 330, 610);
    d.box(c, new RectF(b.left, b.top + 4, b.right, b.bottom + 5), 30, 0x30000020);
    d.gradient(c, b, 30, 0xFFFFFFFF, 0xFFF1F1F5);
    String name = cloud.name().isEmpty() ? "Connected" : cloud.name();
    d.box(c, new RectF(middle - 50, 166, middle + 50, 266), 50, Art.BLUE);
    if (cloud.name().isEmpty()) d.drawGlyph(c, Art.Glyph.CLOUD, middle, 216, 62, 0xFFFFFFFF);
    else d.text(c, name.substring(0, name.offsetByCodePoints(0, 1)).toUpperCase(java.util.Locale.ENGLISH), middle, 234, 52, 0xFFFFFFFF, true, Art.CENTERED, 0);
    d.text(c, name, middle, 312, 34, Art.INK, true, Art.CENTERED, 600);
    d.text(c, cloud.email(), middle, 346, 24, Art.GREY, false, Art.CENTERED, 600);
    if (cloud.allocated() > 0) {
      d.bar(c, new RectF(middle - 240, 372, middle + 240, 392), Math.min(1, cloud.used() / (float) cloud.allocated()), 0);
      d.text(c, SaveFiles.sizeText(cloud.used()) + " of " + SaveFiles.sizeText(cloud.allocated()) + " used", middle, 420, 21, Art.GREY, false, Art.CENTERED, 0);
    }
    // until the saves are sent (the next step of this work): no one should count on a backup that is not made
    d.text(c, "Test build: it only signs in. No saves are sent yet.", middle, 468, 23, 0xFFB0620A, true, Art.CENTERED, 600);
  }
}
