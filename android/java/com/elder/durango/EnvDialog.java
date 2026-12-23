package com.elder.durango;

import android.app.Activity;
import android.app.AlertDialog;
import android.text.InputType;
import android.view.Gravity;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.Toast;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/** Editor of env.txt in the game folder (read by host_android.cpp when the game starts). */
final class EnvDialog {
  /** Name, then the choices. One choice: a fixed value; more: a list to tick (joined with commas). */
  private static final String[][] LISTS = {
    {"DXVK_HUD", "devinfo", "fps", "frametimes", "submissions", "drawcalls", "pipelines", "descriptors", "memory",
      "gpuload", "version", "api", "cs", "compiler", "samplers", "scale=0.7", "opacity=0.7"},
    {"TU_DEBUG", "noconform", "sysmem", "gmem", "nobin", "forcebin", "nolrz", "nolrzfc", "noubwc", "nomultipos",
      "flushall", "syncdraw", "forcecb", "nocb", "startup", "perf", "log_skip_gmem_ops"},
    {"IR3_SHADER_DEBUG", "nouboopt", "nopreamble", "noearlypreamble", "nofp16", "nocache", "spillall", "fullsync",
      "fullnop", "nodescprefetch"},
  };
  /** Added with this value, to be edited in the text field. */
  private static final String[] PRESETS = {
    "DXVK_FRAME_RATE=30",
    "DXVK_LOG_LEVEL=info",
    "DXVK_CONFIG=dxgi.maxFrameLatency = 1",  // DXVK 2.3 or newer
    "DXVK_ASYNC=1",                          // only DXVK builds with the async patch
    "DXVK_GPLASYNCCACHE=1",                  // only DXVK gplasync builds
    "MESA_SHADER_CACHE_DISABLE=false",
    "MESA_SHADER_CACHE_MAX_SIZE=512MB",
    "FD_DEV_FEATURES=",
  };

  static void show(Activity a, String gameDir) {
    File file = new File(gameDir, "env.txt");
    EditText text = new EditText(a);
    text.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
    text.setGravity(Gravity.TOP | Gravity.START);
    text.setMinLines(3);
    text.setMaxLines(6);
    text.setHint("KEY=VALUE, satu per baris");
    try { if (file.exists()) text.setText(read(file)); }
    catch (IOException e) { toast(a, "Gagal membaca " + file + ": " + e.getMessage()); return; }  // never overwrite an unread file

    LinearLayout box = new LinearLayout(a);
    box.setOrientation(LinearLayout.VERTICAL);
    box.addView(text);
    for (String[] list : LISTS) {
      Button b = new Button(a);
      b.setText(list[0]);
      b.setAllCaps(false);
      b.setOnClickListener(v -> pick(a, text, list));
      box.addView(b);
    }
    Button add = new Button(a);
    add.setText("Tambah variabel lain");
    add.setAllCaps(false);
    add.setOnClickListener(v -> new AlertDialog.Builder(a).setItems(PRESETS, (d, i) -> {
      int eq = PRESETS[i].indexOf('=');
      put(text, PRESETS[i].substring(0, eq), PRESETS[i].substring(eq + 1));
    }).show());
    box.addView(add);

    android.widget.ScrollView scroll = new android.widget.ScrollView(a);
    scroll.addView(box);
    new AlertDialog.Builder(a).setTitle("Environment").setView(scroll)
      .setNegativeButton("Batal", null)
      .setPositiveButton("Simpan", (d, w) -> {
        try (FileOutputStream o = new FileOutputStream(file)) { o.write(text.getText().toString().getBytes("UTF-8")); }
        catch (IOException e) { toast(a, "Gagal menyimpan: " + e.getMessage()); }
      }).show();
  }

  private static void pick(Activity a, EditText text, String[] list) {
    String[] items = Arrays.copyOfRange(list, 1, list.length);
    List<String> chosen = new ArrayList<>();
    for (String s : get(text, list[0]).split(",")) if (!s.trim().isEmpty()) chosen.add(s.trim());
    boolean[] on = new boolean[items.length];
    for (int i = 0; i < items.length; i++) on[i] = chosen.contains(items[i]);
    new AlertDialog.Builder(a).setTitle(list[0])
      .setMultiChoiceItems(items, on, (d, i, c) -> { if (!c) chosen.remove(items[i]); else if (!chosen.contains(items[i])) chosen.add(items[i]); })
      .setPositiveButton("OK", (d, w) -> put(text, list[0], String.join(",", chosen)))  // values typed by hand stay
      .setNegativeButton("Batal", null).show();
  }

  private static String get(EditText text, String key) {
    String value = "";
    for (String line : text.getText().toString().split("\n")) {
      int eq = line.indexOf('=');
      if (eq > 0 && line.substring(0, eq).trim().equals(key)) value = line.substring(eq + 1).trim();
    }
    return value;
  }

  /** Replaces the line of the key; an empty value removes it, except for a preset the player still has to fill in. */
  private static void put(EditText text, String key, String value) {
    StringBuilder out = new StringBuilder();
    for (String line : text.getText().toString().split("\n")) {
      int eq = line.indexOf('=');
      if (line.trim().isEmpty() || (eq > 0 && line.substring(0, eq).trim().equals(key))) continue;
      out.append(line).append('\n');
    }
    if (!value.isEmpty() || key.equals("FD_DEV_FEATURES")) out.append(key).append('=').append(value).append('\n');
    text.setText(out.toString());
  }

  private static String read(File f) throws IOException {
    try (FileInputStream in = new FileInputStream(f)) {
      java.io.ByteArrayOutputStream o = new java.io.ByteArrayOutputStream();
      byte[] b = new byte[4096]; int n;
      while ((n = in.read(b)) > 0) o.write(b, 0, n);
      return o.toString("UTF-8");
    }
  }

  private static void toast(Activity a, String s) { Toast.makeText(a, s, Toast.LENGTH_LONG).show(); }
}
