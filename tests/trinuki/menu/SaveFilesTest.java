package trinuki.menu;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

final class SaveFilesTest {
  private static File temp;
  private static int folders;

  public static void main(String[] args) throws IOException {
    temp = Files.createTempDirectory("saves").toFile();
    try {
      fingerprintIsOfTheContents();
      cloudZipComesBackTheSame();
      cloudZipLeavesTheOtherFoldersAlone();
      cloudZipReplacesEveryCloudFolder();
      cloudKeepsTheSaveOfADsGame();
      wrongZipsChangeNothing();
      exportedZipStillReplacesEverything();
      cloudNamesAreSafe();
    } finally {
      SaveFiles.erase(temp);
    }
  }

  private static void fingerprintIsOfTheContents() throws IOException {
    File a = saves("savedata/main", "one", "extdata/0/x", "two"), same = saves("extdata/0/x", "two", "savedata/main", "one");
    String print = SaveFiles.fingerprint(a);
    for (File f : SaveFiles.walk(same)) assert f.setLastModified(1_000_000_000_000L);
    assert print.matches("[0-9a-f]{64}") : print;
    assert print.equals(SaveFiles.fingerprint(same)) : "dates and the order of writing do not count";
    assert !print.equals(SaveFiles.fingerprint(saves("savedata/main", "onE", "extdata/0/x", "two"))) : "one byte";
    assert !print.equals(SaveFiles.fingerprint(saves("savedata/main2", "one", "extdata/0/x", "two"))) : "one name";
    assert !SaveFiles.fingerprint(saves("savedata/a", "bc")).equals(SaveFiles.fingerprint(saves("savedata/ab", "c"))) : "name and contents apart";
    assert print.equals(SaveFiles.fingerprint(saves("savedata/main", "one", "extdata/0/x", "two", "savestates/1.bin", "s"))) : "savestates stay out";
    // the value itself, worked out apart: another one in a next version would take every synced save for a changed one
    assert SaveFiles.fingerprint(saves("savedata/q", "qqq", "savedata/b", "bbb", "savedata/z", "zzz", "savedata/a", "aaa", "savedata/m", "mmm",
        "savedata/k", "kkk", "savedata/d", "ddd", "savedata/x", "xxx", "extdata/1/é", "two"))
        .equals("4250362b684b7419310881b9cec38ff8ff5dee01d35c9508a105349a979f4b34");
    assert SaveFiles.fingerprint(saves()) == null;
    assert SaveFiles.fingerprint(new File(temp, "absent")) == null;
    assert SaveFiles.fingerprint(saves("savestates/1.bin", "s")) == null : "nothing a cloud keeps";
  }

  private static void cloudKeepsTheSaveOfADsGame() throws IOException {
    File a = saves("game.sav", "one"), game = game();
    assert SaveFiles.fingerprint(a) != null : "left out";
    assert !SaveFiles.fingerprint(a).equals(SaveFiles.fingerprint(saves("game.sav", "two")));
    assert SaveFiles.importZip(game, "d1", "Game", new ByteArrayInputStream(cloud(a, "d1"))) == 1;
    assert SaveFiles.fingerprint(new File(game, "user")).equals(SaveFiles.fingerprint(a));
    SaveFiles.importZip(game, "d1", "Game", new ByteArrayInputStream(cloud(saves("game.sav", "two"), "d1")));
    assert "two".equals(SaveFiles.text(new File(game, "user/game.sav"))) : "the older one stays";
  }

  private static void cloudZipComesBackTheSame() throws IOException {
    File a = saves("savedata/main", "one", "extdata/0/é", "two", "sdmc/big", "no");
    File zip = file(cloud(a, "t1"));
    assert SaveFiles.inspectCloud("t1", zip, new File(temp, "work")).equals(SaveFiles.fingerprint(a));
    assert !new File(temp, "work").exists() : "its temporary folder stays";
    File game = game();
    assert SaveFiles.importZip(game, "t1", "Game", new ByteArrayInputStream(cloud(a, "t1"))) == 2;
    assert SaveFiles.fingerprint(new File(game, "user")).equals(SaveFiles.fingerprint(a));
    assert !new File(game, "user/sdmc").exists() : "the zip carried more than a cloud keeps";
    assert !new File(game, "user/Trinuki-cloud.txt").exists();
  }

