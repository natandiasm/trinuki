package trinuki.menu;

import android.app.Activity;
import android.graphics.Typeface;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.IOException;
import java.util.function.Consumer;

// Android's back button in a game: this game's settings that change while it runs, beside the picture they change, and
// the way out. Views of the system's, not the menu's own: the game goes on under them.
final class GameMenu extends FrameLayout {
  private static final int INK = 0xFF3A3B42, GREY = 0xFF62636C, GREEN = 0xFF0B7F59, RED = 0xFFDB4A3F;

  /** The activity under it. */
  interface Over {
    int dp(float n);
    void resumeGame();
    void moveButtons();
    void exit();
    default void fold() {}                // a DS closed for a moment, then opened
  }

  private final Activity game;
  private final Over over;
  private final boolean ds;
  private final Settings settings;
  private final Consumer<String> changed;
  private final LinearLayout list;
  private final ScrollView scroll;
  private final View goesOn;

  /** changed: told the key of each setting as the player changes it. */
  GameMenu(Activity game, Over over, Settings settings, boolean ds, Consumer<String> changed) {
    super(game);
    this.game = game;
    this.over = over;
    this.ds = ds;
    this.settings = settings;
    this.changed = changed;
    setBackgroundColor(0x40202128);
    setClickable(true);
    LinearLayout box = new LinearLayout(game);
    box.setOrientation(LinearLayout.VERTICAL);
    box.setPadding(dp(14), dp(10), dp(14), dp(12));
    box.setBackground(GameActivity.backdrop(0xF5F6F6F9, 0, dp(18)));
    box.setClickable(true);
    box.addView(text("Game menu", 19, INK, true), wide(0));
    list = new LinearLayout(game);
    list.setOrientation(LinearLayout.VERTICAL);
    scroll = new ScrollView(game);
    scroll.addView(list);
    box.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
    TextView warning = text("Leaving loses what you did not save inside the game.", 12, GREY, false);
    warning.setGravity(Gravity.CENTER);
    box.addView(warning, wide(6));
    LinearLayout ends = new LinearLayout(game);
    goesOn = GameActivity.button(game, "Continue", GREEN, over::resumeGame);
    ends.addView(goesOn, half());
    ends.addView(GameActivity.button(game, "Leave game", RED, over::exit), half());
    box.addView(ends, wide(6));
    FrameLayout.LayoutParams where = new FrameLayout.LayoutParams(dp(372), ViewGroup.LayoutParams.MATCH_PARENT, Gravity.END);
    where.setMargins(dp(10), dp(10), dp(10), dp(10));
    addView(box, where);
    setOnClickListener(v -> over.resumeGame()); // beside the panel
    fill();
  }

  void focus() { goesOn.requestFocus(); }

  private int dp(float n) { return over.dp(n); }

  private TextView text(String s, float size, int color, boolean strong) {
    TextView t = new TextView(game);
    t.setText(s);
    t.setTextSize(size);
    t.setTextColor(color);
    if (strong) t.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
    return t;
  }

  private LinearLayout.LayoutParams wide(int above) {
    LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    p.topMargin = dp(above);
    return p;
  }

