package trinuki.menu;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.os.PowerManager;
import android.os.SystemClock;

// Keeps the app's process in the foreground, and the processor awake, while a Work runs: the menu may be left.
public final class WorkService extends Service {
  private static final int WARNING = 1, DONE = 2;
  private static final String CHANNEL = "preparation";
  private static WorkService alive;
  private static long shown;
  private PowerManager.WakeLock awake;

  static void begin(Context c) {
    c.getSystemService(NotificationManager.class).cancel(DONE);
    c.startForegroundService(new Intent(c, WorkService.class));
  }

  @Override public IBinder onBind(Intent i) { return null; }

  @Override public int onStartCommand(Intent i, int flags, int id) {
    alive = this;
    Words.begin(this);
    NotificationChannel channel = new NotificationChannel(CHANNEL, Words.of("Game preparation"), NotificationManager.IMPORTANCE_LOW);
    getSystemService(NotificationManager.class).createNotificationChannel(channel);
    Work t = Work.current();
    Notification n = notice(this, t);
    if (Build.VERSION.SDK_INT >= 34) startForeground(WARNING, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
    else startForeground(WARNING, n);
    if (awake == null) {
      awake = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "Trinuki:preparation");
      awake.acquire(6 * 3600 * 1000L);
    }
    if (t == null || t.ended) halt();
    return START_NOT_STICKY; // killed with the process: the work is gone too
  }

  private void halt() {
    stopForeground(STOP_FOREGROUND_REMOVE);
    stopSelf();
  }

  @Override public void onDestroy() {
    if (awake != null && awake.isHeld()) awake.release();
    awake = null;
    alive = null;
  }

  /** On the main thread, as the work goes on and at its end. */
  static void refresh(Work t) {
    WorkService s = alive;
    if (s == null || t != Work.current()) return; // not started yet: it looks by itself then
    NotificationManager m = s.getSystemService(NotificationManager.class);
    if (t.ended) {
      if (!Work.visible() && !t.cancelled) m.notify(DONE, notice(s, t));
      s.halt();
    } else if (SystemClock.elapsedRealtime() - shown > 1000) {
      shown = SystemClock.elapsedRealtime();
      m.notify(WARNING, notice(s, t));
    }
  }

  private static Notification notice(Context c, Work t) {
    Notification.Builder b = new Notification.Builder(c, CHANNEL).setOnlyAlertOnce(true)
        .setSmallIcon(c.getResources().getIdentifier("notice", "drawable", c.getPackageName()))
        .setContentIntent(PendingIntent.getActivity(c, 0, new Intent(c, MenuActivity.class), PendingIntent.FLAG_IMMUTABLE));
    if (t == null) return b.setContentTitle("Trinuki").build();
    boolean copyOf = t.kind == Work.Kind.IMPORT;
    if (t.ended)
      return b.setAutoCancel(true).setContentTitle(Words.of(t.error != null ? (copyOf ? "The ROM was not added" : "The preparation stopped") : copyOf ? "ROM added" : t.title + " is ready"))
          .setContentText(Words.of(t.error != null ? t.error : copyOf ? "Now prepare the game." : "Tap to play.")).build();
    float part = t.part();
    return b.setOngoing(true).setContentTitle(Words.of(copyOf ? "Copying the ROM" : "Preparing " + t.title))
        .setContentText(Words.of(Texts.status(t))).setProgress(1000, (int) (Math.max(0, part) * 1000), part < 0).build();
  }
}