  private static void cloudZipLeavesTheOtherFoldersAlone() throws IOException {
    File game = game("savedata/main", "old", "savestates/1.bin", "state", "sdmc/deep/x", "card", "loose", "file");
    File state = new File(game, "user/savestates/1.bin");
    assert state.setLastModified(1_000_000_000_000L);
    SaveFiles.importZip(game, "t1", "Game", new ByteArrayInputStream(cloud(saves("savedata/main", "new"), "t1")));
    assert "new".equals(SaveFiles.text(new File(game, "user/savedata/main")));
    assert "state".equals(SaveFiles.text(state)) && state.lastModified() == 1_000_000_000_000L;
    assert "card".equals(SaveFiles.text(new File(game, "user/sdmc/deep/x")));
    assert "file".equals(SaveFiles.text(new File(game, "user/loose")));
    File[] backups = new File(game, "backups").listFiles();
    assert backups.length == 1;
    SaveFiles.importZip(game, "t1", "Game", Files.newInputStream(backups[0].toPath()));
    assert "old".equals(SaveFiles.text(new File(game, "user/savedata/main"))) : "the backup brings the replaced saves back";
  }

  private static void cloudZipReplacesEveryCloudFolder() throws IOException {
    File game = game("savedata/main", "old", "extdata/0/gone", "x");
    // a folder a cloud does not keep, in a cloud's zip: not taken
    byte[] zip = zip("Trinuki-saves.txt", "t1\nGame\n", "Trinuki-cloud.txt", "2\n", "savedata/main", "new", "sdmc/y", "no");
    SaveFiles.importZip(game, "t1", "Game", new ByteArrayInputStream(zip));
    assert !new File(game, "user/extdata/0/gone").exists();
    assert !new File(game, "user/sdmc/y").exists();
  }

  private static void wrongZipsChangeNothing() throws IOException {
    byte[] good = cloud(saves("savedata/a", "1", "savedata/b", "2"), "t1");
    String[] label = {"Trinuki-saves.txt", "t1\nGame\n", "Trinuki-cloud.txt"};
    refused("of another game", cloud(saves("savedata/a", "1"), "t2"));
    refused("cut in a file", Arrays.copyOf(good, good.length / 3));
    refused("cut between two files", zip(label[0], label[1], label[2], "2\n", "savedata/a", "1"));
    refused("a path out", zip(label[0], label[1], label[2], "1\n", "../x", "1"));
    refused("no saves", zip(label[0], label[1], label[2], "0\n"));
    refused("no count", zip(label[0], label[1], label[2], "many\n", "savedata/a", "1"));
    refused("only folders a cloud does not keep", zip(label[0], label[1], label[2], "1\n", "sdmc/a", "1"));
    refused("no zip", "hello".getBytes(StandardCharsets.UTF_8));
    // a whole export put in the cloud's folder by hand would replace everything: not the cloud's
    assert fails(() -> SaveFiles.inspectCloud("t1", file(zip(label[0], label[1], "savedata/a", "1")), new File(temp, "work")));
    assert fails(() -> SaveFiles.inspectCloud("t1", file(zip(label[2], "1\n", "savedata/a", "1")), new File(temp, "work"))) : "whose saves, not told";
    assert fails(() -> SaveFiles.exportCloud(saves("sdmc/a", "1"), "t1", "Game", new ByteArrayOutputStream())) : "nothing to send";
  }

