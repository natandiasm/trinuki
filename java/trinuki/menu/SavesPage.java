package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

import java.io.File;
import java.util.ArrayList;
import java.util.List;

// A game's saves: what is there, out to a zip, in from one, the backups made on the way.
final class SavesPage extends Page {
  private static final float HEIGHT = 70, STEP = 80;
  private static final int LARGEST = 300;
  private final Game j;
  private List<File> fileList = new ArrayList<>(), backups = new ArrayList<>();
  private String summary = "";

  SavesPage(MenuView t, Game j) {
    super(t);
    this.j = j;
  }

  Game game() { return j; }

  @Override void arrive() {
    fileList = SaveFiles.walk(j.saves());
    fileList.sort((a, b) -> Long.compare(b.lastModified(), a.lastModified()));
    backups = SaveFiles.backups(j);
    long bytes = 0;
    for (File f : fileList) bytes += f.length();
    summary = fileList.isEmpty() ? "no saves" : (fileList.size() == 1 ? "1 file" : fileList.size() + " files") + ", " + SaveFiles.sizeText(bytes);
  }

  @Override void build(float x0, float x1) {
    float e = x0 + 40, f = x1 - 40, l = 300;
    window = new RectF(e, 128, f - l - 24, 620);
    float x = f - l;
    button(x, 128, l, "Export", Art.Glyph.EXIT, Art.BLUE, () -> {
      if (fileList.isEmpty()) Dialog.notice(t, "Nothing to export", "This game has no saves yet.");
      else t.owner.exportSaves(j);
    });
    button(x, 254, l, "Import", Art.Glyph.ENTER, Art.GREEN, () -> t.ask(new Dialog(t, "Import saves?",
        "The zip's saves replace the current ones. Before that, the current ones are kept in a backup on this page.")
        .button("Cancel", Art.GREY, null).button("Choose the zip", 0xFF0B7F59, () -> t.owner.importSaves(j))));
    button(x, 380, l, "Delete", Art.Glyph.TRASH, Art.RED, () -> {
      if (fileList.isEmpty()) Dialog.notice(t, "Nothing to delete", "This game has no saves yet.");
      else t.ask(new Dialog(t, "Delete the saves?", "The progress in “" + j.rom.title + "” is removed from the game. A backup stays on this page, in case you change your mind.")
          .button("Cancel", Art.GREY, null).button("Delete", Art.RED, () -> t.owner.eraseSaves(j)));
    });

    float y = window.top + 18;
    int root = j.saves().getPath().length() + 1;
    for (int i = 0; i < Math.min(LARGEST, fileList.size()); ++i, y += STEP) {
      File a = fileList.get(i);
      String way = a.getPath().substring(root), folder = way.contains("/") ? way.substring(0, way.lastIndexOf('/')) : "";
      line(y, a.getName(), folder, a, Art.Glyph.CARD, Art.ORANGE, null);
    }
    for (File b : backups) {
      line(y, "Backup from " + SaveFiles.date(b.lastModified()), "Tap to restore", b, Art.Glyph.CLOCK, Art.BLUE,
          () -> t.ask(new Dialog(t, "Restore this backup?", "The saves go back to those from " + SaveFiles.date(b.lastModified()) + ". The current ones become a backup too.")
              .button("Cancel", Art.GREY, null).button("Restore", 0xFF0B7F59, () -> t.owner.restoreSaves(j, b))));
      y += STEP;
    }
    limit = Math.max(0, y - STEP + HEIGHT + 18 - window.bottom);
    if (item() != null && focus >= items.size()) focus = 0;
    hints.add(new Hint('A', "Select", () -> { if (item().does != null) item().does.run(); }));
    hints.add(new Hint('B', "Back", this::back));
  }

  private void line(float y, String name, String under, File f, Art.Glyph glyph, int color, Runnable does) {
    String sizeText = SaveFiles.sizeText(f.length()), date = SaveFiles.date(f.lastModified());
    Item it = new Item(new RectF(window.left + 22, y, window.right - 24, y + HEIGHT), name + ", " + sizeText + ", " + date, does, (c, r, focus, a) -> {
      d.keycap(c, r, 18, a);
      d.drawGlyph(c, glyph, r.left + 38, r.centerY() - 1, 40, color);
      float l = r.width() - 82 - 210;
      d.text(c, name, r.left + 74, under.isEmpty() ? r.centerY() + 9 : r.top + 32, 25, Art.INK, true, Art.LEFT, l);
      d.text(c, under, r.left + 74, r.top + 57, 19, Art.GREY, false, Art.LEFT, l);
      d.text(c, sizeText, r.right - 24, r.top + 32, 24, Art.INK, true, Art.RIGHT, 0);
      d.text(c, date, r.right - 24, r.top + 57, 19, Art.GREY, false, Art.RIGHT, 0);
    });
    it.scrolls = true;
    items.add(it);
  }

  private void button(float x, float y, float l, String name, Art.Glyph f, int color, Runnable does) {
    items.add(new Item(new RectF(x, y, x + l, y + 108), name, does, (c, r, focus, a) -> {
      d.keycap(c, r, 28, a);
      d.stamp(c, f, new RectF(r.left + 18, r.top + 18, r.left + 86, r.top + 86), color);
      d.text(c, name, r.left + 106, r.centerY() + 10, 32, Art.INK, true, Art.LEFT, r.width() - 120);
    }));
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    SettingsPage.heading(c, d, "Saves", j.rom.title + "  ·  " + summary, x0, x1);
    d.tray(c, window);
    if (fileList.isEmpty() && backups.isEmpty()) {
      d.drawGlyph(c, Art.Glyph.CARD, window.centerX(), window.centerY() - 60, 110, 0xFFBDBAB5);
      d.paragraph(c, "No saves yet. They show up here after you save inside the game.", window.left + 60, window.centerY() + 20, window.width() - 120, 27, Art.GREY, false, Art.CENTERED, 3);
    }
    c.save();
    c.clipRect(window.left + 3, window.top + 4, window.right - 3, window.bottom - 4);
    paintItems(c, true);
    c.restore();
    SettingsPage.scrollBar(c, this);
    paintItems(c, false);
  }
}
