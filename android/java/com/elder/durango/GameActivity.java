package com.elder.durango;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Point;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;

/**
 * Runs the game on a surface and shows the end of its log (in the game folder) on top of it. The log is what we need from a test.
 * Runs in its own process (see the manifest): leaving this screen ends the game, so the next start can use another mode.
 */
public class GameActivity extends Activity implements SurfaceHolder.Callback {
  private static boolean started;
  private TextView log;
  private final Handler handler = new Handler();
  private File logFile;
  private String mode;
  private boolean trace;

  @Override protected void onCreate(Bundle b) {
    super.onCreate(b);
    getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    coverWholeScreen();
    trace = getIntent().getBooleanExtra("trace", false);
    File files = getExternalFilesDir(null) != null ? getExternalFilesDir(null) : getFilesDir();
    String dir = getIntent().getStringExtra("dir");
    mode = getIntent().getStringExtra("mode");
    if (mode == null) mode = Mode.of(dir);
    File inGame = dir != null ? new File(dir, Mode.logName(mode)) : null;
    // the game folder is where the log is written (it can be opened from a file manager); the app folder is the fallback
    logFile = inGame != null && inGame.getParentFile() != null && inGame.getParentFile().canWrite() ? inGame : new File(files, Mode.logName(mode));
    FrameLayout root = new FrameLayout(this);
    final boolean res960 = getIntent().getBooleanExtra("res960", false);
    final boolean wide = getIntent().getBooleanExtra("wide", true);
    root.setBackgroundColor(Color.BLACK);
    // Wide: the picture covers the whole screen and the game gets a screen of the same shape, so it shows more of the world
    // instead of being stretched. Otherwise the view keeps 16:9 (960x544 in the low resolution) with black bars.
    final int ratioW = res960 ? 960 : 16, ratioH = res960 ? 544 : 9;
    SurfaceView sv = new SurfaceView(this) {
      @Override protected void onMeasure(int ws, int hs) {
        if (wide) { super.onMeasure(ws, hs); return; }
        int w = MeasureSpec.getSize(ws), h = MeasureSpec.getSize(hs);
        if (w * ratioH > h * ratioW) w = h * ratioW / ratioH;
        else h = w * ratioH / ratioW;
        setMeasuredDimension(w, h);
      }
    };
    sv.getHolder().addCallback(this);
    // The game sees a 960x544 screen and Android scales the picture up; touch positions are relative, so they need no change.
    if (res960) sv.getHolder().setFixedSize(wide ? wideWidth(544) : 960, 544);
    else if (!wide) {
      int h = Math.min(screenSize().y, screenSize().x * 9 / 16);
      sv.getHolder().setFixedSize(h * 16 / 9, h);
    }
    root.addView(sv, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT, Gravity.CENTER));
    log = new TextView(this);
    log.setTypeface(Typeface.MONOSPACE);
    log.setTextSize(9);
    log.setTextColor(Color.WHITE);
    log.setBackgroundColor(0x99000000);
    root.addView(log, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM));
    TextView toggle = new TextView(this);
    toggle.setText("LOG");
    toggle.setTextSize(9);
    toggle.setTextColor(0x99FFFFFF);
    toggle.setBackgroundColor(0x33000000);
    toggle.setPadding(24, 8, 24, 8);
    toggle.setOnClickListener(v -> log.setVisibility(log.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE));
    root.addView(toggle, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL));  // the corners belong to the game
    log.setVisibility(View.GONE);
    sv.setOnTouchListener((v, e) -> {
      int a = e.getActionMasked();
      for (int i = 0; i < e.getPointerCount(); i++) {
        int phase;
        if (a == MotionEvent.ACTION_MOVE) phase = 1;
        else if (a == MotionEvent.ACTION_CANCEL) phase = 2;
        else if (i != e.getActionIndex()) continue;
        else phase = a == MotionEvent.ACTION_DOWN || a == MotionEvent.ACTION_POINTER_DOWN ? 0 : 2;
        if (started) Runner.touch(phase, e.getPointerId(i), e.getX(i) / v.getWidth(), e.getY(i) / v.getHeight());
      }
      return true;
    });
    setContentView(root);
    tick.run();
  }

  /** Draws into the camera cutout too and hides the system bars: otherwise Android leaves a grey strip beside the game. */
  private void coverWholeScreen() {
    WindowManager.LayoutParams p = getWindow().getAttributes();
    p.layoutInDisplayCutoutMode = Build.VERSION.SDK_INT >= 30 ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
        : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
    getWindow().setAttributes(p);
    getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
  }

  @Override public void onWindowFocusChanged(boolean focus) {
    super.onWindowFocusChanged(focus);
    if (focus) coverWholeScreen();  // the bars come back after a dialog or leaving the app
  }

  /** The whole screen held sideways, the cutout included. */
  @SuppressWarnings("deprecation")
  private Point screenSize() {
    Point p = new Point();
    getWindowManager().getDefaultDisplay().getRealSize(p);
    return new Point(Math.max(p.x, p.y), Math.min(p.x, p.y));
  }

  /** The width that has the screen's shape at this height, a multiple of 4. */
  private int wideWidth(int height) {
    Point s = screenSize();
    return (height * s.x / s.y + 2) / 4 * 4;
  }

  @Override protected void onDestroy() {
    super.onDestroy();
    handler.removeCallbacks(tick);
    if (isFinishing()) android.os.Process.killProcess(android.os.Process.myPid());  // the game cannot be stopped or started twice in one process
  }

  private final Runnable tick = new Runnable() {
    @Override public void run() {
      try (RandomAccessFile f = new RandomAccessFile(logFile, "r")) {
        long n = f.length(), from = Math.max(0, n - 1800);
        byte[] buf = new byte[(int) (n - from)];
        f.seek(from); f.readFully(buf);
        log.setText(new String(buf));
      } catch (Exception e) { log.setText("(no log yet)"); }
      handler.postDelayed(this, 1000);
    }
  };

  @Override public void surfaceCreated(SurfaceHolder h) {
    if (started) { Runner.surface(h.getSurface()); return; }
    started = true;
    String dir = getIntent().getStringExtra("dir");
    File files = getExternalFilesDir(null) != null ? getExternalFilesDir(null) : getFilesDir();
    File save = new File(files, "save");
    save.mkdirs();
    // Unity's asset cache is kept until the app is removed (building it again takes minutes). Only what an earlier crash
    // left half done is removed.
    File cache = new File(save, "Users/player/AppData/Roaming/Unity");
    cleanCache(cache);
    String driverName = installDriver(dir);
    String driverDir = new File(getFilesDir(), "driver").getAbsolutePath() + "/";
    Runner.start(dir, save.getAbsolutePath(), files.getAbsolutePath(), h.getSurface(), trace, getApplicationInfo().nativeLibraryDir, driverDir, driverName, mode);
  }
  /** Unity/<product>/<bundle>/<version>/{__data, __info}; new entries are built in Temp and renamed when complete. */
  private static void cleanCache(File cache) {
    deleteTree(new File(cache, "Temp"));
    for (File product : dirs(cache))
      for (File bundle : dirs(product))
        for (File version : dirs(bundle))
          if (new File(version, "__data").length() == 0 || new File(version, "__info").length() == 0) deleteTree(version);
  }
  private static File[] dirs(File f) {
    File[] d = f.listFiles(File::isDirectory);
    return d != null ? d : new File[0];
  }
  private static void deleteTree(File f) {
    File[] inside = f.listFiles();
    if (inside != null) for (File c : inside) deleteTree(c);
    f.delete();
  }
  /**
   * A custom Vulkan driver (Turnip) is put in the folder "turnip" inside the game folder: the files of a Winlator driver package (meta.json and the .so).
   * Android only loads libraries from the private folder of the app, so they are copied there. Returns the file name of the driver, or "" for none.
   */
  private String installDriver(String gameDir) {
    try {
      File src = new File(gameDir, "turnip");
      File[] list = src.listFiles();
      if (list == null) return "";
      File dst = new File(getFilesDir(), "driver");
      dst.mkdirs();
      String name = "";
      for (File f : list) {
        if (!f.isFile()) continue;
        File d = new File(dst, f.getName());
        if (!d.exists() || d.length() != f.length() || d.lastModified() < f.lastModified()) {
          try (InputStream in = new FileInputStream(f); OutputStream out = new FileOutputStream(d)) {
            byte[] buf = new byte[1 << 16]; int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
          }
        }
        if (f.getName().endsWith(".so") && name.isEmpty()) name = f.getName();
      }
      File meta = new File(src, "meta.json");
      if (meta.exists()) {  // "libraryName" says which file is the driver
        try (InputStream in = new FileInputStream(meta)) {
          byte[] b = new byte[(int) meta.length()]; int off = 0, n;
          while (off < b.length && (n = in.read(b, off, b.length - off)) > 0) off += n;
          java.util.regex.Matcher m = java.util.regex.Pattern.compile("\"libraryName\"\\s*:\\s*\"([^\"]+)\"").matcher(new String(b));
          if (m.find() && new File(dst, m.group(1)).exists()) name = m.group(1);
        }
      }
      return name;
    } catch (Exception e) { return ""; }
  }

  @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) {}
  @Override public void surfaceDestroyed(SurfaceHolder h) { if (started) Runner.surface(null); }
}
