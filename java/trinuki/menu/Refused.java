package trinuki.menu;

import java.io.IOException;

/** A file that cannot be used: the message is the player's. */
class Refused extends IOException {
  Refused(String message) { super(message); }

  static final String CUT = "The file is incomplete. Copy it again and retry.";
  static final String DAMAGED = "The file is damaged. Copy it again and retry.";

  /** Encrypted, and the console keys the player gave (or did not give) do not open it: another keys file may. */
  static final class Keys extends Refused {
    Keys(String message) { super(message); }
  }
}
