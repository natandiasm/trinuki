package trinuki.menu;

// The sentences said in more than one place.
final class Texts {
  static final String[] STEPS = {"Copying the ROM", "Unpacking the tools", "Translating the game's code", "Compiling", "Linking the module", "Putting the module in place"};

  static String status(Work t) {
    String s = STEPS[t.phase.ordinal()];
    if (t.phase == Work.Phase.COPYING) s = SaveFiles.sizeText(t.finished) + (t.total > 0 ? " of " + SaveFiles.sizeText(t.total) : "");
    if (t.phase == Work.Phase.COMPILING) s += ": " + t.finished + " of " + t.total;
    long left = t.left();
    return left < 0 ? s : s + "  ·  " + remaining(left);
  }

  static String remaining(long seconds) {
    if (seconds < 60) return "less than 1 min left";
    if (seconds < 3600) return "about " + (seconds + 30) / 60 + " min left";
    return "about " + seconds / 3600 + " h " + seconds % 3600 / 60 + " min left";
  }
}
