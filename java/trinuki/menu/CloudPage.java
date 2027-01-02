package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

import java.io.File;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

// Cloud save: what it is and one button, until an account is connected; then the account, and every game's saves.
final class CloudPage extends Page {
  static final String SEEN = "cloudSeen"; // the home page calls for attention until this page was opened once
  private static final int SURE = 0xFF0B7F59, CARE = 0xFFB0620A;
  private static final float HEIGHT = 68, STEP = 77;
  private final Cloud cloud;
  private List<Game> games = new ArrayList<>();
  private long last; // the last time something was sent or restored

  CloudPage(MenuView t) {
    super(t);
    cloud = Cloud.of(t.owner);
  }

  static String text(Cloud.Status s) {
    switch (s) {
      case SAVED: return "Saved in the cloud";
      case QUEUED: return "Waiting its turn";
      case SENDING: return "Backing up…";
      case GETTING: return "Restoring…";
      case WAITING: return "Waiting to send";
      case CONFLICT: return "Choose saves";
      case NEWER: return "Newer saves in the cloud";
      case ONLY_CLOUD: return "Only in the cloud";
      case TOO_LARGE: return "Saves too large for the cloud";
      default: return "No saves yet";
    }
  }

  static int color(Cloud.Status s) {
    switch (s) {
      case SAVED: return SURE;
      case SENDING: case GETTING: case NEWER: case ONLY_CLOUD: return Art.BLUE;
      case WAITING: case TOO_LARGE: return CARE;
      case CONFLICT: return Art.RED;
      default: return Art.GREY;
    }
  }

  /** null: an exclamation mark. */
  static Art.Glyph glyph(Cloud.Status s) {
    switch (s) {
      case SAVED: return Art.Glyph.CHECK;
      case NEWER: case ONLY_CLOUD: return Art.Glyph.ENTER;
      case CONFLICT: case TOO_LARGE: return null;
      case NONE: return Art.Glyph.CARD;
      case SENDING: case GETTING: return Art.Glyph.CLOUD;
      default: return Art.Glyph.CLOCK;
    }
  }

  @Override void arrive() {
    t.owner.keep(SEEN, "yes");
    games = Game.all(t.owner);
    cloud.look();
  }

  @Override void moved() { rebuild(); }

  private boolean in() { return cloud.connected() && !cloud.connecting(); }

  @Override void build(float x0, float x1) {
    float middle = (x0 + x1) / 2;
    if (in()) account(x0, x1);
    else if (!cloud.connecting()) button(new RectF(middle - 240, 498, middle + 240, 594), "Connect Dropbox", 36, SURE, t.owner::signIn);
    if (!items.isEmpty()) hints.add(new Hint('A', "Select", () -> item().does.run()));
    hints.add(new Hint('B', "Back", this::back));
  }

  private void button(RectF r, String name, float size, int color, Runnable does) {
    items.add(new Item(r, name, does, (c, q, focus, a) -> {
      d.keycap(c, q, Math.min(28, q.height() * .28f), a);
      d.text(c, name, q.centerX(), q.centerY() + size / 3, size, color, true, Art.CENTERED, q.width() - 30);
    }));
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    SettingsPage.heading(c, d, "Cloud save", in() ? "Your Dropbox account" : "Not set up", x0, x1);
    if (in()) {
      profile(c, x0);
      d.tray(c, window);
      c.save();
      c.clipRect(window.left + 3, window.top + 4, window.right - 3, window.bottom - 4);
      paintItems(c, true);
      c.restore();
      SettingsPage.scrollBar(c, this);
      if (limit == 0 && items.size() == 2)
        d.paragraph(c, "No games yet. Add one, and its saves come here.", window.left + 60, window.centerY() - 30, window.width() - 120, 27, Art.GREY, false, Art.CENTERED, 3);
    } else invitation(c, (x0 + x1) / 2);
    paintItems(c, false);
  }

  // ---- before an account ----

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

  // ---- with one ----

