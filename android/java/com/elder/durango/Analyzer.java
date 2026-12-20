package com.elder.durango;

final class Analyzer {
  static { System.loadLibrary("durango_native"); }
  static native String run(String gameDir, String outDir, boolean useCache);
}
