package trinuki.menu;

import android.app.ActivityManager;
import android.content.Context;
import android.view.Display;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

// The settings: each game's own over the ones for every game, over the defaults; and the variables they become in
// menu.txt, as the engine's menu passes them (src/menu/menu.cpp, launch).
final class Settings {
  private static final int LANGUAGE = -1; // its default is the device's, not a place in the list
  static final String FILE = "settings.txt";

  // what the engine takes during a game (patches/ctrnative-game-menu.patch), and what the app itself draws over it
  private static final List<String> LIVE = Arrays.asList("show_fps", "touch", "touch_size", "touch_seen", "scale", "ssaa", "fps",
      "texture_upscale", "anisotropy", "layout", "swap", "sharpen", "lcd", "scanlines", "stereo", "ds_scale", "ds_smooth", "ds_far", "ds_edges", "ds_round", "ds_wide", "ds_rate", "ds_pixels", "ds_mic", "ds_camera");

  static final class Option {
    final String key, name, over;
    final String[] values, texts;
    final int fallback;
    final boolean live; // changes while a game runs (GameMenu)

    Option(String key, String name, int fallback, String[] values, String[] texts, String over) {
      this.key = key;
      this.name = name;
      this.fallback = fallback;
      this.values = values;
      this.texts = texts;
      this.over = over;
      live = LIVE.contains(key) || key.startsWith("small_");
    }
  }

  private static final String ALWAYS_60 = "always60";
  private static final String[] NO_YES = {"off", "on"}, OFF_ON = {"Off", "On"};

  private static String[] v(String... s) { return s; }

