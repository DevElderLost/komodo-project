package com.elder.durango;

import android.view.Surface;

final class Runner {
  static { System.loadLibrary("durango_native"); }
  static native void start(String gameDir, String saveDir, String filesDir, Surface surface, boolean trace, String hookDir, String driverDir, String driverName, String mode);
  static native void surface(Surface surface);  // the new surface, or null when it is destroyed
  static native void touch(int phase, int id, float x, float y);
}
