package trinuki.menu;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ShortcutInfo;
import android.content.pm.ShortcutManager;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Shader;
import android.graphics.drawable.Icon;
import android.os.Bundle;
import android.widget.Toast;

import java.util.Collections;
import java.util.List;

// The games' shortcuts on the home screen, one each, named after the game's folder. This activity is what one opens:
// it shows nothing and sends the player to the game's page, or back to a game still on.
public final class Shortcuts extends Activity {

  /** False: this home screen takes none. */
  static boolean make(Context c, Game j) {
    ShortcutManager m = c.getSystemService(ShortcutManager.class);
    if (m == null || !m.isRequestPinShortcutSupported()) return false;
    returned(c, j); // one disabled before cannot be asked for again
    return m.requestPinShortcut(info(c, j), null);
  }

  private static ShortcutInfo info(Context c, Game j) {
    return new ShortcutInfo.Builder(c, j.name).setShortLabel(j.rom.title).setLongLabel(j.rom.title)
        .setIcon(Icon.createWithAdaptiveBitmap(icon(c, j)))
        .setIntent(new Intent(Intent.ACTION_VIEW).setClass(c, Shortcuts.class).putExtra(MenuActivity.GAME, j.name)).build();
  }

  /** The game is (again) in the app. */
  static void returned(Context c, Game j) {
    ShortcutManager m = c.getSystemService(ShortcutManager.class);
    if (m == null || !stuck(m, j.name)) return;
    m.enableShortcuts(Collections.singletonList(j.name));
    m.updateShortcuts(Collections.singletonList(info(c, j)));
  }

  static void ended(Context c, Game j) {
    ShortcutManager m = c.getSystemService(ShortcutManager.class);
    if (m != null && stuck(m, j.name))
      m.disableShortcuts(Collections.singletonList(j.name), "This game was removed from Trinuki. Add its ROM again to use the shortcut.");
  }

  private static boolean stuck(ShortcutManager m, String id) {
    for (ShortcutInfo s : m.getPinnedShortcuts()) if (s.getId().equals(id)) return true;
    return false;
  }

  // 108 dp at 4 pixels each, of which any launcher shows at least the middle circle of 66: the ROM's 48 pixels, each
  // drawn 4 by 4, fit in it
  private static Bitmap icon(Context c, Game j) {
    int side = 432, middle = 192, edge = (side - middle) / 2;
    Bitmap b = Bitmap.createBitmap(side, side, Bitmap.Config.ARGB_8888);
    Canvas k = new Canvas(b);
    Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
    p.setShader(new LinearGradient(0, 60, 0, side - 60, 0xFFFFFFFF, 0xFFDFDFE6, Shader.TileMode.CLAMP));
    k.drawRect(0, 0, side, side, p);
    p.setShader(null);
    if (j.rom.icon == null) {
      Art d = new Art();
      d.icon(k, j, new android.graphics.RectF(edge, edge, side - edge, side - edge));
      return b;
    }
    Path so = new Path();
    so.addRoundRect(edge, edge, side - edge, side - edge, 22, 22, Path.Direction.CW);
    p.setColor(0xFFC9C9D2);
    k.drawRoundRect(edge - 4, edge - 4, side - edge + 4, side - edge + 4, 26, 26, p);
    k.clipPath(so);
    k.drawBitmap(j.rom.icon, edge, edge, null); // 192 already: pixel for pixel
    return b;
  }

  @Override protected void onCreate(Bundle saved) {
    super.onCreate(saved);
    String name = getIntent().getStringExtra(MenuActivity.GAME), opened = MenuActivity.runningNow(this);
    if (opened != null) {
      // a game is on: shown as it was left, never closed behind the player's back
      List<ActivityManager.AppTask> tasks = getSystemService(ActivityManager.class).getAppTasks();
      for (ActivityManager.AppTask t : tasks) {
        android.content.ComponentName head = t.getTaskInfo().topActivity;
        if (head == null || !head.getClassName().endsWith(".GameActivity") && !head.getClassName().endsWith(".DsActivity")) continue;
        t.moveToFront();
        if (!opened.equals(name)) Toast.makeText(this, "Another game is open. Leave it (Back) to open this one.", Toast.LENGTH_LONG).show();
        finish();
        return;
      }
    }
    startActivity(new Intent(this, MenuActivity.class).putExtra(MenuActivity.GAME, name == null ? "" : name)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP));
    finish();
  }
}
