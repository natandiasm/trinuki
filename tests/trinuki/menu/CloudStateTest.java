package trinuki.menu;

import static trinuki.menu.CloudState.Action.CONFLICT;
import static trinuki.menu.CloudState.Action.DOWNLOAD;
import static trinuki.menu.CloudState.Action.NOTHING;
import static trinuki.menu.CloudState.Action.UPLOAD;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

final class CloudStateTest {
  private static final String PRINT = "0123456789abcdef".repeat(4);

  public static void main(String[] args) throws IOException {
    everyCaseHasItsAction();
    File folder = Files.createTempDirectory("state").toFile();
    try {
      staysOnDisk(folder);
      damagedIsAsNeverSynced(folder);
    } finally {
      SaveFiles.erase(folder);
    }
  }

  private static void everyCaseHasItsAction() {
    // never synced on this phone
    is(NOTHING, base(null, null).decide(null, null));
    is(UPLOAD, base(null, null).decide("A", null));
    is(DOWNLOAD, base(null, null).decide(null, "r1")); // a new phone
    is(CONFLICT, base(null, null).decide("A", "r1")); // both have saves, and nothing tells which came first
    // synced at r1, with the saves A
    is(NOTHING, base("r1", "A").decide("A", "r1"));
    is(UPLOAD, base("r1", "A").decide("B", "r1")); // played here
    is(NOTHING, base("r1", "A").decide(null, "r1")); // erased here: the cloud's stay, and do not come back alone
    is(DOWNLOAD, base("r1", "A").decide("A", "r2")); // played on another phone
    is(DOWNLOAD, base("r1", "A").decide(null, "r2"));
    is(CONFLICT, base("r1", "A").decide("B", "r2")); // played on both
    is(UPLOAD, base("r1", "A").decide("A", null)); // erased in the cloud
    is(UPLOAD, base("r1", "A").decide("B", null));
    is(NOTHING, base("r1", "A").decide(null, null));
  }

  private static void staysOnDisk(File folder) throws IOException {
    CloudState s = CloudState.read(folder);
    assert s.rev == null && s.fingerprint == null && s.when == 0 && !s.pending;
    s.pending = true; // played before the first sync
    s.write(folder);
    s = CloudState.read(folder);
    assert s.rev == null && s.fingerprint == null && s.when == 0 && s.pending;
    s.rev = "015f9a1b2c3d4";
    s.fingerprint = PRINT;
    s.when = 1798843755000L;
    s.pending = false;
    s.write(folder);
    s = CloudState.read(folder);
    assert s.rev.equals("015f9a1b2c3d4") && s.fingerprint.equals(PRINT) && s.when == 1798843755000L && !s.pending;
  }

  private static void damagedIsAsNeverSynced(File folder) throws IOException {
    for (String text : new String[] {"", "garbage", "r1\n" + PRINT + "\nwhen\n0\n", "r1\n" + PRINT + "\n5\n", "r1\nshort\n5\n0\n", "\n" + PRINT + "\n5\n0\n", "r1\n\n5\n0\n"}) {
      SaveFiles.write(new File(folder, CloudState.FILE), text);
      CloudState s = CloudState.read(folder);
      assert s.rev == null && s.fingerprint == null && s.when == 0 && !s.pending : text;
    }
  }

  private static CloudState base(String rev, String fingerprint) {
    CloudState s = new CloudState();
    s.rev = rev;
    s.fingerprint = fingerprint;
    return s;
  }

  private static void is(CloudState.Action wanted, CloudState.Action got) { assert wanted == got : "wanted " + wanted + ", got " + got; }
}
