package com.elder.durango;

import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Which renderer a run uses. The name is part of the log and cache file names, so the runs of different modes do not overwrite each other. */
final class Mode {
  static final String GLES = "opengles";

  /** The player's switch: the file gles.txt in the game folder. */
  static File glesFile(String gameDir) { return new File(gameDir, "gles.txt"); }

  /** "opengles", or "dxvk_<version>" from the DXVK DLLs next to the game ("dxvk" if the version cannot be read). */
  static String of(String gameDir) {
    if (glesFile(gameDir).exists()) return GLES;
    File[] list = new File(gameDir).listFiles();
    if (list != null) {
      for (String dll : new String[] {"dxgi.dll", "d3d11.dll"}) {
        for (File f : list) {
          if (!f.getName().equalsIgnoreCase(dll)) continue;
          String v = version(f);
          if (v != null) return "dxvk_" + v;
        }
      }
    }
    return "dxvk";
  }

  static String logName(String mode) { return "run_" + mode + ".log"; }

  /** DXVK keeps its version as a string of its own, for example "v2.4.1". */
  private static String version(File dll) {
    try (InputStream in = new FileInputStream(dll)) {
      byte[] b = new byte[(int) dll.length()];
      int off = 0, n;
      while (off < b.length && (n = in.read(b, off, b.length - off)) > 0) off += n;
      Matcher m = Pattern.compile("\\x00v([12](?:\\.\\d+){1,2}(?:-[0-9A-Za-z-]+)?)\\x00").matcher(new String(b, 0, off, "ISO-8859-1"));
      return m.find() ? m.group(1) : null;
    } catch (Exception e) { return null; }
  }
}
