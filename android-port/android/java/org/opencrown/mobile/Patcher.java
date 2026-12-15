package org.opencrown.mobile;

// The launcher's Patcher page calls into libmain.so: builds, from the player's own Dragon's Crown Pro dump, the patch
// that gives the Vita game Pro's orchestral soundtrack. The build runs on a native worker thread; poll progress().
final class Patcher {
    static {
        System.loadLibrary("SDL3");  // libmain.so links it
        System.loadLibrary("main");
    }

    static final int IDLE = 0, RUNNING = 1, DONE = 2, FAILED = 3;

    // Starts the build on a native worker thread. Returns "" when started, else an error message.
    static native String start(String vitaPatchCpk, String proCpk, String outDir, boolean orchestral);
    // {bytesDone, bytesTotal, state}: state 0 = idle, 1 = running, 2 = finished ok, 3 = failed
    static native long[] progress();
    // Error text of the last failed build ("" otherwise).
    static native String error();
}
