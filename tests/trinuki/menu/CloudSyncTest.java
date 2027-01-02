package trinuki.menu;

import static trinuki.menu.CloudSync.Before.ASK;
import static trinuki.menu.CloudSync.Before.GET;
import static trinuki.menu.CloudSync.Before.START;
import static trinuki.menu.CloudSync.Result.CONFLICT;
import static trinuki.menu.CloudSync.Result.NEWER;
import static trinuki.menu.CloudSync.Result.NOTHING;
import static trinuki.menu.CloudSync.Result.ONLY_CLOUD;
import static trinuki.menu.CloudSync.Result.SAVED;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

// Two phones and one cloud, which is a map here.
final class CloudSyncTest {
  private static File temp;
  private static int phones;

  private static final class Cloud implements CloudSync.Box {
    final Map<String, byte[]> files = new HashMap<>();
    final Map<String, Dropbox.Remote> known = new HashMap<>();
    int revs, sent, got;
    Runnable during;      // while a file goes up
    boolean answerLost;   // it arrives, and the phone never knows

    @Override public List<Dropbox.Remote> list() { return new ArrayList<>(known.values()); }

    @Override public Dropbox.Remote upload(String path, File zip, String rev) throws IOException {
      Dropbox.Remote old = known.get(path);
      if (old == null ? rev != null : !old.rev.equals(rev)) throw new Dropbox.Conflict();
      byte[] b = Files.readAllBytes(zip.toPath());
      if (during != null) during.run();
      files.put(path, b);
      known.put(path, new Dropbox.Remote(path.substring(1), "r" + ++revs, 1000L * revs, b.length));
      ++sent;
      if (answerLost) throw new IOException("lost");
      return known.get(path);
    }

    @Override public Dropbox.Remote download(String path, File to) throws IOException {
      if (!files.containsKey(path)) return null;
      Files.write(to.toPath(), files.get(path));
      ++got;
      return known.get(path);
    }
  }

  private static final class Phone {
    final File game = new File(temp, "phone" + ++phones + "/t1"), work = new File(game.getParentFile(), "cache");
    final CloudSync sync;
    final Cloud cloud;
    String open;

    Phone(Cloud cloud) {
      this.cloud = cloud;
      assert game.mkdirs() && work.mkdirs();
      sync = new CloudSync(cloud, work, name -> name.equals(open));
    }

    void play(String save) throws IOException {
      sync.played(game, "t1");
      put("savedata/main", save);
    }

    void put(String name, String text) throws IOException {
      File f = new File(game, "user/" + name);
      f.getParentFile().mkdirs();
      Files.write(f.toPath(), text.getBytes(StandardCharsets.UTF_8));
    }

    String save() { return SaveFiles.text(new File(game, "user/savedata/main")); }
    CloudSync.Result sync() throws IOException { return sync.sync(game, "t1", "Game", cloud.list()); }
    void restore() throws IOException { sync.restore(game, "t1", "Game", cloud.list()); }
    void keepPhone() throws IOException { sync.keepPhone(game, "t1", "Game", cloud.list()); }
    CloudSync.Before before() throws IOException { return sync.before(game, "t1", "Game", cloud.list()); }
    boolean pending() { return CloudState.read(game).pending; }
    int backups() { return SaveFiles.walk(new File(game, "backups")).size(); }
  }

  public static void main(String[] args) throws IOException {
    temp = Files.createTempDirectory("sync").toFile();
    try {
      playedHereGoesUp();
      movesToAnotherPhone();
      playedOnBothAsks();
      sameSavesOnBothDoNotAsk();
      answerLostIsNoConflict();
      erasedHereStayInTheCloud();
      playedDuringTheSending();
      openGameIsLeftAlone();
      damagedCloudChangesNothing();
      changedWhileChoosing();
      beforeStarting();
      onlyThisGamesFile();
    } finally {
      SaveFiles.erase(temp);
    }
  }