  static final Option[] OPTIONS = {
    new Option("show_fps", "Show FPS", 0, NO_YES, OFF_ON,
        "A counter in the corner with the frames shown each second, those made in between by “Frame rate” included."),
    new Option("touch", "Touch controls", 0, v("auto", "on", "off"), v("Automatic", "On", "Off"),
        "The console's buttons over the game. “Automatic” hides them while a gamepad is connected. To move them, press Back during a game."),
    new Option("touch_size", "Touch controls: size", 0, v("100", "85", "70"), v("Normal", "Smaller", "Smallest"),
        "How large the buttons over the game are."),
    new Option("touch_seen", "Touch controls: visibility", 0, v("100", "70", "45"), v("Normal", "Faint", "Very faint"),
        "How much the buttons cover the game under them."),
    new Option("pad", "Controller buttons", 0, v("open"), v("Configure…"),
        "Which of your gamepad's buttons does each of the console's, by Bluetooth or cable. The same for every game."),
    new Option("scale", "Internal resolution", 0, v("auto", "1", "2", "3", "4", "5", "6", "7", "8"),
        v("Automatic", "1× (original)", "2×", "3×", "4×", "5×", "6×", "7×", "8×"),
        "How many times the 3DS's resolution. Higher is sharper and heavier. “Automatic” is 2×, and 1× for a while in scenes too heavy for this device."),
    new Option("ds_scale", "3D resolution (DS)", 0, v("auto", "1", "2", "3", "4"), v("Automatic", "1× (original)", "2×", "3×", "4×"),
        "How many times the DS's resolution, for what a DS game draws in 3D. Higher is sharper and heavier. “Automatic” is 4×; drawn by the processor, 2×, and 1× when that is too heavy for this device."),
    new Option("ds_pixels", "2D pixels (DS)", 0, v("even", "smooth", "raw"), v("Pixel AA", "Smooth", "Raw"),
        "How a DS game's 2D is enlarged. “Pixel AA” is sharp, with pixels that all look the same size. “Smooth” blends them: softer. “Raw” does not blend anything, and some pixels come out larger than others."),
    new Option("ds_smooth", "Smooth textures (DS)", 1, NO_YES, OFF_ON,
        "Blends the large squares of the textures of a DS game's 3D. Off shows them as the console did."),
    new Option("ds_far", "Calm distant textures (DS)", 0, NO_YES, OFF_ON,
        "Stops the flicker of floors and walls far away in a DS game's 3D. Only when the graphics chip draws the 3D."),
    new Option("ds_edges", "Smooth edges (DS)", 0, NO_YES, OFF_ON,
        "Draws a DS game's 3D twice as fine, then scales it down: no more jagged edges. Heavier."),
    new Option("ds_round", "Rounder models (DS)", 0, NO_YES, OFF_ON,
        "Rounds the corners of a DS game's characters and objects, in games that light them in 3D. Others stay as they are. New: small faults may show. Heavier."),
    new Option("ds_rate", "Frame rate (DS)", 0, v("own", "60", "120"), v("As the game", "60 FPS", "120 FPS"),
        "Makes a DS game's 3D move more smoothly, with frames in between its own. The game keeps its speed. Its picture comes a little later, and small faults may show. 2D games stay as they are."),
    new Option("ds_wide", "Wide view (DS)", 0, NO_YES, v("Off", "16:9"),
        "The top screen shows more of a DS game's 3D world at its sides, without stretching it. Menus and 2D games stay as they are. In some games, things may appear late at the sides."),
    new Option("ds_gpu", "3D drawn by (DS)", 0, v("on", "off"), v("Graphics chip", "Processor"),
        "What draws a DS game's 3D. The graphics chip is much faster. Try the processor if the picture has faults."),
    new Option("ds_mic", "Microphone (DS)", 0, v("on", "off"), v("When a game asks", "Off"),
        "For DS games to blow or talk into. It is only on while a game listens, and nothing is kept or sent. Off: such games hear silence."),
    new Option("ds_camera", "Cameras (DSi)", 0, v("on", "off"), v("When a game asks", "Off"),
        "For DSi games that take pictures or show you. This device's cameras are only on while a game looks through them, and nothing is sent. Off: such games see grey."),
    new Option("ssaa", "Smooth edges", 0, v("1", "2"), v("Off", "2×"),
        "Draws at twice the resolution, then scales down: no more jagged edges on 3D objects. Quite heavy."),
    new Option("fps", "Frame rate", 6, v("original", ALWAYS_60, "60", "90", "120", "144", "auto"),
        v("As the game", "Always 60 FPS", "Up to 60 FPS", "Up to 90 FPS", "Up to 120 FPS", "Up to 144 FPS", "Automatic"),
        "Above the game's own rate, the engine makes the frames in between; the game's speed does not change. “Automatic” starts at 60 and goes higher when this device holds it, lower when it does not. “Always 60 FPS” never goes lower: where it is too much for this device, the game itself slows down. “As the game” shows the game's own frames only."),
    new Option("compatible", "Compatible graphics", 0, NO_YES, OFF_ON,
        "Try it if a game closes when a 3D scene starts, which some phones' graphics drivers cause. Slower: the engine then uses one general shader in place of one for each material."),
    new Option("fast_cores", "Fast cores", 0, v("auto", "on", "off"), v("Automatic", "Always", "Never"),
        "Keeps the game and its drawing on the processor's fast cores. “Automatic” does so when Android cannot speed them up by itself."),
    new Option("texture_upscale", "Enhance textures", 0, v("1", "2", "4"), v("Off", "2×", "4×"),
        "Enlarges textures and text along their outlines instead of just stretching them."),
    new Option("anisotropy", "Anisotropic filter", 0, v("0", "2", "4", "8", "16"), v("Off", "2×", "4×", "8×", "16×"),
        "Sharper textures when seen at an angle, such as floors and roads."),
    new Option("layout", "Screen layout", 3, v("auto", "stacked", "side", "large", "top", "custom"),
        v("Automatic", "Like a 3DS", "Side by side", "Large top screen", "Top screen only", "Custom"),
        "How the console's two screens are shown on this device. “Custom” opens four options for the small screen."),
    new Option("turn", "Screen rotation", 0, NO_YES, v("Landscape", "Follow the phone"),
        "“Follow the phone” also lets the game turn upright, with the screens one above the other and smaller."),
    new Option("small_place", "Small screen: place", 0, v("right", "below", "left", "above"), v("Right", "Below", "Left", "Above"),
        "Which side of the large screen the small one goes on."),
    new Option("small_align", "Small screen: alignment", 0, v("end", "center", "start"), v("Bottom / right", "Center", "Top / left"),
        "Where the small screen lines up with the large one."),
    new Option("small_size", "Small screen: size", 0, v("50", "25", "33", "75", "100"), v("50%", "25%", "33%", "75%", "100%"),
        "The small screen's size compared to the original."),
    new Option("swap", "Swap screens", 0, NO_YES, OFF_ON,
        "The bottom screen is the large one and the top screen the small one. Good for games that use touch a lot."),
    new Option("sharpen", "Sharpen", 0, NO_YES, OFF_ON, "Sharpens the picture after it is enlarged."),
    new Option("lcd", "3DS screen colors", 0, NO_YES, OFF_ON, "Imitates the softer colors of the original screen."),
    new Option("scanlines", "Scanlines", 0, NO_YES, OFF_ON, "Darkens every other line, like an old TV."),
    new Option("stereo", "3D effect", 0, v("off", "anaglyph", "sbs"), v("Off", "Red/cyan glasses", "Side by side"),
        "The top screen in 3D, when the game draws for both eyes. “Side by side” is for VR headsets and 3D TVs."),
    new Option("language", "Game language", LANGUAGE, v("fr", "en", "es", "de", "it", "ja", "zh", "zh-tw", "ko", "nl", "pt", "ru"),
        v("French", "English", "Spanish", "German", "Italian", "Japanese", "Simplified Chinese", "Traditional Chinese", "Korean", "Dutch", "Portuguese", "Russian"),
        "The language the game is told, and the engine's pause menu. The game only changes if it has that language."),
  };

