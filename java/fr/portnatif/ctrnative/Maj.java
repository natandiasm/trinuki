package fr.portnatif.ctrnative;

import android.app.Activity;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

// In place of the official APK's updater, under the name libmain.so calls when its menu opens (android.cpp,
// look_for_update). The official APK carries no preparation tools and another signature, so this one does not update
// itself; it puts the console's system data (open-source stand-ins) where the games look for it instead.
public final class Maj {
  public static void chercher(final Activity activity, final String version) {
    try {
      File folder = new File(activity.getExternalFilesDir(null), "sysdata");
      if (!folder.isDirectory() && !folder.mkdirs()) throw new IOException("cannot create " + folder);
      for (String name : activity.getAssets().list("sysdata")) {
        File file = new File(folder, name);
        if (file.exists()) continue; // the player's own dump stays
        File part = new File(folder, name + ".part");
        try (InputStream in = activity.getAssets().open("sysdata/" + name); OutputStream out = new FileOutputStream(part)) {
          byte[] buffer = new byte[65536];
          for (int n; (n = in.read(buffer)) > 0;) out.write(buffer, 0, n);
        }
        if (!part.renameTo(file)) throw new IOException("cannot create " + file);
      }
    } catch (Exception e) {
      Log.w("ctrnative", "sysdata: " + e);
    }
  }
}
