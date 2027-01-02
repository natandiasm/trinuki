package trinuki.menu;

/**
 * When each picture of a DS game is made, and when it is shown. A clock sets the pace, one picture after another at even
 * times; the sound only nudges it, so that there is always about as much of it waiting to be played. (Were the sound to
 * set the pace, as it takes all it can hold at once, several pictures would be made in a row, then none for a while.)
 */
final class DsPace {
  static final double PICTURES = 33513982.0 / 560190; // a second: the console's own
  static final long PICTURE = (long) (1e9 / PICTURES);
  private static final double MOST = .01;             // no more than that faster or slower: not seen, and the sound itself does not change
  private static final long LATE = 50_000_000;        // what is caught up at most

  private double level = -1;
  private long next, last;
  private double apart;

  /** When to begin the next picture, maybe already past. waiting: the sound not played yet, in nanoseconds; -1: not known. wanted: what it should be, on average. */
  long begin(long now, long waiting, long wanted) {
    double nudge = 0;
    if (waiting < 0) level = -1;
    else {
      level = level < 0 ? waiting : level + (waiting - level) / 64; // it goes down in large steps on many phones: their average
      nudge = Math.max(-MOST, Math.min(MOST, (level / wanted - 1) * 2 * MOST));
    }
    next = next == 0 ? now : Math.max(next + (long) (PICTURE * (1 + nudge)), now - LATE);
    return next;
  }

  /** The sound ran out, and silence was put in its place. */
  void refilled() { level = -1; }

  /** When to show a picture just made, one of `many` made together: evenly after the one before, and never before it. */
  long show(long now, int many) {
    long at = last + (long) apart;
    last = last == 0 || at < now ? now : Math.min(at, Math.max(last, now + 2 * PICTURE));
    apart = PICTURE / (double) many * .998;           // a little faster than they come, so that the wait goes down again after a slow one
    return last;
  }
}
