package trinuki.menu;

import android.Manifest;
import android.annotation.TargetApi;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.media.MediaRecorder;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.PerformanceHintManager;
import android.os.Process;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.TimeZone;

// A DS game on the screen: the engine of nds/ gives a picture and its sound at a time; here they are shown and played, and
// the buttons and the touch screen told. One thread runs the game, at an even pace (DsPace); another draws.
public final class DsActivity extends Activity implements GameMenu.Over, SurfaceHolder.Callback {
  private static final int WIDE = 256, TALL = 192, RATE = 32768, HEARD = 16000;

  static { System.loadLibrary("trinuki_ds"); }

  // nds/android/player.cpp
  private static native String open(String rom, String module, String save, String card, String seen, String log, long clock);
  private static native int picture(int buttons, int x, int y, ByteBuffer pixels, short[] sound);
  private static native void look(int scale, boolean smooth, boolean far, boolean edges, boolean round, boolean wide, int each, boolean gpu);  // scale: of the 3D; 0: 4 by the graphics chip, else 2, and 1 where that is too heavy
  private static native long take(int which);                 // of the pictures to show, for the graphics chip; 0: no more
  private static native void giveBack(long picture);
  private static native boolean openGpu(Surface surface);
  private static native boolean paintGpu(long picture, float[] places, int filter);
  private static native void closeGpu();
  private static native int finer(ByteBuffer pixels, int which);  // the screen with 3D, finer, of each picture to show: 4 * its scale + 1 for the upper, 2 for the lower; 0: none
  private static native int looksThrough();                    // the camera the game looks through (as `watching`)
  private static native void see(ByteBuffer bright, ByteBuffer blue, ByteBuffer red, int row, int colorRow, int colorStep, int wide, int high, int turn); // (DsCamera.Taker)
  private static native boolean listens();                   // the game asks for the microphone
  private static native void hear(short[] sound, int n);
  private static native boolean keep();

  private static final Object ENGINE = new Object(); // held by whoever calls it
  private final Handler main = new Handler(Looper.getMainLooper());
  private Settings settings;
  private SurfaceView screen;
  private TouchControls touch;
  private GameMenu paused;
  private TextView fps;
  private int[] pad = Pads.read("");

  private Thread game;
  private boolean opened;                                // (under ENGINE)
  private volatile boolean playing, surface, ended;
  private volatile int fingers, keys, sticks;            // the buttons held: on the screen, on a gamepad, with its sticks
  private static final int FOLDED = 1 << 12;             // (as the engine takes it, after the buttons)
  private volatile long folded = System.nanoTime();      // until when the console is closed
  private volatile int touched = -1;                     // y << 8 | x on the lower screen; -1: not touched
  private int pointer = -1;                              // the finger that is on it

  private final Object drawing = new Object();
  /** A picture to be shown, once it is its time. */
  private static final class Shot {
    Bitmap both;
    long taken;                                          // for the graphics chip, in place of the two others; 0: none
    Bitmap fine;                                         // the screen with 3D, when it is better than the console's
    int how;                                             // (as `finer` says)
    long due;                                            // (as System.nanoTime)
  }

  private final ArrayDeque<Shot> ready = new ArrayDeque<>(), free = new ArrayDeque<>(); // (under `drawing`)
  private volatile int painted;                          // how many were shown
  private volatile int look;                             // how the 3D is drawn: its scale, and 8 smooth textures, 16 smooth edges, 32 a wide view, 64 rounder models, 128 textures clean from afar, from 256 the pictures for each of the console's, or 0
  private volatile boolean gpu;                          // the graphics chip draws the 3D
  private boolean again;                                 // the screens' places changed: the same picture once more
  private volatile RectF upper = new RectF(), lower = new RectF();
  private static final int SMOOTH = 0, RAW = 1, EVEN = 2; // (Gpu::Filter)
  private volatile int filter;
  private volatile boolean microphone;                   // it may be used, says the setting
  private volatile boolean listening;                    // and it is
  private volatile boolean cameras;                      // as the microphone
  private volatile int watching;                         // through which of them: 0 none, 1 the one that sees the player, 2 the other
  private DsCamera camera;                               // (the main thread's)
  private boolean askedForIt, askedForCamera;            // the player, once each time the game is started
  private Thread painter;