  private void account(float x0, float x1) {
    float e = x0 + 40, wide = Math.min(380, (x1 - x0) * .36f);
    Cloud.Trouble trouble = cloud.trouble();
    boolean again = trouble == Cloud.Trouble.AGAIN, works = cloud.working();
    button(new RectF(e + 22, 436, e + wide - 22, 516), again ? "Connect again" : trouble != Cloud.Trouble.NONE ? "Try again" : "Back up all now", 28, works ? 0xFFA5A6AE : SURE, () -> {
      if (cloud.working()) return;
      if (again) t.owner.signIn();
      else cloud.backUpAll();
    });
    button(new RectF(e + 22, 526, e + wide - 22, 606), "Disconnect", 28, Art.RED, () -> t.ask(new Dialog(t, "Disconnect this account?",
        "New saves will stay only on this phone. The ones already in your Dropbox stay there.").button("Cancel", Art.GREY, null).button("Disconnect", Art.RED, cloud::disconnect)));

    window = new RectF(e + wide + 24, 128, x1 - 40, 620);
    float y = window.top + 17;
    last = 0;
    List<Dropbox.Remote> others = cloud.files();
    for (Game j : games) {
      Cloud.Status s = cloud.status(j);
      last = Math.max(last, CloudState.read(j.folder).when);
      Dropbox.Remote there = cloud.file(j);
      others.removeIf(r -> j.name.equals(CloudSync.game(r.name)));
      row(y, j.rom.title, text(s), color(s), glyph(s), there, j, () -> chosen(j));
      y += STEP;
    }
    for (Dropbox.Remote r : others) {
      String title = CloudSync.title(r.name);
      if (title == null) continue; // not ours
      row(y, title, "Only in the cloud. Add the game to restore", Art.GREY, Art.Glyph.CLOUD, r, null, () -> Dialog.notice(t, title,
          "These saves are safe in your Dropbox. Add this game to Trinuki, and they can be restored."));
      y += STEP;
    }
    limit = Math.max(0, y - STEP + HEIGHT + 17 - window.bottom);
  }

  private void row(float y, String name, String under, int color, Art.Glyph glyph, Dropbox.Remote there, Game j, Runnable does) {
    Item it = new Item(new RectF(window.left + 22, y, window.right - 24, y + HEIGHT), name + ", " + under, does, (c, r, focus, a) -> {
      d.keycap(c, r, 18, a);
      RectF q = new RectF(r.left + 14, r.top + 10, r.left + 60, r.top + 56);
      if (j != null) d.icon(c, j, q);
      else {
        d.gradient(c, q, 9, 0xFFC9CCD4, 0xFFA4A8B3);
        d.drawGlyph(c, Art.Glyph.CLOUD, q.centerX(), q.centerY(), 30, 0xFFFFFFFF);
      }
      float l = r.width() - 78 - 250;
      d.text(c, name, r.left + 78, r.top + 31, 25, Art.INK, true, Art.LEFT, l);
      d.text(c, under, r.left + 78, r.top + 56, 20, color, j != null, Art.LEFT, l);
      if (there != null) {
        d.text(c, SaveFiles.date(there.modified), r.right - 64, r.top + 31, 20, Art.INK, false, Art.RIGHT, 0);
        d.text(c, SaveFiles.sizeText(there.size), r.right - 64, r.top + 56, 19, Art.GREY, false, Art.RIGHT, 0);
      }
      if (glyph == null) d.seal(c, null, r.right - 32, r.centerY() - 1, 30, color);
      else d.drawGlyph(c, glyph, r.right - 32, r.centerY() - 1, 30, color);
    });
    it.scrolls = true;
    items.add(it);
  }

  /** Which side to keep. there: the cloud's. */
  static void choose(MenuView t, Game j, Dropbox.Remote there, String out, Runnable phone, Runnable fromCloud) {
    long here = 0;
    for (File f : SaveFiles.cloudFiles(j.saves())) here = Math.max(here, f.lastModified());
    t.ask(new Dialog(t, "Which saves do you want to keep?", j.rom.title + " was played on two devices. The saves you don’t choose are kept as a backup on this phone.")
        .button("This phone  ·  " + SaveFiles.date(here), SURE, phone)
        .button("Cloud  ·  " + (there == null ? "?" : SaveFiles.date(there.modified)), Art.BLUE, fromCloud)
        .button(out, Art.GREY, null).list().begin(2));
  }

  private void chosen(Game j) {
    Dropbox.Remote there = cloud.file(j);
    String title = j.rom.title;
    switch (cloud.status(j)) {
      case QUEUED: case SENDING: case GETTING:
        Dialog.notice(t, title, "Wait for its saves to finish.");
        return;
      case NONE:
        Dialog.notice(t, title, "This game has no saves yet. What you save in it is sent when you leave it.");
        return;
      case CONFLICT:
        choose(t, j, there, "Decide later", () -> cloud.keepPhone(j), () -> cloud.restore(Collections.singletonList(j)));
        return;
      default:
        Dialog q = new Dialog(t, title, there == null ? "Not in the cloud yet." : "In the cloud: " + SaveFiles.date(there.modified) + ", " + SaveFiles.sizeText(there.size)).list();
        if (!SaveFiles.cloudFiles(j.saves()).isEmpty()) q.button("Back up now", Art.INK, () -> cloud.backUp(j));
        if (there != null) q.button("Restore from the cloud", Art.INK, () -> t.ask(new Dialog(t, "Restore these saves?",
            title + " goes back to the saves from " + SaveFiles.date(there.modified) + ". The ones on this phone now are kept as a backup.")
            .button("Cancel", Art.GREY, null).button("Restore", SURE, () -> cloud.restore(Collections.singletonList(j)))));
        t.ask(q.button("Cancel", Art.GREY, null));
    }
  }

