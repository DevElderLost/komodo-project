package com.elder.durango;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Bundle;
import android.os.Handler;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;
import java.io.File;
import java.io.RandomAccessFile;

/** Runs the game on a surface and shows the end of run.log (in the game folder) on top of it. The log is what we need from a test. */
public class GameActivity extends Activity implements SurfaceHolder.Callback {
  private static boolean started;
  private TextView log;
  private final Handler handler = new Handler();
  private File logFile;
  private boolean trace;

  @Override protected void onCreate(Bundle b) {
    super.onCreate(b);
    getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
    trace = getIntent().getBooleanExtra("trace", false);
    File files = getExternalFilesDir(null) != null ? getExternalFilesDir(null) : getFilesDir();
    String dir = getIntent().getStringExtra("dir");
    File inGame = dir != null ? new File(dir, "run.log") : null;
    // the game folder is where the log is written (it can be opened from a file manager); the app folder is the fallback
    logFile = inGame != null && inGame.getParentFile() != null && inGame.getParentFile().canWrite() ? inGame : new File(files, "run.log");
    FrameLayout root = new FrameLayout(this);
    SurfaceView sv = new SurfaceView(this);
    sv.getHolder().addCallback(this);
    root.addView(sv);
    log = new TextView(this);
    log.setTypeface(Typeface.MONOSPACE);
    log.setTextSize(9);
    log.setTextColor(Color.WHITE);
    log.setBackgroundColor(0x99000000);
    log.setTextIsSelectable(true);
    root.addView(log, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM));
    setContentView(root);
    tick.run();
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
    if (started) return;
    started = true;
    String dir = getIntent().getStringExtra("dir");
    File files = getExternalFilesDir(null) != null ? getExternalFilesDir(null) : getFilesDir();
    File save = new File(files, "save");
    save.mkdirs();
    Runner.start(dir, save.getAbsolutePath(), files.getAbsolutePath(), h.getSurface(), trace);
  }
  @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) {}
  @Override public void surfaceDestroyed(SurfaceHolder h) {}
}
