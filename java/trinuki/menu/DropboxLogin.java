package trinuki.menu;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.widget.Toast;

// Where the browser comes back to after Dropbox's sign-in page. It shows nothing: the answer goes to Cloud, and the
// player to the menu. Any app can open it, so an answer nobody here asked for changes nothing.
public final class DropboxLogin extends Activity {
  @Override protected void onCreate(Bundle saved) {
    super.onCreate(saved);
    boolean ours = Cloud.of(this).returned(getIntent().getDataString());
    // the menu would close a game that is on
    if (ours && MenuActivity.runningNow(this) != null) Toast.makeText(this, "Back in Trinuki. Your game is still open.", Toast.LENGTH_LONG).show();
    else if (ours)
      startActivity(new Intent(this, MenuActivity.class).putExtra(MenuActivity.CLOUD, true)
          .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP));
    finish();
  }
}
