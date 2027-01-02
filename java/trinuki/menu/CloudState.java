package trinuki.menu;

import java.io.File;
import java.io.IOException;

// What a game's saves were when this phone and the cloud last had the same: from it, which side changed since. Kept in
// the game's folder.
final class CloudState {
  static final String FILE = "cloud.txt";

  enum Action { NOTHING, UPLOAD, DOWNLOAD, CONFLICT }

  String rev, fingerprint; // the cloud's file and the saves it holds; null: never synced
  long when; // the last sync, ms
  boolean pending; // played since

  static CloudState read(File game) {
    CloudState s = new CloudState();
    String text = SaveFiles.text(new File(game, FILE));
    if (text == null || !text.matches("(\\w+\n[0-9a-f]{64}|\n)\n\\d{1,18}\n[01]\n")) return s;
    String[] lines = text.split("\n");
    if (!lines[0].isEmpty()) {
      s.rev = lines[0];
      s.fingerprint = lines[1];
    }
    s.when = Long.parseLong(lines[2]);
    s.pending = lines[3].equals("1");
    return s;
  }

  void write(File game) throws IOException {
    SaveFiles.write(new File(game, FILE), (rev == null ? "\n" : rev + "\n" + fingerprint) + "\n" + when + "\n" + (pending ? 1 : 0) + "\n");
  }

  /** What to do with the saves here (their fingerprint) and the cloud's (their rev); null: none there. */
  Action decide(String local, String remote) {
    if (remote == null) return local == null ? Action.NOTHING : Action.UPLOAD;
    boolean changedHere = local != null && !local.equals(fingerprint);
    if (remote.equals(rev)) return changedHere ? Action.UPLOAD : Action.NOTHING; // (erased here: the cloud's stay)
    return changedHere ? Action.CONFLICT : Action.DOWNLOAD;
  }
}
