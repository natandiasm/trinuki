package trinuki.menu;

import android.graphics.Canvas;
import android.graphics.RectF;

import java.io.IOException;
import java.util.Arrays;
import java.util.List;

// Who made what the app carries, under which license: each opens the license's full text (from the APK's assets/licenses,
// which build.sh fills), or the project's page when the APK has no text of it.
final class Credits extends Page {
  private static final float HEIGHT = 84, STEP = 94;
  // name, by whom and what for, license, text in assets/licenses (or ""), page
  private static final String[][] ALL = {
    {"Trinuki", "natandiasm. This app", "MIT", "trinuki.txt", "https://github.com/natandiasm/trinuki"},
    {"ctrnative", "zeranemesis. Turns 3DS games into native programs", "MIT", "ctrnative.txt", "https://github.com/zeranemesis/ctrnative"},
    {"3dsrecomp", "zeranemesis. Translates a game's code to C", "MIT", "3dsrecomp.txt", "https://github.com/zeranemesis/3dsrecomp"},
    {"Ponpoko", "The graphics engine, based on picanative by zeranemesis", "MIT", "ponpoko.txt", "https://github.com/zeranemesis/picanative"},
    {"Dawn and Tint", "The Dawn & Tint Authors. WebGPU over Vulkan", "BSD 3-Clause", "dawn.txt", "https://dawn.googlesource.com/dawn"},
    {"SDL", "Sam Lantinga and contributors. Window, sound, gamepads", "zlib", "sdl.txt", "https://libsdl.org"},
    {"Zig", "Zig contributors. The compiler on the phone", "MIT", "zig.txt", "https://ziglang.org"},
    {"LLVM: clang and lld", "LLVM Project. Inside Zig", "Apache 2.0 with LLVM exceptions", "llvm.txt", "https://llvm.org"},
    {"CPython", "Python Software Foundation. Runs the preparation", "PSF License", "python.txt", "https://www.python.org"},
    {"Chaquopy", "Chaquo Ltd and contributors. Python built for Android", "MIT", "chaquopy.txt", "https://chaquo.com/chaquopy/"},
    {"Noto Sans JP", "Google. The games' shared font", "SIL Open Font License 1.1", "noto.txt", "https://github.com/notofonts/noto-cjk"},
    {"arm-recomp-core", "Matthew Stanley. Reads a DS game's code", "MIT", "arm-recomp-core.txt", "https://github.com/mstan/arm-recomp-core"},
    {"FreeBIOS", "Gilead Kutnick. The DS's built-in functions", "BSD 2-Clause", "freebios.txt", "https://github.com/melonDS-emu/melonDS/tree/master/freebios"},
    {"Teakra", "Weiyi Wang. The DSi's sound processor", "MIT", "teakra.txt", "https://github.com/wwylele/teakra"},
    {"SM64DS DX", "The idea of rounding a DS game's models", "MIT", "", "https://github.com/SM64DS-DX/sm64ds-dx"},
    {"Android NDK", "Google. Its headers", "Apache 2.0", "", "https://developer.android.com/ndk"},
    {"Pocket Native", "whovian64 and contributors. Ideas for the graphics engine", "MIT", "", "https://github.com/whovian64/pocket-native"},
  };
  private List<String> texts = Arrays.asList();

  Credits(MenuView t) { super(t); }

  @Override void arrive() {
    try {
      texts = Arrays.asList(t.owner.getAssets().list("licenses"));
    } catch (IOException e) {
      texts = Arrays.asList();
    }
  }

  @Override void build(float x0, float x1) {
    window = new RectF(x0 + 40, 128, x1 - 40, 640);
    float y = window.top + 18;
    for (String[] e : ALL) {
      boolean text = !e[3].isEmpty() && texts.contains(e[3]);
      if (!text && e[3].equals("ponpoko.txt")) continue; // an APK with the official engine
      Runnable does = text ? () -> t.open(new LicensePage(t, e[0], e[2], e[3])) : () -> t.owner.web(e[4]);
      Item it = new Item(new RectF(window.left + 22, y, window.right - 24, y + HEIGHT), e[0] + ", " + e[2], does, (c, r, focus, a) -> {
        d.keycap(c, r, 18, a);
        d.drawGlyph(c, text ? Art.Glyph.PAGE : Art.Glyph.EXIT, r.left + 40, r.centerY(), 40, text ? Art.BLUE : Art.GREY);
        float l = r.width() - 90 - 330;
        d.text(c, e[0], r.left + 78, r.top + 36, 26, Art.INK, true, Art.LEFT, l);
        d.text(c, e[1], r.left + 78, r.top + 64, 19, Art.GREY, false, Art.LEFT, l);
        d.text(c, e[2], r.right - 24, r.top + 36, 22, Art.INK, true, Art.RIGHT, 310);
        d.text(c, text ? "Read the license" : "Open the page", r.right - 24, r.top + 64, 19, Art.GREY, false, Art.RIGHT, 310);
      });
      it.scrolls = true;
      items.add(it);
      y += STEP;
    }
    // last, the help it was made with
    y += 6;
    limit = Math.max(0, y + 70 - window.bottom);
    hints.add(new Hint('A', "Open", () -> { if (item() != null) item().does.run(); }));
    hints.add(new Hint('B', "Back", this::back));
  }

  @Override void draw(Canvas c, float w, float x0, float x1) {
    SettingsPage.heading(c, d, "Licenses and credits", "what Trinuki is made with", x0, x1);
    d.tray(c, window);
    c.save();
    c.clipRect(window.left + 3, window.top + 4, window.right - 3, window.bottom - 4);
    paintItems(c, true);
    float y = window.top + 18 + count() * STEP + 6 - scroll;
    d.paragraph(c, "Developed by natandiasm, with AI (Claude, through Claude Code) used as a tool; every change is reviewed before it is published.",
        window.left + 30, y, window.width() - 60, 20, Art.GREY, false, Art.CENTERED, 3);
    c.restore();
    SettingsPage.scrollBar(c, this);
    paintItems(c, false);
  }

  private int count() {
    int n = 0;
    for (Item i : items) if (i.scrolls) ++n;
    return n;
  }
}
