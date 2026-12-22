package com.elder.durango;

import android.view.Surface;

final class Runner {
  static { System.loadLibrary("durango_native"); }
  static native void start(String gameDir, String saveDir, String filesDir, Surface surface, boolean trace, String hookDir, String driverDir, String driverName, String mode);
}