  private final File file;        // the game's, or the one for every game
  private final Settings shared;      // null: these are they
  private final Map<String, String> choices = new LinkedHashMap<>();

  private Settings(File file, Settings shared) {
    this.file = file;
    this.shared = shared;
    String text = SaveFiles.text(file);
    if (text == null) return;
    for (String line : text.split("\n")) {
      int same = line.indexOf('=');
      if (same > 0) choices.put(line.substring(0, same), line.substring(same + 1).trim());
    }
  }

  static Settings shared(Context c) {
    ActivityManager.MemoryInfo m = new ActivityManager.MemoryInfo();
    c.getSystemService(ActivityManager.class).getMemoryInfo(m);
    modest = m.totalMem < 5L << 30;
    return new Settings(new File(Game.base(c), FILE), null);
  }
  static Settings of(Context c, Game j) { return of(c, j.folder); }
  static Settings of(Context c, File folder) { return new Settings(new File(folder, FILE), shared(c)); }

  // up to 4 GB of memory: a basic phone, whose graphics chip is one too. Games start at the 3DS's own resolution there
  private static boolean modest;
  private static float displayRate = 60;

  /** The most refreshes a second of the device's display: no more frames than that are offered. */
  static void displayRate(Display display) {
    for (Display.Mode m : display.getSupportedModes()) displayRate = Math.max(displayRate, m.getRefreshRate());
  }

  private static boolean offered(Option o, int i) {
    return !o.key.equals("fps") && !o.key.equals("ds_rate") || !o.values[i].matches("[0-9]+") || Integer.parseInt(o.values[i]) <= displayRate + 1; // (59.94 is 60)
  }

  private static Option option(String key) {
    for (Option o : OPTIONS) if (o.key.equals(key)) return o;
    throw new IllegalArgumentException(key);
  }