  private static void playedHereGoesUp() throws IOException {
    Cloud c = new Cloud();
    Phone a = new Phone(c);
    assert a.sync() == NOTHING && c.sent == 0;
    a.play("1");
    a.put("sdmc/x", "card");
    assert a.pending() && a.sync() == SAVED && !a.pending();
    assert c.sent == 1 && c.files.containsKey("/Game [t1].zip");
    assert CloudState.read(a.game).when > 0;
    assert a.sync() == SAVED && c.sent == 1 : "the same saves sent again";
    a.play("2");
    assert a.sync() == SAVED && c.sent == 2;
    a.sync.played(a.game, "t1"); // opened, and nothing saved
    assert a.sync() == SAVED && c.sent == 2 && !a.pending();
    assert SaveFiles.walk(a.work).isEmpty() : "left in the cache";
  }

  private static void movesToAnotherPhone() throws IOException {
    Cloud c = new Cloud();
    Phone a = new Phone(c), b = new Phone(c);
    a.play("1");
    a.sync();
    assert b.sync() == ONLY_CLOUD && b.save() == null : "nothing is replaced without being asked";
    b.put("sdmc/x", "card");
    b.restore();
    assert b.save().equals("1") && b.sync() == SAVED && c.sent == 1;
    assert SaveFiles.text(new File(b.game, "user/sdmc/x")).equals("card");
    b.play("2");
    b.sync();
    a.sync.played(a.game, "t1");
    assert a.sync() == NEWER && a.save().equals("1") && !a.pending();
    a.restore();
    assert a.save().equals("2") && a.sync() == SAVED && a.backups() == 1;
  }

  private static void playedOnBothAsks() throws IOException {
    for (boolean phone : new boolean[] {true, false}) {
      Cloud c = new Cloud();
      Phone a = new Phone(c), b = new Phone(c);
      a.play("1");
      a.sync();
      b.restore();
      b.play("B");
      b.sync();
      a.play("A");
      assert a.sync() == CONFLICT && a.save().equals("A") && a.pending() && c.sent == 2;
      int got = c.got;
      assert a.sync() == CONFLICT && c.got == got : "the same question, its zip brought again";
      if (phone) a.keepPhone();
      else a.restore();
      assert a.save().equals(phone ? "A" : "B") && !a.pending() && a.sync() == SAVED;
      assert a.backups() == 1;
      // the side not chosen is in that backup
      SaveFiles.importZip(a.game, "t1", "Game", Files.newInputStream(SaveFiles.walk(new File(a.game, "backups")).get(0).toPath()));
      assert a.save().equals(phone ? "B" : "A");
      assert b.sync() == (phone ? NEWER : SAVED);
    }
  }

  private static void sameSavesOnBothDoNotAsk() throws IOException {
    Cloud c = new Cloud();
    Phone a = new Phone(c), b = new Phone(c);
    a.play("1");
    a.sync();
    b.play("1"); // copied by hand
    assert b.sync() == SAVED && c.sent == 1 && !b.pending();
  }

  private static void answerLostIsNoConflict() throws IOException {
    Cloud c = new Cloud();
    Phone a = new Phone(c);
    a.play("1");
    a.sync();
    a.play("2");
    c.answerLost = true;
    try {
      a.sync();
      assert false;
    } catch (IOException e) {
      assert a.pending() && SaveFiles.walk(a.work).isEmpty();
    }
    c.answerLost = false;
    assert a.sync() == SAVED && !a.pending() && c.sent == 2;
  }

  private static void erasedHereStayInTheCloud() throws IOException {
    Cloud c = new Cloud();
    Phone a = new Phone(c);
    a.play("1");
    a.sync();
    a.sync.played(a.game, "t1");
    SaveFiles.erase(new File(a.game, "user"));
    assert a.sync() == ONLY_CLOUD && c.known.size() == 1 && a.save() == null && !a.pending();
    a.restore();
    assert a.save().equals("1");
  }

  private static void playedDuringTheSending() throws IOException {
    Cloud c = new Cloud();
    Phone a = new Phone(c);
    a.play("1");
    c.during = () -> {
      try {
        a.play("2");
      } catch (IOException e) {
        throw new AssertionError(e);
      }
    };
    a.sync();
    c.during = null;
    assert a.pending() : "what was played meanwhile is still to be sent";
    assert a.sync() == SAVED && c.sent == 2;
    Phone b = new Phone(c);
    b.restore();
    assert b.save().equals("2");
  }