  private static void refused(String what, byte[] zip) throws IOException {
    File game = game("savedata/main", "mine", "sdmc/x", "card");
    assert fails(() -> SaveFiles.inspectCloud("t1", file(zip), new File(temp, "work"))) : "inspected: " + what;
    assert !new File(temp, "work").exists() : "its temporary folder stays: " + what;
    assert fails(() -> SaveFiles.importZip(game, "t1", "Game", new ByteArrayInputStream(zip))) : "imported: " + what;
    assert "mine".equals(SaveFiles.text(new File(game, "user/savedata/main"))) && "card".equals(SaveFiles.text(new File(game, "user/sdmc/x"))) : what;
    assert SaveFiles.walk(game).size() == 2 : "left behind: " + what;
  }

  private static void exportedZipStillReplacesEverything() throws IOException {
    File game = game("savedata/main", "old", "sdmc/x", "card");
    SaveFiles.importZip(game, "t1", "Game", new ByteArrayInputStream(zip("Trinuki-saves.txt", "t1\nGame\n", "savedata/main", "new")));
    assert "new".equals(SaveFiles.text(new File(game, "user/savedata/main")));
    assert !new File(game, "user/sdmc/x").exists();
  }

  private static void cloudNamesAreSafe() {
    assert SaveFiles.cloudPath("A: B/C?", "t1").equals("/A B C [t1].zip") : SaveFiles.cloudPath("A: B/C?", "t1");
    assert SaveFiles.cloudPath("???", "t1").equals("/Game [t1].zip");
    assert SaveFiles.cloudPath("Pokémon 日本_1-2", "t1").equals("/Pokémon 日本_1-2 [t1].zip");
    String wide = new String(Character.toChars(0x20000)); // a letter of two chars
    assert SaveFiles.cloudPath("a".repeat(59) + wide, "t1").equals("/" + "a".repeat(59) + " [t1].zip") : "a letter cut in half";
    assert SaveFiles.cloudPath("a".repeat(59) + " b", "t1").equals("/" + "a".repeat(59) + " [t1].zip") : "a space at the cut";
  }

  // ---- helpers

  private interface Task { void run() throws IOException; }

  private static boolean fails(Task t) {
    try {
      t.run();
      return false;
    } catch (IOException e) {
      return true;
    }
  }

  private static byte[] cloud(File saves, String name) throws IOException {
    ByteArrayOutputStream out = new ByteArrayOutputStream();
    SaveFiles.exportCloud(saves, name, "Game", out);
    return out.toByteArray();
  }

  private static byte[] zip(String... namesAndTexts) throws IOException {
    ByteArrayOutputStream out = new ByteArrayOutputStream();
    try (ZipOutputStream zip = new ZipOutputStream(out)) {
      for (int i = 0; i < namesAndTexts.length; i += 2) {
        zip.putNextEntry(new ZipEntry(namesAndTexts[i]));
        zip.write(namesAndTexts[i + 1].getBytes(StandardCharsets.UTF_8));
        zip.closeEntry();
      }
    }
    return out.toByteArray();
  }

  private static File file(byte[] contents) throws IOException {
    return Files.write(new File(temp, "file.zip").toPath(), contents).toFile();
  }

  /** A game's folder whose user/ holds these files. */
  private static File game(String... namesAndTexts) throws IOException {
    File game = new File(temp, "game" + ++folders), user = new File(game, "user");
    fill(user, namesAndTexts);
    return game;
  }

  private static File saves(String... namesAndTexts) throws IOException {
    File f = new File(temp, "saves" + ++folders);
    fill(f, namesAndTexts);
    return f;
  }

  private static void fill(File folder, String... namesAndTexts) throws IOException {
    assert folder.mkdirs();
    for (int i = 0; i < namesAndTexts.length; i += 2) {
      File f = new File(folder, namesAndTexts[i]);
      f.getParentFile().mkdirs();
      Files.write(f.toPath(), namesAndTexts[i + 1].getBytes(StandardCharsets.UTF_8));
    }
  }
}
