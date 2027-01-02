package trinuki.menu;

import java.util.ArrayDeque;
import java.util.Random;

// a phone's sound taken in steps of several sizes, pictures of several weights: all are shown, and the sound never stops
public class DsPaceTest {
  public static void main(String[] args) {
    for (int step : new int[] {4, 10, 20, 30, 40, 46})
      for (double cost : new double[] {3, 5.8, 9.5, 12})
        for (int many = 1; many <= 2; ++many) {
          Random chance = new Random(1);
          final double BUFFER = Math.max(4 * DsPace.PICTURE, 2e6 * step) + 2 * DsPace.PICTURE; // (as DsActivity asks for it)
          DsPace pace = new DsPace();
          double waiting = BUFFER - DsPace.PICTURE, clock = 1.0003; // (the sound's clock is never quite the phone's)
          long now = 1_000_000_000, start = now, taken = now, size = step * 1_000_000L, free = 0;
          int made = 0, shown = 0, silent = 0, seconds = 60;
          ArrayDeque<Long> ready = new ArrayDeque<>();
          while (now - start < seconds * 1_000_000_000L) {
            now = Math.max(now, pace.begin(now, (long) waiting, (long) (BUFFER / 2)));
            now += (long) (Math.max(2, cost * (1 + .25 * chance.nextGaussian()) + (chance.nextInt(60) == 0 ? 9 : 0)) * 1e6);
            for (; taken + size <= now; taken += size) {
              waiting -= size * clock;
              if (waiting < 0) { waiting = 0; ++silent; }
            }
            // what the screen showed meanwhile: of those whose time came, the newest
            while (!ready.isEmpty() && ready.peek() <= now) {
              long at = Math.max(ready.poll(), free);
              while (!ready.isEmpty() && ready.peek() <= at) ready.poll();
              ++shown;
              free = at + 2_000_000;
            }
            for (int i = 0; i < many; ++i) ready.add(pace.show(now, many));
            ++made;
            waiting += DsPace.PICTURE;
            for (; waiting > BUFFER; taken += size) { // no room: the game waits until some was taken
              now = Math.max(now, taken + size);
              waiting -= size * clock;
            }
          }
          String what = String.format("steps of %d ms, %.1f ms a picture, %d each: made %.1f/s, shown %.1f/s, silent %d", step, cost, many, made / (double) seconds, shown / (double) seconds, silent);
          if (args.length > 0) System.out.println(what);
          assert made > 59 * seconds && made < 61 * seconds : what;
          assert shown > .985 * made * many : what;
          assert silent == 0 : what;
        }
  }
}
