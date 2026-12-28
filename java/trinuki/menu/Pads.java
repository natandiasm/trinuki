package trinuki.menu;

import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;

// The gamepads, by Bluetooth or cable alike.
final class Pads {
  private Pads() {}

  // A real one: some phones declare sensors or keys of theirs as gamepads, without its buttons.
  private static boolean real(InputDevice d) {
    if (d == null || d.isVirtual() || !d.supportsSource(InputDevice.SOURCE_GAMEPAD) || !d.supportsSource(InputDevice.SOURCE_JOYSTICK)) return false;
    boolean[] has = d.hasKeys(KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_B);
    return has[0] && has[1];
  }

  /** The first one's name; null: none. */
  static String connected() {
    for (int id : InputDevice.getDeviceIds()) {
      InputDevice d = InputDevice.getDevice(id);
      if (real(d)) return d.getName();
    }
    return null;
  }

  // The console's buttons that can be given to another of the gamepad's: their bit in PN_* (picanative/api.h), and the
  // gamepad's the engine takes for them, by its place: the 3DS has A on the right and B at the bottom.
  static final String[] NAMES = {"A", "B", "X", "Y", "L", "R", "ZL", "ZR", "START", "SELECT"};
  static final int[] BITS = {0, 1, 10, 11, 9, 8, 14, 15, 3, 2};
  private static final int[] KEYS = {KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_Y, KeyEvent.KEYCODE_BUTTON_X,
      KeyEvent.KEYCODE_BUTTON_L1, KeyEvent.KEYCODE_BUTTON_R1, KeyEvent.KEYCODE_BUTTON_L2, KeyEvent.KEYCODE_BUTTON_R2, KeyEvent.KEYCODE_BUTTON_START, KeyEvent.KEYCODE_BUTTON_SELECT};
  static final String[] PLACES = {"right button", "bottom button", "top button", "left button", "L1 / LB", "R1 / RB", "L2 / LT", "R2 / RT", "Start / Menu", "Select / View"};

  /** The place in the lists above of the button pressed; -1: none of them. */
  static int of(int keycode) {
    for (int i = 0; i < KEYS.length; ++i) if (KEYS[i] == keycode) return i;
    return -1;
  }

  /** The same for a trigger, which many gamepads only tell as an axis. */
  static int of(MotionEvent e) {
    if (!e.isFromSource(InputDevice.SOURCE_JOYSTICK)) return -1;
    if (Math.max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE)) > .6f) return of(KeyEvent.KEYCODE_BUTTON_L2);
    if (Math.max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS)) > .6f) return of(KeyEvent.KEYCODE_BUTTON_R2);
    return -1;
  }

  /** "0:1,1:0" (the console's bit : the gamepad's): for each console button, which of the gamepad's. */
  static int[] read(String text) {
    int[] map = new int[BITS.length];
    for (int i = 0; i < map.length; ++i) map[i] = i;
    for (String pair : text.split(",")) {
      String[] two = pair.split(":");
      if (two.length != 2) continue;
      int to = -1, from = -1;
      for (int i = 0; i < BITS.length; ++i) {
        if (two[0].equals(String.valueOf(BITS[i]))) to = i;
        if (two[1].equals(String.valueOf(BITS[i]))) from = i;
      }
      if (to >= 0 && from >= 0) map[to] = from;
    }
    return map;
  }

  static String write(int[] map) { // only what differs: empty, by position
    StringBuilder s = new StringBuilder();
    for (int i = 0; i < map.length; ++i) if (map[i] != i) s.append(s.length() == 0 ? "" : ",").append(BITS[i]).append(':').append(BITS[map[i]]);
    return s.toString();
  }

  /** The gamepad's button given to the console's; the one that had it takes the other's: none is lost. */
  static void give(int[] map, int console, int pad) {
    for (int i = 0; i < map.length; ++i) if (map[i] == pad) map[i] = map[console];
    map[console] = pad;
  }
}
