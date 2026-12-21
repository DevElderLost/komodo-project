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
import android.text.InputType;
import android.util.TypedValue;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/** Milestone 0: pick the PC game folder, translate it on the phone and show a report. */
public class MainActivity extends Activity {
  private EditText path;
  private TextView out;
  private Button run;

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

    Button play = new Button(this);
    play.setText("Jalankan game (uji)");
    play.setOnClickListener(v -> {
      if (!hasAccess()) { out.setText("Akses file belum diberikan. Tekan \"Beri akses semua file\" dulu."); return; }
      sp.edit().putString("dir", path.getText().toString().trim()).apply();
      Intent i = new Intent(this, GameActivity.class);
      i.putExtra("dir", path.getText().toString().trim());
      startActivity(i);
    });
    root.addView(play);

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