  @Override protected void onCreate(Bundle saved) {
    super.onCreate(saved);
    File base = getExternalFilesDir(null);
    String name = getIntent().getStringExtra("game");
    if (base == null || !Game.validName(name)) {
      finish();
      return;
    }
    Settings.displayRate(getWindowManager().getDefaultDisplay());
    settings = Settings.of(this, new File(base, name));
    gpu = settings.value("ds_gpu").equals("on");
    if (settings.value("turn").equals("on")) setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_FULL_USER);
    getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    getWindow().getAttributes().layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
    screen = new SurfaceView(this);
    screen.getHolder().addCallback(this);
    screen.setOnTouchListener((v, e) -> touch(e));
    setContentView(screen);
    fps = new TextView(this);
    fps.setText("– FPS");
    fps.setTextColor(0xFF3A3B42);
    fps.setTextSize(15);
    fps.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
    fps.setPadding(dp(11), dp(3), dp(11), dp(4));
    fps.setBackground(GameActivity.backdrop(0xE6F4F4F7, 0xFF3FEBAA, dp(11)));
    FrameLayout.LayoutParams where = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START);
    where.setMargins(dp(12), dp(10), dp(12), 0);
    addContentView(fps, where);
    over();
  }

  @Override public int dp(float n) { return Math.round(n * getResources().getDisplayMetrics().density); }

  /** What is over the game, and how it is shown, as the settings are now. */
  private void over() {
    fps.setVisibility(settings.value("show_fps").equals("on") ? View.VISIBLE : View.GONE);
    pad = Pads.read(settings.raw("pad"));
    microphone = settings.value("ds_mic").equals("on");
    cameras = settings.value("ds_camera").equals("on");
    String pixels = settings.value("ds_pixels");
    filter = pixels.equals("smooth") ? SMOOTH : pixels.equals("raw") ? RAW : EVEN;
    look = (settings.value("ds_scale").equals("auto") ? 0 : Integer.parseInt(settings.value("ds_scale")))
        | (settings.value("ds_smooth").equals("on") ? 8 : 0) | (settings.value("ds_edges").equals("on") ? 16 : 0) | (settings.value("ds_wide").equals("on") ? 32 : 0)
        | (settings.value("ds_rate").equals("own") ? 0 : Integer.parseInt(settings.value("ds_rate")) / 60 * 256) | (settings.value("ds_far").equals("on") ? 128 : 0) | (settings.value("ds_round").equals("on") ? 64 : 0);
    refresh();
    if (touch != null) touch.close();
    String controls = settings.value("touch");
    touch = controls.equals("off") ? null : new TouchControls(this, (buttons, x, y, cx, cy) -> fingers = buttons, new File(getExternalFilesDir(null), "touch-ds.txt"), controls,
        TouchControls.Console.DS, Integer.parseInt(settings.value("touch_size")) / 100f, Integer.parseInt(settings.value("touch_seen")) / 100f);
    if (paused != null) paused.bringToFront();
    arrange(screen.getWidth(), screen.getHeight());
  }

  // The display as fast as the pictures come; the system's choice when the game's own are enough
  private void refresh() {
    int each = Math.max(1, look / 256);
    if (each > 1) GameActivity.refresh(this, String.valueOf(60 * each));
    else if (getWindow().getAttributes().preferredDisplayModeId != 0) {
      WindowManager.LayoutParams p = getWindow().getAttributes();
      p.preferredDisplayModeId = 0;
      getWindow().setAttributes(p);
    }
    Surface to = screen.getHolder().getSurface();
    if (Build.VERSION.SDK_INT >= 30 && to != null && to.isValid()) to.setFrameRate((float) (DsPace.PICTURES * each), Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
  }

  /** The two screens as large as they fit, in the middle. */
  private void arrange(int w, int h) {
    if (w == 0 || h == 0) return;
    float[][] s = settings.dsScreens(w > h);
    float left = 0, top = 0, right = 0, bottom = 0;
    for (float[] r : s)
      if (r != null) {
        left = Math.min(left, r[0]);
        top = Math.min(top, r[1]);
        right = Math.max(right, r[0] + r[2]);
        bottom = Math.max(bottom, r[1] + r[3]);
      }
    float k = Math.min(w / (right - left), h / (bottom - top)), x = (w - k * (right - left)) / 2 - k * left, y = (h - k * (bottom - top)) / 2 - k * top;
    RectF[] placed = new RectF[2];
    for (int i = 0; i < 2; ++i)
      placed[i] = s[i] == null ? new RectF() : new RectF(Math.round(x + k * s[i][0]), Math.round(y + k * s[i][1]), Math.round(x + k * (s[i][0] + s[i][2])), Math.round(y + k * (s[i][1] + s[i][3])));
    synchronized (drawing) {
      upper = placed[0];
      lower = placed[1];
      again = true;
      drawing.notifyAll();
    }
  }

  // ---- the game's thread ----

  private void begin() {
    if (playing || ended || paused != null) return;
    playing = true;
    Thread before = game;
    game = new Thread(() -> {
      try {
        if (before != null) before.join();
        play();
      } catch (InterruptedException e) {
        // ended, then
      }
    }, "ds");
    game.start();
  }

  /** The game holds still, all it saved written: Android may end the process from now on. */
  private void hold() {
    playing = false;
    synchronized (ENGINE) {
      if (opened) keep();
    }
  }

  private String start() {
    File base = getExternalFilesDir(null), folder = new File(base, getIntent().getStringExtra("game")), made = new File(folder, "lib" + folder.getName() + "_aot.so");
    File own = new File(getFilesDir(), made.getName()), user = new File(folder, "user"), log = new File(base, "host.log");
    log.renameTo(new File(base, "host.log.1"));
    try { // Android runs no code from the storage the game is in: a copy in the app's own
      if (own.length() != made.length() || own.lastModified() < made.lastModified()) {
        File part = new File(own.getPath() + ".part");
        Files.copy(made.toPath(), part.toPath(), StandardCopyOption.REPLACE_EXISTING);
        if (!part.renameTo(own)) throw new IOException("the game's code was not copied");
      }
      if (!user.isDirectory() && !user.mkdirs()) throw new IOException("the saves folder was not created");
    } catch (IOException e) {
      String why = "the storage was not written: " + e.getMessage();
      try {
        SaveFiles.write(log, "window: " + why + "\n"); // as the engine says such things
      } catch (IOException none) {
        // no storage at all: the menu says so by itself
      }
      return why;
    }
    long now = System.currentTimeMillis();
    return open(new File(folder, "rom.nds").getPath(), own.getPath(), new File(user, "game.sav").getPath(), new File(base, "dsi-card.img").getPath(), new File(folder, Game.SEEN).getPath(), log.getPath(),
        (now + TimeZone.getDefault().getOffset(now)) / 1000 - 946684800L);
  }

  private void play() {
    Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY);
    synchronized (ENGINE) {
      if (!opened) {
        String why = start();
        if (why != null) {
          stop();
          return;
        }
        opened = true;
      }
    }
    Speaker sound = Speaker.open();
    DsPace pace = new DsPace();
    Hint hint = Build.VERSION.SDK_INT >= 31 ? Hint.of(this) : null;
    ByteBuffer pixels = ByteBuffer.allocateDirect(WIDE * 2 * TALL * 4);
    ByteBuffer finer = null;
    List<Shot> made = new ArrayList<>();
    int asked = -1;
    boolean byGpu = false;
    short[] samples = new short[8192];
    long since = System.nanoTime(), looked = since;
    int count = painted;
    while (playing) {
      long waiting = sound == null ? -1 : sound.waiting();
      if (waiting == 0) {
        android.util.Log.w("Trinuki", "the sound ran out");
        sound.fill();                                    // better one silence than one after each picture
        pace.refilled();
        waiting = -1;
      }
      long left = pace.begin(System.nanoTime(), waiting, sound == null ? 1 : sound.wanted) - System.nanoTime();
      if (left > 0) sleep(left);
      long before = System.nanoTime();
      int at = touched, n, now3d = look, wide = (now3d & 32) != 0 ? Settings.DS_WIDE : WIDE;
      synchronized (ENGINE) {
        if (now3d != asked || byGpu != gpu) look(now3d & 7, (now3d & 8) != 0, (now3d & 128) != 0, (now3d & 16) != 0, (now3d & 64) != 0, (now3d & 32) != 0, now3d / 256, byGpu = gpu);
        asked = now3d;
        n = picture(fingers | keys | sticks | (folded - before > 0 ? FOLDED : 0), at < 0 ? -1 : at & 255, at < 0 ? -1 : at >> 8, pixels, samples);
        pixels.rewind();
        made.clear();
        if (byGpu && n >= 0) {
          long taken;
          for (int i = 0; (taken = take(i)) != 0; ++i) {
            Shot s = shot(null);
            s.taken = taken;
            made.add(s);
          }
        }
        if (made.isEmpty() && n >= 0) made.add(shot(pixels));
        if (!byGpu && (now3d & ~8) != 1 && n >= 0) { // (else the picture has all there is)
          if (finer == null) finer = ByteBuffer.allocateDirect(16 * Settings.DS_WIDE * TALL * 4);
          for (int i = 0, how; (how = finer(finer, i)) != 0; ++i) {
            if (i > 0) made.add(shot(pixels));
            Shot s = made.get(i);
            int w = wide * (how >> 2), h = TALL * (how >> 2);
            if (s.fine == null || s.fine.getWidth() != w || s.fine.getHeight() != h) s.fine = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
            finer.rewind();
            s.fine.copyPixelsFromBuffer(finer);
            s.how = how;
          }
        }
      }
      if (hint != null) hint.took(System.nanoTime() - before);
      if (n < 0) {
        stop();
        break;
      }
      synchronized (drawing) {
        long now = System.nanoTime();
        for (Shot s : made) {
          s.due = pace.show(now, made.size());
          ready.add(s);
        }
        drawing.notifyAll();
      }
      if (sound != null && !sound.play(samples, n)) {
        sound.close();
        sound = Speaker.open(); // the headphones were taken off, or the like
      }
      long now = System.nanoTime();
      if (now - since >= 1_000_000_000L) {
        String rate = Math.round((painted - count) * 1e9 / (now - since)) + " FPS";
        main.post(() -> fps.setText(rate));
        boolean listen;
        synchronized (ENGINE) {
          listen = microphone && listens();
        }
        if (listen && !listening) main.post(this::listen);
        else if (!listen) listening = false;
        since = now;
        count = painted;
      }
      if (now - looked >= 250_000_000L) {
        int through;
        synchronized (ENGINE) {
          through = cameras ? looksThrough() : 0;
        }
        if (through != watching) main.post(() -> watch(through));
        looked = now;
      }
    }
    main.post(() -> watch(0));
    listening = false;
    if (sound != null) sound.close();
    if (hint != null) hint.close();
  }

  // One no longer shown, or new; when the drawing is late, the oldest that waits
  private Shot shot(ByteBuffer pixels) {
    Shot s;
    synchronized (drawing) {
      s = ready.size() >= 6 ? ready.poll() : free.poll();
    }
    if (s == null) s = new Shot();
    if (s.taken != 0) giveBack(s.taken);
    s.taken = 0;
    s.how = 0;
    if (pixels == null) return s;
    if (s.both == null) s.both = Bitmap.createBitmap(WIDE, 2 * TALL, Bitmap.Config.ARGB_8888);
    pixels.rewind();
    s.both.copyPixelsFromBuffer(pixels);
    return s;
  }

  private static void sleep(long nanoseconds) {
    try {
      Thread.sleep(nanoseconds / 1_000_000, (int) (nanoseconds % 1_000_000));
    } catch (InterruptedException e) {
      // sooner, then
    }
  }

  /** The game's sound, and how much of it waits to be played. */
  private static final class Speaker {
    private static final int PICTURE = RATE / 60 + 2; // samples (both sides as one)
    private final AudioTrack track;
    private final int room;                              // as PICTURE
    final long wanted;                                   // half of it, in nanoseconds
    private long written;

    private Speaker(AudioTrack track) {
      this.track = track;
      room = track.getBufferSizeInFrames();
      wanted = room * 500_000_000L / RATE;
    }

    static Speaker open() {
      try {
        int least = AudioTrack.getMinBufferSize(RATE, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT);
        AudioTrack t = new AudioTrack.Builder()
            .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME).setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setAudioFormat(new AudioFormat.Builder().setSampleRate(RATE).setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
            .setBufferSizeInBytes(Math.max(least, 4 * PICTURE * 4) + 2 * PICTURE * 4).setTransferMode(AudioTrack.MODE_STREAM).build();
        Speaker s = new Speaker(t);
        t.play();
        s.fill();
        return s;
      } catch (RuntimeException e) {
        android.util.Log.w("Trinuki", "no sound", e);
        return null;
      }
    }

    /** Silence, as much as there is room for but for the next picture's: it starts to play once it is full. */
    void fill() {
      int n = Math.max(0, room - PICTURE) * 2;
      play(new short[n], n);
    }

    /** False: it plays no more. */
    boolean play(short[] samples, int n) {
      int took = track.write(samples, 0, n);
      written += Math.max(0, took / 2);
      return took >= 0;
    }

    /** In nanoseconds; -1: this device does not tell. */
    long waiting() {
      int left = (int) written - track.getPlaybackHeadPosition(); // (both go round after 2^32)
      return left < 0 || left > room + PICTURE ? -1 : left * 1_000_000_000L / RATE;
    }

    void close() {
      track.pause();
      track.flush();
      track.release();
    }
  }

  @Override public void onRequestPermissionsResult(int which, String[] what, int[] answers) {
    if (answers.length != 0) return;
    if (which == 0) askedForIt = false; // not answered: another question was there already
    else askedForCamera = false;
  }

  /** One of the cameras on, or none. The first time, Android asks the player. */
  private void watch(int through) {
    if (!playing) through = 0;
    if (through == watching) return;
    if (through != 0 && checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
      if (!askedForCamera) requestPermissions(new String[] {Manifest.permission.CAMERA}, 1);
      askedForCamera = true;
      return;
    }
    if (camera != null) camera.close();
    camera = through == 0 ? null : new DsCamera(this, through == 1, DsActivity::see);
    watching = through;
  }

  /** The microphone on, for as long as `listening` says. The first time, Android asks the player. */
  private void listen() {
    if (listening || !playing) return;
    if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
      if (!askedForIt) requestPermissions(new String[] {Manifest.permission.RECORD_AUDIO}, 0); // the game holds still meanwhile
      askedForIt = true;
      return;
    }
    listening = true;
    new Thread(() -> {
      AudioRecord from = null;
      try {
        int least = AudioRecord.getMinBufferSize(HEARD, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);
        from = new AudioRecord(MediaRecorder.AudioSource.MIC, HEARD, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT, Math.max(least, HEARD * 2 / 10));
        from.startRecording();
        short[] some = new short[HEARD / 100];
        for (int n; listening && (n = from.read(some, 0, some.length)) > 0;) hear(some, n);
      } catch (RuntimeException e) { // another app has it, or there is none: the game hears silence
        android.util.Log.w("Trinuki", "no microphone", e);
      } finally {
        if (from != null) from.release();
      }
    }, "ds microphone").start();
  }

  // how long each picture takes, told to Android: it raises the processor's speed as needed, no more. Less than
  // the time there is: a picture that takes longer than the others has to fit too
  @TargetApi(31)
  private static final class Hint {
    private final PerformanceHintManager.Session session;
    private Hint(PerformanceHintManager.Session session) { this.session = session; }
    static Hint of(Activity a) {
      PerformanceHintManager m = a.getSystemService(PerformanceHintManager.class);
      PerformanceHintManager.Session s = m == null ? null : m.createHintSession(new int[] {Process.myTid()}, (long) (.65 * DsPace.PICTURE));
      return s == null ? null : new Hint(s);
    }
    void took(long nanoseconds) { session.reportActualWorkDuration(Math.max(1, nanoseconds)); }
    void close() { session.close(); }
  }

  /** The engine stopped, and said why in host.log: the menu tells the player. */
  private void stop() {
    playing = false;
    ended = true;
    main.post(this::finish);
  }

  // ---- the drawing's thread ----

  @Override public void surfaceCreated(SurfaceHolder holder) {
    refresh();
    surface = true;
    painter = new Thread(() -> paint(holder), "ds picture");
    painter.start();
  }

  @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) { arrange(w, h); }

  @Override public void surfaceDestroyed(SurfaceHolder holder) {
    synchronized (drawing) {
      surface = false;
      drawing.notifyAll();
    }
    try {
      painter.join(); // it may not draw once this returns
    } catch (InterruptedException e) {
      Thread.currentThread().interrupt();
    }
  }

  private void paint(SurfaceHolder holder) {
    Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY);
    Paint p = new Paint(), copy = new Paint();
    copy.setFilterBitmap(false);
    Bitmap[] larger = new Bitmap[2];
    Rect one = new Rect(0, 0, WIDE, TALL), two = new Rect(0, TALL, WIDE, 2 * TALL);
    Shot now = null;
    boolean open = false;                                // the graphics chip has the surface: only it may draw there
    float[] places = new float[8];
    while (true) {
      RectF up, low;
      boolean once = false;
      synchronized (drawing) {
        while (surface && !(again && now != null)) {
          long left = ready.isEmpty() ? 0 : ready.peek().due - System.nanoTime();
          if (!ready.isEmpty() && left <= 0) break;
          try {
            if (left == 0) drawing.wait();
            else drawing.wait(left / 1_000_000, (int) (left % 1_000_000));
          } catch (InterruptedException e) {
            surface = false;
          }
        }
        if (!surface) {
          if (now != null) free.add(now);
          if (open) closeGpu();
          return;
        }
        while (!ready.isEmpty() && ready.peek().due <= System.nanoTime()) { // (late: the newest of those whose time came)
          if (now != null) free.add(now);
          now = ready.poll();
          once = true;
        }
        if (once) ++painted;
        again = false;
        up = upper;
        low = lower;
      }
      if (now.taken != 0) {
        if (!gpu) continue;                              // one of the last before it failed
        RectF[] both = {up, low};
        for (int i = 0; i < 8; ++i) places[i] = i % 4 == 0 ? both[i / 4].left : i % 4 == 1 ? both[i / 4].top : i % 4 == 2 ? both[i / 4].right : both[i / 4].bottom;
        if (!open) open = openGpu(holder.getSurface());
        if (open && paintGpu(now.taken, places, filter)) continue;
        if (open) closeGpu();
        open = false;
        synchronized (drawing) {
          if (surface) gpu = false;                      // from now on the processor does it
        }
        continue;
      }
      if (open) closeGpu();
      open = false;
      Canvas c;
      try {
        c = holder.lockHardwareCanvas();
      } catch (IllegalStateException e) {
        c = null; // the surface went just now
      }
      if (c == null) continue;
      try {
        int how = filter;
        p.setFilterBitmap(how != RAW);
        c.drawColor(Color.BLACK);
        for (int i = 0; i < 2; ++i) {
          RectF to = i == 0 ? up : low;
          if (to.isEmpty()) continue;
          boolean better = (now.how & 3) == i + 1;
          // a picture and its place may not be of the same width: the wide view is only for the top screen
          float across = better ? (float) now.fine.getWidth() * TALL / now.fine.getHeight() : WIDE, room = to.width() * TALL / to.height();
          Rect from = across > room + 1 ? middle(now.fine, room / across) : better ? new Rect(0, 0, now.fine.getWidth(), now.fine.getHeight()) : i == 0 ? one : two;
          RectF inside = new RectF(to);
          if (across < room - 1) inside.inset(to.width() * (1 - across / room) / 2, 0);
          Bitmap picture = better ? now.fine : now.both;
          int times = how == EVEN ? Math.min(8, Math.round(inside.height() / from.height())) : 1;
          if (times > 1) { // first a whole number of times, with no blending: then only the borders of the pixels blend
            int w = from.width() * times, h = from.height() * times;
            if (larger[i] == null || larger[i].getWidth() != w || larger[i].getHeight() != h) larger[i] = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
            Rect all = new Rect(0, 0, w, h);
            new Canvas(larger[i]).drawBitmap(picture, from, all, copy);
            picture = larger[i];
            from = all;
          }
          c.drawBitmap(picture, from, inside, p);
        }
      } finally {
        holder.unlockCanvasAndPost(c);
      }
    }
  }

  private static Rect middle(Bitmap b, float part) {
    int off = Math.round(b.getWidth() * (1 - part) / 2);
    return new Rect(off, 0, b.getWidth() - off, b.getHeight());
  }

  // ---- the player's hands ----

  private boolean touch(MotionEvent e) {
    int what = e.getActionMasked(), i = e.getActionIndex();
    RectF r = lower;
    if ((what == MotionEvent.ACTION_DOWN || what == MotionEvent.ACTION_POINTER_DOWN) && pointer < 0 && r.contains(e.getX(i), e.getY(i))) pointer = e.getPointerId(i);
    else if (what == MotionEvent.ACTION_UP || what == MotionEvent.ACTION_CANCEL || what == MotionEvent.ACTION_POINTER_UP && e.getPointerId(i) == pointer) pointer = -1;
    int at = pointer < 0 ? -1 : e.findPointerIndex(pointer);
    if (at < 0 || r.isEmpty()) touched = -1;
    else {
      int x = (int) ((e.getX(at) - r.left) * WIDE / r.width()), y = (int) ((e.getY(at) - r.top) * TALL / r.height());
      touched = Math.max(0, Math.min(TALL - 1, y)) << 8 | Math.max(0, Math.min(WIDE - 1, x));
    }
    return true;
  }

  private static final int RIGHT = 1 << 4, LEFT = 1 << 5, UP = 1 << 6, DOWN = 1 << 7;

  private int bits(int place) { // of the gamepad's button there: the console's given to it
    int bits = 0;
    for (int i = 0; place >= 0 && i < pad.length; ++i) if (pad[i] == place) bits |= 1 << Pads.BITS[i];
    return bits & 0xFFF; // (no ZL, no ZR)
  }

  @Override public boolean dispatchKeyEvent(KeyEvent e) {
    int code = e.getKeyCode();
    boolean up = e.getAction() == KeyEvent.ACTION_UP;
    if (code == KeyEvent.KEYCODE_BACK) {
      if (up && !e.isCanceled()) {
        if (touch != null && touch.arranging()) touch.arranged();
        else if (paused == null) ask();
        else resumeGame();
      }
      return true;
    }
    if (paused != null) {
      if (code != KeyEvent.KEYCODE_BUTTON_B) return super.dispatchKeyEvent(e);
      if (up) resumeGame();
      return true;
    }
    int bits = code == KeyEvent.KEYCODE_DPAD_UP ? UP : code == KeyEvent.KEYCODE_DPAD_DOWN ? DOWN : code == KeyEvent.KEYCODE_DPAD_LEFT ? LEFT
        : code == KeyEvent.KEYCODE_DPAD_RIGHT ? RIGHT : bits(Pads.of(code));
    if (bits == 0) return super.dispatchKeyEvent(e);
    keys = up ? keys & ~bits : keys | bits;
    return true;
  }

  @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
    if (paused != null || !e.isFromSource(InputDevice.SOURCE_JOYSTICK) || e.getActionMasked() != MotionEvent.ACTION_MOVE) return super.dispatchGenericMotionEvent(e);
    int now = 0;
    float[][] all = {{e.getAxisValue(MotionEvent.AXIS_X), e.getAxisValue(MotionEvent.AXIS_Y)}, {e.getAxisValue(MotionEvent.AXIS_HAT_X), e.getAxisValue(MotionEvent.AXIS_HAT_Y)}};
    for (float[] s : all) {
      if (Math.hypot(s[0], s[1]) < .4) continue;
      if (Math.abs(s[0]) > Math.abs(s[1]) * .414f) now |= s[0] > 0 ? RIGHT : LEFT; // eight ways
      if (Math.abs(s[1]) > Math.abs(s[0]) * .414f) now |= s[1] > 0 ? DOWN : UP;
    }
    sticks = now | bits(Pads.of(e)); // (a trigger that is only an axis)
    return true;
  }

  // ---- the way out ----

  private void ask() {
    if (touch != null) touch.release();
    keys = sticks = 0;
    touched = pointer = -1;
    paused = new GameMenu(this, this, settings, true, key -> over());
    hold();
    addContentView(paused, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    paused.focus();
  }

  @Override public void resumeGame() {
    if (paused != null) ((ViewGroup) paused.getParent()).removeView(paused);
    paused = null;
    begin();
  }

  @Override public void fold() {
    folded = System.nanoTime() + 2_000_000_000L;
    resumeGame();
  }

  @Override public void moveButtons() {
    resumeGame();
    if (touch != null) touch.arrange();
  }

  @Override public void exit() {
    MenuActivity.ended(this);
    finish();
  }

  @Override public void onWindowFocusChanged(boolean has) {
    super.onWindowFocusChanged(has);
    if (!has) {
      keys = sticks = 0;
      return;
    }
    getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
  }

  @Override protected void onResume() {
    super.onResume();
    if (settings != null) begin();
  }

  @Override protected void onPause() {
    super.onPause();
    hold();
  }

  @Override protected void onDestroy() {
    super.onDestroy();
    if (touch != null) touch.close();
    // the next game needs a process of its own
    main.postDelayed(() -> Process.killProcess(Process.myPid()), 200);
  }
}