  /** The value in force: its place in the setting's list. */
  int index(Option o) {
    String v = choices.get(o.key);
    for (int i = 0; v != null && i < o.values.length; ++i) if (o.values[i].equals(v) && offered(o, i)) return i;
    if (shared != null) return shared.index(o);
    if (modest && o.key.equals("scale")) return 1;
    if (o.fallback != LANGUAGE) return o.fallback;
    // the device's own; English when the engine does not have it
    Locale device = Locale.getDefault();
    String language = device.getLanguage(), region = device.getCountry();
    if (language.equals("zh") && (device.getScript().equals("Hant") || region.equals("TW") || region.equals("HK") || region.equals("MO"))) language = "zh-tw";
    int english = 0;
    for (int i = 0; i < o.values.length; ++i) {
      if (o.values[i].equals(language)) return i;
      if (o.values[i].equals("en")) english = i;
    }
    return english;
  }

  String value(String key) {
    Option o = option(key);
    return o.values[index(o)];
  }

  /** A choice that is no list's: as written, or empty. */
  String raw(String key) {
    String v = choices.get(key);
    return v != null ? v : shared != null ? shared.raw(key) : "";
  }

  void put(String key, String value) throws IOException {
    if (value.isEmpty()) choices.remove(key);
    else choices.put(key, value);
    write();
  }

  boolean ownValue(Option o) { return choices.containsKey(o.key); }
  boolean hasOwn() { return !choices.isEmpty(); }

  void change(Option o, int step) throws IOException {
    int n = o.values.length, i = index(o);
    do i = ((i + step) % n + n) % n; while (!offered(o, i));
    choices.put(o.key, o.values[i]);
    write();
  }

  void reset() throws IOException {
    choices.clear();
    write();
  }

  private void write() throws IOException {
    StringBuilder s = new StringBuilder();
    for (Map.Entry<String, String> e : choices.entrySet()) s.append(e.getKey()).append('=').append(e.getValue()).append('\n');
    SaveFiles.write(file, s.toString());
  }

  // what a DS game has of them
  private static final List<String> DS = Arrays.asList("show_fps", "touch", "touch_size", "touch_seen", "pad", "layout", "turn", "ds_pixels", "ds_scale", "ds_smooth", "ds_far", "ds_edges", "ds_round", "ds_wide", "ds_rate", "ds_gpu", "ds_mic", "ds_camera");

  /** The rows shown: the small screen's four only with the custom layout. ds: for a DS game; null: for all games. */
  List<Option> visibleOnes(Boolean ds) {
    List<Option> l = new ArrayList<>();
    boolean own = value("layout").equals("custom");
    for (Option o : OPTIONS) {
      boolean small = o.key.startsWith("small_") || o.key.equals("swap");
      if (small ? own : ds == null || (ds ? DS.contains(o.key) : !o.key.startsWith("ds_"))) l.add(o);
    }
    return l;
  }

  /** NAME=value, one a line, as menu.txt takes them; an empty value unsets the variable (the game as it is). */
  List<String> variables() {
    List<String> l = new ArrayList<>();
    boolean open = value("scale").equals("auto"); // the engine lowers it where the GPU cannot keep up
    l.add("CTRN_SCALE=" + (open ? "2" : value("scale")));
    l.add("PN_SCALE_DROPS=" + (open ? "1" : ""));
    l.add("CTRN_LAYOUT=" + value("layout"));
    l.add("CTRN_LANG=" + value("language"));
    float[][] screens = value("layout").equals("custom") ? screens(400, 320, 240) : null;
    l.add("CTRN_LAYOUT_TOP=" + (screens == null ? "" : list(screens[0])));
    l.add("CTRN_LAYOUT_BOTTOM=" + (screens == null ? "" : list(screens[1])));
    StringBuilder effects = new StringBuilder();
    for (String e : new String[] {"sharpen", "lcd", "scanlines"})
      if (value(e).equals("on")) effects.append(effects.length() == 0 ? "" : ",").append(e);
    l.add("CTRN_EFFECTS=" + effects);
    l.add("PN_GENERIC_ONLY=" + (value("compatible").equals("on") ? "1" : ""));
    // the engine's own touch buttons off (the app draws its own), and what it compiles told in host.log: GameActivity shows it
    l.add("PN_TOUCH_PAD=0");
    l.add("PN_LOG_SLOW=1");
    // one cache for all the pipelines is written only when the engine calls itself idle, which it never does in a game:
    // everything was compiled again at the next start. Each pipeline is kept as soon as it is ready instead
    l.add("PN_ONE_PIPELINE_CACHE=0");
    l.add("CTRN_FAST_CORES=" + (value("fast_cores").equals("on") ? "1" : value("fast_cores").equals("off") ? "0" : ""));
    l.add("PN_ANISOTROPY=" + orElse(value("anisotropy"), "0"));
    l.add("CTRN_STEREO=" + orElse(value("stereo"), "off"));
    l.add("PN_TEXTURE_UPSCALE=" + orElse(value("texture_upscale"), "1"));
    l.add("CTRN_SSAA=" + orElse(value("ssaa"), "1"));
    l.add("CTRN_PAD_REMAP=" + raw("pad"));
    boolean always = value("fps").equals(ALWAYS_60);
    l.add("CTRN_FPS=" + (always ? "60" : orElse(value("fps"), "original")));
    l.add("CTRN_FPS_ALWAYS=" + (always ? "1" : ""));
    // the engine has no counter on the screen, but writes its rate to host.log each second: GameActivity shows it
    l.add("CTRN_SHOW_RATES=1");
    // for a while: what each of the game's threads waits for, a share of each 10 s, in host.log (where a game that is
    // slow while the processor and the GPU are both half idle loses its time)
    l.add("CTRN_WAIT_STATS=10");
    return l;
  }