  private LinearLayout.LayoutParams half() {
    LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, dp(46), 1);
    p.setMargins(dp(3), 0, dp(3), 0);
    return p;
  }

  private void fill() {
    list.removeAllViews();
    head("Picture");
    for (Settings.Option o : settings.visibleOnes(ds)) if (o.live && !o.key.startsWith("touch") && !o.key.equals("ds_mic") && !o.key.equals("ds_camera")) row(o);
    head("Touch controls");
    for (Settings.Option o : settings.visibleOnes(ds)) if (o.live && o.key.startsWith("touch")) row(o);
    if (!settings.value("touch").equals("off")) list.addView(GameActivity.button(game, "Move the touch buttons", INK, over::moveButtons), sized(46));
    if (ds) {
      head("Console");
      for (Settings.Option o : settings.visibleOnes(true)) if (o.key.equals("ds_mic") || o.key.equals("ds_camera")) row(o);
      list.addView(GameActivity.button(game, "Close the DS for a moment", INK, over::fold), sized(46));
      TextView why = text("For the games that ask you to close it.", 12, GREY, false);
      why.setPadding(dp(6), 0, dp(6), dp(2));
      list.addView(why);
    }
    TextView rest = text("The other settings are in the app's menu, for the next start.", 12, GREY, false);
    rest.setPadding(dp(6), dp(6), dp(6), dp(4));
    list.addView(rest);
  }

  private LinearLayout.LayoutParams sized(int height) {
    LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(height));
    p.setMargins(dp(3), dp(3), dp(3), dp(3));
    return p;
  }

  // among one game's settings, which console they are for goes without saying
  private String label(Settings.Option o) { return ds ? o.name.replace(" (DS)", "") : o.name; }

  private void head(String name) {
    TextView t = text(name, 13, GREEN, true);
    t.setPadding(dp(6), dp(8), 0, dp(2));
    list.addView(t);
  }

  // a name, and its value between two arrows; a gamepad's left and right change it too
  private void row(Settings.Option o) {
    LinearLayout r = new LinearLayout(game);
    r.setGravity(Gravity.CENTER_VERTICAL);
    r.setPadding(dp(12), 0, dp(2), 0);
    r.setBackground(GameActivity.rowBackdrop(dp(12)));
    r.setFocusable(true);
    r.setTag(o.key);
    r.setContentDescription(label(o) + ": " + o.texts[settings.index(o)]);
    TextView name = text(label(o).replace("Touch controls: size", "Size").replace("Touch controls: visibility", "Visibility").replace("Small screen: ", "Small: "), 14, INK, true);
    name.setMaxLines(2);
    r.addView(name, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
    r.addView(arrow("◀", "Previous", o, -1));
    TextView value = text(o.texts[settings.index(o)], 13, settings.ownValue(o) ? GREEN : INK, true);
    value.setGravity(Gravity.CENTER);
    value.setMaxLines(2);
    r.addView(value, new LinearLayout.LayoutParams(dp(112), ViewGroup.LayoutParams.WRAP_CONTENT));
    r.addView(arrow("▶", "Next", o, 1));
    r.setOnClickListener(v -> change(o, 1));
    r.setOnKeyListener((v, code, e) -> {
      if (code != KeyEvent.KEYCODE_DPAD_LEFT && code != KeyEvent.KEYCODE_DPAD_RIGHT) return false;
      if (e.getAction() == KeyEvent.ACTION_DOWN) change(o, code == KeyEvent.KEYCODE_DPAD_LEFT ? -1 : 1);
      return true;
    });
    list.addView(r, sized(46));
  }

  private View arrow(String sign, String says, Settings.Option o, int step) {
    TextView t = text(sign, 15, 0xFF6F9FC4, true);
    t.setGravity(Gravity.CENTER);
    t.setContentDescription(says + ": " + label(o));
    t.setOnClickListener(v -> change(o, step));
    t.setLayoutParams(new LinearLayout.LayoutParams(dp(42), ViewGroup.LayoutParams.MATCH_PARENT));
    return t;
  }

  private void change(Settings.Option o, int step) {
    try {
      settings.change(o, step);
    } catch (IOException e) {
      android.widget.Toast.makeText(game, "Could not save: " + e.getMessage(), android.widget.Toast.LENGTH_LONG).show();
      return;
    }
    boolean focused = findFocus() != null && o.key.equals(findFocus().getTag());
    int at = scroll.getScrollY();
    fill(); // others come and go with some (a custom layout's)
    if (focused) list.findViewWithTag(o.key).requestFocus();
    scroll.post(() -> scroll.scrollTo(0, at));
    changed.accept(o.key);
  }
}
