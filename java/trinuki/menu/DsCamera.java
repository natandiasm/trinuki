package trinuki.menu;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.Context;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import android.util.Size;
import android.view.Surface;

import java.nio.ByteBuffer;
import java.util.Collections;

// One of this device's cameras, for as long as a DSi game looks through its own. It has a thread, where all of it happens.
final class DsCamera {
  interface Taker {
    /** Rows of brightness, and of two colors at half the size; `turn`: how far to the right it must be turned to stand upright. */
    void see(ByteBuffer bright, ByteBuffer blue, ByteBuffer red, int row, int colorRow, int colorStep, int wide, int high, int turn);
  }

  private final HandlerThread thread = new HandlerThread("ds camera");
  private final Handler on;
  private final Activity over;
  private final Taker taker;
  private CameraDevice device;
  private ImageReader reader;
  private boolean closed;

  /** `player`: the one that sees who plays. */
  DsCamera(Activity over, boolean player, Taker taker) {
    this.over = over;
    this.taker = taker;
    thread.start();
    on = new Handler(thread.getLooper());
    on.post(() -> {
      try {
        open(player);
      } catch (CameraAccessException | RuntimeException e) { // another app has it, or there is none: the game sees grey
        Log.w("Trinuki", "no camera", e);
        release();
      }
    });
  }

  void close() {
    on.post(() -> {
      closed = true;
      release();
    });
    thread.quitSafely();
  }

  private void release() {
    if (device != null) device.close();
    device = null;
    if (reader != null) reader.close();
    reader = null;
  }

  @SuppressLint("MissingPermission") // asked for before
  private void open(boolean player) throws CameraAccessException {
    CameraManager all = (CameraManager) over.getSystemService(Context.CAMERA_SERVICE);
    int wanted = player ? CameraCharacteristics.LENS_FACING_FRONT : CameraCharacteristics.LENS_FACING_BACK;
    String id = null;
    for (String one : all.getCameraIdList()) {
      Integer faces = all.getCameraCharacteristics(one).get(CameraCharacteristics.LENS_FACING);
      if (faces != null && faces == wanted) {
        id = one;
        break;
      }
      if (id == null) id = one; // the only one there is
    }
    if (id == null) throw new IllegalStateException("this device has none");
    CameraCharacteristics its = all.getCameraCharacteristics(id);
    Integer faces = its.get(CameraCharacteristics.LENS_FACING), angle = its.get(CameraCharacteristics.SENSOR_ORIENTATION);
    boolean front = faces != null && faces == CameraCharacteristics.LENS_FACING_FRONT;
    int sensor = angle == null ? 0 : angle;
    Size size = size(its.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP));
    reader = ImageReader.newInstance(size.getWidth(), size.getHeight(), ImageFormat.YUV_420_888, 2);
    reader.setOnImageAvailableListener(from -> {
      if (closed) return;
      try (Image image = from.acquireLatestImage()) {
        if (image == null) return;
        int shown = over.getWindowManager().getDefaultDisplay().getRotation() * 90; // Surface.ROTATION_*
        Image.Plane[] p = image.getPlanes();
        taker.see(p[0].getBuffer(), p[1].getBuffer(), p[2].getBuffer(), p[0].getRowStride(), p[1].getRowStride(), p[1].getPixelStride(),
            image.getWidth(), image.getHeight(), turn(sensor, shown, front));
      }
    }, on);
    all.openCamera(id, new CameraDevice.StateCallback() {
      @Override public void onOpened(CameraDevice opened) {
        if (closed) {
          opened.close();
          return;
        }
        device = opened;
        try {
          begin();
        } catch (CameraAccessException | RuntimeException e) {
          Log.w("Trinuki", "no camera", e);
          release();
        }
      }

      @Override public void onDisconnected(CameraDevice lost) {
        lost.close();
        release();
      }

      @Override public void onError(CameraDevice lost, int why) {
        Log.w("Trinuki", "the camera stopped: " + why);
        lost.close();
        release();
      }
    }, on);
  }

  @SuppressWarnings("deprecation") // its successor asks for more, and gives nothing more here
  private void begin() throws CameraAccessException {
    Surface to = reader.getSurface();
    device.createCaptureSession(Collections.singletonList(to), new CameraCaptureSession.StateCallback() {
      @Override public void onConfigured(CameraCaptureSession session) {
        if (closed || device == null) return;
        try {
          CaptureRequest.Builder r = device.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW);
          r.addTarget(to);
          session.setRepeatingRequest(r.build(), null, on);
        } catch (CameraAccessException | RuntimeException e) {
          Log.w("Trinuki", "no camera", e);
          release();
        }
      }

      @Override public void onConfigureFailed(CameraCaptureSession session) {
        Log.w("Trinuki", "the camera refused");
        release();
      }
    }, on);
  }

  static int turn(int sensor, int shown, boolean front) { return (front ? sensor + shown : sensor - shown + 360) % 360; }

  /** The smallest that has all a DSi's camera would, best of its shape. */
  private static Size size(StreamConfigurationMap map) {
    Size best = null;
    long least = Long.MAX_VALUE;
    if (map != null && map.getOutputSizes(ImageFormat.YUV_420_888) != null)
      for (Size s : map.getOutputSizes(ImageFormat.YUV_420_888)) {
        long points = (long) s.getWidth() * s.getHeight();
        if (s.getWidth() * 3 != s.getHeight() * 4) points *= 2;
        if (s.getWidth() < 640 || s.getHeight() < 480) points = (1L << 40) - points;
        if (points < least) {
          least = points;
          best = s;
        }
      }
    return best == null ? new Size(640, 480) : best;
  }
}