  private static String orElse(String value, String nothing) { return value.equals(nothing) ? "" : value; }

  private static String list(float[] r) {
    StringBuilder s = new StringBuilder();
    for (float f : r) s.append(s.length() == 0 ? "" : ",").append(Math.round(f * 100) / 100f);
    return s.toString();
  }

  static final int DS_WIDE = 342; // the top screen's width with the wide view (nds/src/ds.hpp, kSide)

  /** Where a DS's two screens go, in its pixels: top, bottom (null: not shown). wide: the place for them is wider than tall. */
  float[][] dsScreens(boolean wide) {
    float w = 256, h = 192, up = value("ds_wide").equals("on") ? DS_WIDE : w; // the top screen's
    switch (value("layout")) {
      case "custom": return screens(up, w, h);
      case "large": return wide ? new float[][] {{0, 0, up, h}, {up, 0, w / 2, h / 2}} // (at the top: A, B, X and Y are under it)
          : new float[][] {{0, 0, up, h}, {(up - w) / 2, h, w, h}};
      case "top": return new float[][] {{0, 0, up, h}, null};
      case "stacked": return new float[][] {{0, 0, up, h}, {(up - w) / 2, h, w, h}};
      case "side": return new float[][] {{0, 0, up, h}, {up, 0, w, h}};
      default: return new float[][] {{0, 0, up, h}, wide ? new float[] {up, 0, w, h} : new float[] {(up - w) / 2, h, w, h}};
    }
  }

  // the custom layout: where the two screens go, in the console's pixels (menu.cpp, arrange): top, bottom
  private float[][] screens(float top, float bottom, float tall) {
    boolean swapped = value("swap").equals("on");
    String t = value("small_size"), place = value("small_place"), align = value("small_align");
    float part = t.equals("33") ? 1 / 3f : Integer.parseInt(t) / 100f;
    float gl = swapped ? bottom : top, pl = (swapped ? top : bottom) * part, pa = tall * part;
    float onto = align.equals("end") ? 1 : align.equals("center") ? .5f : 0;
    float[] large = {0, 0, gl, tall}, small = {0, 0, pl, pa};
    switch (place) {
      case "right": small[0] = gl; small[1] = (tall - pa) * onto; break;
      case "below": small[1] = tall; small[0] = (gl - pl) * onto; break;
      case "left": small[0] = -pl; small[1] = (tall - pa) * onto; break;
      default: small[1] = -pa; small[0] = (gl - pl) * onto; break;
    }
    return swapped ? new float[][] {small, large} : new float[][] {large, small};
  }
}