  private void profile(Canvas c, float x0) {
    float e = x0 + 40, wide = window.left - 24 - e, l = e + 26, inner = wide - 52;
    RectF b = new RectF(e, 128, e + wide, 620);
    d.box(c, new RectF(b.left, b.top + 4, b.right, b.bottom + 5), 30, 0x30000020);
    d.gradient(c, b, 30, 0xFFFFFFFF, 0xFFF1F1F5);
    String name = cloud.name().isEmpty() ? "Connected" : cloud.name();
    d.box(c, new RectF(l, 152, l + 80, 232), 40, Art.BLUE);
    if (cloud.name().isEmpty()) d.drawGlyph(c, Art.Glyph.CLOUD, l + 40, 192, 50, 0xFFFFFFFF);
    else d.text(c, name.substring(0, name.offsetByCodePoints(0, 1)).toUpperCase(Locale.ENGLISH), l + 40, 207, 42, 0xFFFFFFFF, true, Art.CENTERED, 0);
    d.text(c, name, l + 98, 188, 28, Art.INK, true, Art.LEFT, inner - 98);
    d.text(c, cloud.email(), l + 98, 218, 20, Art.GREY, false, Art.LEFT, inner - 98);
    d.box(c, new RectF(l, 252, l + inner, 254), 1, 0xFFD5D5DB);

    int total = cloud.total();
    if (total > 0) {
      d.text(c, (cloud.getting() ? "Restoring " : "Backing up ") + Math.min(total, cloud.done() + 1) + " of " + total, l, 294, 26, Art.BLUE, true, Art.LEFT, inner);
      d.bar(c, new RectF(l, 312, l + inner, 338), cloud.done() / (float) total, 0);
      d.paragraph(c, "You can leave this page. It goes on by itself.", l, 350, inner, 21, Art.GREY, false, Art.LEFT, 2);
      return;
    }
    String title, text;
    int color = CARE;
    switch (cloud.trouble()) {
      case OFFLINE: title = "No answer"; text = "The saves go the next time Trinuki opens with internet."; break;
      case AGAIN: title = "Connect again"; text = "Dropbox no longer accepts this access."; break;
      case FULL: title = "Your Dropbox is full"; text = "Free some space there and try again."; break;
      case FAILED: title = "Something did not go"; text = "The saves on this phone are as they were."; break;
      default:
        boolean choose = false, newer = false, waits = false;
        for (Game j : games) {
          Cloud.Status s = cloud.status(j);
          choose |= s == Cloud.Status.CONFLICT;
          newer |= s == Cloud.Status.NEWER || s == Cloud.Status.ONLY_CLOUD;
          waits |= s == Cloud.Status.WAITING || s == Cloud.Status.TOO_LARGE;
        }
        color = choose ? Art.RED : newer ? Art.BLUE : waits ? CARE : SURE;
        title = choose ? "Needs your choice" : newer ? "Saves to restore" : waits ? "Not everything is sent" : last == 0 ? "Ready" : "All saves are safe";
        text = choose ? "A game was played on two devices." : newer ? "Tap a game to bring its saves here." : waits ? "Some saves are only on this phone."
            : last == 0 ? "Your saves are sent when you leave a game." : "Last backup: " + SaveFiles.date(last);
    }
    d.text(c, title, l, 294, 26, color, true, Art.LEFT, inner);
    d.paragraph(c, text, l, 304, inner, 21, Art.GREY, false, Art.LEFT, 2);
    if (cloud.allocated() <= 0) return;
    d.bar(c, new RectF(l, 366, l + inner, 384), Math.min(1, cloud.used() / (float) cloud.allocated()), 0);
    d.text(c, SaveFiles.sizeText(cloud.used()) + " of " + SaveFiles.sizeText(cloud.allocated()) + " used", l, 412, 20, Art.GREY, false, Art.LEFT, inner);
  }
}
