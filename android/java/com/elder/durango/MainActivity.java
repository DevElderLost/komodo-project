package com.elder.durango;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.util.TypedValue;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;

/** Milestone 0: pick the PC game folder, translate it on the phone and show a report. */
public class MainActivity extends Activity {
  private EditText path;
  private TextView out;
  private Button run;
  private Switch gles;
  private TextView modeInfo;
  private boolean syncing;  // the switch is being set from gles.txt, not by the player

  @Override protected void onCreate(Bundle b) {
    super.onCreate(b);
    SharedPreferences sp = getSharedPreferences("durango", MODE_PRIVATE);
    int pad = (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, 12, getResources().getDisplayMetrics());
    LinearLayout root = new LinearLayout(this);
    root.setOrientation(LinearLayout.VERTICAL);
    root.setPadding(pad, pad * 2, pad, pad);

    TextView title = new TextView(this);
    title.setText("Durango port, tahap 0: analisis di perangkat");
    title.setTextSize(18);
    root.addView(title);

    path = new EditText(this);
    path.setSingleLine(true);
    path.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
    path.setText(sp.getString("dir", "/storage/emulated/0/Durango"));
    path.setHint("Folder game PC (berisi DurangoV2.exe)");
    root.addView(path);

    Button access = new Button(this);
    access.setText("Beri akses semua file");
    access.setOnClickListener(v -> askAccess());
    root.addView(access);

    run = new Button(this);
    run.setText("Analisis");
    run.setOnClickListener(v -> start(sp, true));
    root.addView(run);

    Button again = new Button(this);
    again.setText("Analisis ulang (tanpa cache)");
    again.setOnClickListener(v -> start(sp, false));
    root.addView(again);

    gles = new Switch(this);
    gles.setText("Pakai OpenGL ES (mati = Vulkan/DXVK)");
    gles.setOnCheckedChangeListener((v, on) -> { if (!syncing) setGles(on); });
    root.addView(gles);

    Switch low = new Switch(this);
    low.setText("Resolusi render 960x544 (mati = default layar)");
    low.setChecked(sp.getBoolean("res960", false));
    low.setOnCheckedChangeListener((v, on) -> sp.edit().putBoolean("res960", on).apply());
    root.addView(low);

    Switch wide = new Switch(this);
    wide.setText("Layar penuh / wide (mati = 16:9)");
    wide.setChecked(sp.getBoolean("wide", true));
    wide.setOnCheckedChangeListener((v, on) -> sp.edit().putBoolean("wide", on).apply());
    root.addView(wide);

    Switch full = new Switch(this);
    full.setText("Semua log (diagnostik, lebih lambat)");
    full.setChecked(sp.getBoolean("fulllog", false));
    full.setOnCheckedChangeListener((v, on) -> sp.edit().putBoolean("fulllog", on).apply());
    root.addView(full);

    Button env = new Button(this);
    env.setText("Environment DXVK / Turnip");
    env.setOnClickListener(v -> {
      if (!hasAccess()) out.setText("Akses file belum diberikan. Tekan \"Beri akses semua file\" dulu.");
      else EnvDialog.show(this, path.getText().toString().trim());
    });
    root.addView(env);

    modeInfo = new TextView(this);
    root.addView(modeInfo);
    path.addTextChangedListener(new TextWatcher() {
      @Override public void beforeTextChanged(CharSequence s, int a, int c, int d) {}
      @Override public void onTextChanged(CharSequence s, int a, int b, int c) {}
      @Override public void afterTextChanged(Editable s) { showMode(); }
    });

    Button pre = new Button(this);
    pre.setText("Recompile & simpan");
    root.addView(pre);

    Button play = new Button(this);
    play.setText("Jalankan game (uji)");
    play.setOnClickListener(v -> {
      if (!hasAccess()) { out.setText("Akses file belum diberikan. Tekan \"Beri akses semua file\" dulu."); return; }
      sp.edit().putString("dir", path.getText().toString().trim()).apply();
      Intent i = new Intent(this, GameActivity.class);
      i.putExtra("dir", path.getText().toString().trim());
      i.putExtra("mode", Mode.of(path.getText().toString().trim()));
      i.putExtra("res960", low.isChecked());
      i.putExtra("wide", wide.isChecked());
      i.putExtra("trace", full.isChecked());
      startActivity(i);
    });
    root.addView(play);

    pre.setOnClickListener(v -> {
      if (!hasAccess()) { out.setText("Akses file belum diberikan. Tekan \"Beri akses semua file\" dulu."); return; }
      final String dir = path.getText().toString().trim();
      final String mode = Mode.of(dir);
      final boolean trace = full.isChecked();
      final String files = getExternalFilesDir(null) != null ? getExternalFilesDir(null).getAbsolutePath() : getFilesDir().getAbsolutePath();
      sp.edit().putString("dir", dir).apply();
      pre.setEnabled(false);
      play.setEnabled(false);
      out.setText("Recompile " + dir + " ...\nJangan tutup aplikasi.");
      new Thread(() -> {
        String r;
        try { r = Runner.precompile(dir, files, mode, trace); } catch (Throwable t) { r = "error: " + t; }
        final String text = r;
        runOnUiThread(() -> { out.setText(text); pre.setEnabled(true); play.setEnabled(true); });
      }).start();
    });

    out = new TextView(this);
    out.setTypeface(Typeface.MONOSPACE);
    out.setTextSize(11);
    out.setTextIsSelectable(true);
    out.setText("Salin folder game PC ke perangkat, lalu tekan Analisis. Hasilnya bisa disalin dan dikirim.");
    ScrollView sv = new ScrollView(this);
    sv.addView(out);
    root.addView(sv, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
    setContentView(root);
  }

  @Override protected void onResume() {
    super.onResume();
    showMode();  // the file access or the DLLs in the game folder may have changed
  }

  /** The switch is stored as gles.txt in the game folder. */
  private void setGles(boolean on) {
    File f = Mode.glesFile(path.getText().toString().trim());
    try {
      if (!hasAccess()) out.setText("Akses file belum diberikan. Tekan \"Beri akses semua file\" dulu.");
      else if (on && !f.exists() && !f.createNewFile()) out.setText("Gagal membuat " + f);
      else if (!on && f.exists() && !f.delete()) out.setText("Gagal menghapus " + f);
    } catch (IOException e) { out.setText("Gagal membuat " + f + ": " + e.getMessage()); }
    showMode();
  }

  private void showMode() {
    String dir = path.getText().toString().trim();
    String mode = Mode.of(dir);
    syncing = true;
    gles.setChecked(Mode.GLES.equals(mode));
    syncing = false;
    modeInfo.setText("Mode: " + mode + "  |  log: " + Mode.logName(mode));
  }

  private boolean hasAccess() {
    return Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
  }

  private void askAccess() {
    if (Build.VERSION.SDK_INT >= 30) {
      Intent i = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName()));
      startActivity(i);
    } else {
      requestPermissions(new String[] {android.Manifest.permission.READ_EXTERNAL_STORAGE}, 1);
    }
  }

  private void start(SharedPreferences sp, final boolean useCache) {
    if (!hasAccess()) { out.setText("Akses file belum diberikan. Tekan \"Beri akses semua file\" dulu."); return; }
    final String dir = path.getText().toString().trim();
    sp.edit().putString("dir", dir).apply();
    run.setEnabled(false);
    out.setText("Menganalisis " + dir + " ...\n(bisa beberapa puluh detik)");
    final String files = getExternalFilesDir(null) != null ? getExternalFilesDir(null).getAbsolutePath() : getFilesDir().getAbsolutePath();
    new Thread(() -> {
      String r;
      try { r = Analyzer.run(dir, files, useCache); } catch (Throwable t) { r = "error: " + t; }
      final String text = r;
      runOnUiThread(() -> { out.setText(text); run.setEnabled(true); });
    }).start();
  }
}