  private static void openGameIsLeftAlone() throws IOException {
    Cloud c = new Cloud();
    Phone a = new Phone(c), b = new Phone(c);
    b.play("B");
    b.sync();
    a.play("1");
    a.open = "t1";
    for (Step s : new Step[] {a::sync, a::restore, a::keepPhone}) {
      try {
        s.run();
        assert false;
      } catch (CloudSync.Open e) {
        assert a.save().equals("1") && a.pending() && c.sent == 1;
      }
    }
  }

  private static void damagedCloudChangesNothing() throws IOException {
    Cloud c = new Cloud();
    Phone a = new Phone(c), b = new Phone(c);
    a.play("1");
    a.sync();
    b.play("B");
    c.files.put("/Game [t1].zip", "no zip".getBytes(StandardCharsets.UTF_8));
    for (Step s : new Step[] {b::sync, b::restore, b::keepPhone}) {
      try {
        s.run();
        assert false;
      } catch (IOException e) {
        assert b.save().equals("B") && b.pending() && b.backups() == 0 && c.sent == 1 && SaveFiles.walk(b.work).isEmpty();
      }
    }
    c.files.clear();
    c.known.clear();
    try {
      b.restore();
      assert false;
    } catch (IOException e) {
      assert b.save().equals("B");
    }
  }

  // another phone sent its saves while this one's player was choosing: what goes away is always the one shown or newer, and is kept
  private static void changedWhileChoosing() throws IOException {
    Cloud c = new Cloud();
    Phone a = new Phone(c), b = new Phone(c);
    b.play("B1");
    b.sync();
    a.play("A");
    assert a.sync() == CONFLICT;
    List<Dropbox.Remote> seen = c.list();
    b.play("B2");
    b.sync();
    a.sync.keepPhone(a.game, "t1", "Game", seen);
    SaveFiles.importZip(a.game, "t1", "Game", Files.newInputStream(SaveFiles.walk(new File(a.game, "backups")).get(0).toPath()));
    assert a.save().equals("B2");
  }

  private static void beforeStarting() throws IOException {
    Cloud c = new Cloud();
    Phone a = new Phone(c), b = new Phone(c);
    assert a.before() == START : "nothing anywhere";
    a.play("1");
    assert a.before() == START && c.sent == 0 : "not sent yet: sent after the game";
    a.sync();
    assert a.before() == START;
    assert b.before() == GET && b.save() == null : "never had here";
    b.restore();
    b.play("2");
    b.sync();
    assert a.before() == GET && a.save().equals("1");
    SaveFiles.erase(new File(b.game, "user"));
    assert b.before() == START : "erased here: they come back only when asked for";
    a.restore();
    a.play("3");
    a.sync();
    assert b.before() == START : "the same, with newer ones there";
    b.put("savedata/main", "B");
    assert b.before() == ASK && b.save().equals("B");
    b.put("savedata/main", "3"); // the same on both after all
    assert b.before() == START && !b.pending();
    a.open = "t1";
    a.put("savedata/main", "4");
    try {
      b.play("5");
      b.sync();
      a.before();
      assert false;
    } catch (CloudSync.Open e) {
      assert a.save().equals("4");
    }
  }

  private static void onlyThisGamesFile() {
    List<Dropbox.Remote> all = new ArrayList<>();
    for (String n : new String[] {"Other [t11].zip", "Old title [t1].zip", "notes.txt", "Game [t1] (1).zip"}) all.add(new Dropbox.Remote(n, "r", 5, 1));
    assert CloudSync.find(all, "Game", "t1").name.equals("Old title [t1].zip") : "the title does not count";
    all.add(new Dropbox.Remote("Game [t1].zip", "r", 1, 1));
    assert CloudSync.find(all, "Game", "t1").name.equals("Game [t1].zip");
    assert CloudSync.find(all, "Game", "t9") == null;
    assert CloudSync.game("Old title [t1].zip").equals("t1") && CloudSync.title("Old title [t1].zip").equals("Old title");
    assert CloudSync.game("notes.txt") == null && CloudSync.game("x [../y].zip") == null;
  }

  private interface Step { void run() throws IOException; }
}
