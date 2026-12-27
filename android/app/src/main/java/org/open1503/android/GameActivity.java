package org.open1503.android;

import android.content.Context;
import android.graphics.Color;
import android.graphics.Matrix;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Bundle;
import android.system.ErrnoException;
import android.system.Os;

import android.view.Choreographer;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PrintWriter;

/** Runs the native game. Paths reach it through the environment variables it already reads. */
public class GameActivity extends SDLActivity {
    private static native void waitUntilStopped();
    private static native void displayRefresh(long at, long period);

    /** Tells the game four times a second when the display refreshes and how often: the rate changes with touches. */
    private final Choreographer.FrameCallback refreshes = new Choreographer.FrameCallback() {
        private long last, shortest;
        private int seen;
        @Override public void doFrame(long at) {
            if (seen > 0 && at > last) shortest = seen == 1 ? at - last : Math.min(shortest, at - last);
            last = at;
            if (++seen < 4) {
                Choreographer.getInstance().postFrameCallback(this);
                return;
            }
            displayRefresh(at, shortest);
            seen = 0;
            Choreographer.getInstance().postFrameCallbackDelayed(this, 200);
        }
    };

    @Override protected void onResume() {
        super.onResume();
        if (mLayout == null) return; // the game's library is missing
        Choreographer.getInstance().removeFrameCallback(refreshes);
        Choreographer.getInstance().postFrameCallback(refreshes);
    }

    @Override protected void onPause() {
        Choreographer.getInstance().removeFrameCallback(refreshes);
        super.onPause();
    }

    static File gameDir(android.content.Context c) { return new File(c.getExternalFilesDir(null), "game"); }

    @Override protected String[] getLibraries() { return new String[] {"SDL3", "main"}; }

    @Override protected String[] getArguments() { return new String[] {"--skip-intro"}; }

    /** The engine writes its log here, "<log>.old" for the session before, "<log>.failed" after a failure. */
    static File log(Context c) { return new File(c.getFilesDir(), "logs/game.log"); }

    @Override protected void onCreate(Bundle state) {
        logJavaErrors();
        try {
            log(this).getParentFile().mkdirs();
            Os.setenv("OPEN1503_LOG", log(this).getPath(), true);
            unpack("data/ui");
            unpack("data/effects");
            Os.setenv("OPEN1503_APP_DIR", getFilesDir().getPath(), true);
            Os.setenv("OPEN1503_GAME_DIR", gameDir(this).getPath(), true);
            Os.setenv("HOME", getFilesDir().getPath(), true);
            Os.setenv("XDG_DATA_HOME", getExternalFilesDir(null).getPath(), true);
            Os.setenv("TMPDIR", getCacheDir().getPath(), true);
        } catch (ErrnoException | IOException e) {
            throw new IllegalStateException(e);
        }
        super.onCreate(state);
        if (mLayout != null) {
            addButtons();
            showLoading(getString(R.string.loading));
        }
    }

    private View loading;

    /** Covers the game's surface, which stands still until the first frame of the menu or a world. */
    private void showLoading(String what) {
        if (loading != null) return;
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER);
        box.setBackgroundColor(0xFF123F4B);
        TextView name = new TextView(this);
        name.setText(R.string.app_name);
        name.setTextColor(0xFFE59A4C);
        name.setTextSize(40);
        name.setGravity(Gravity.CENTER);
        box.addView(name);
        TextView text = new TextView(this);
        text.setText(what);
        text.setTextColor(Color.WHITE);
        text.setTextSize(18);
        text.setGravity(Gravity.CENTER);
        text.setPadding(0, dp(8), 0, dp(24));
        box.addView(text);
        ProgressBar wheel = new ProgressBar(this);
        box.addView(wheel, new LinearLayout.LayoutParams(dp(48), dp(48)));
        int match = ViewGroup.LayoutParams.MATCH_PARENT;
        mLayout.addView(box, new ViewGroup.LayoutParams(match, match));
        loading = box;
    }

    /** An error in this wrapper goes into the engine's log as well, then to Android as usual. */
    private void logJavaErrors() {
        Thread.UncaughtExceptionHandler before = Thread.getDefaultUncaughtExceptionHandler();
        File log = log(this);
        Thread.setDefaultUncaughtExceptionHandler((thread, error) -> {
            try (PrintWriter out = new PrintWriter(new FileOutputStream(log, true))) {
                out.println("=== CRASH: Java");
                error.printStackTrace(out);
                new File(log.getPath() + ".failed").createNewFile();
            } catch (IOException e) {
                // Android's own report still follows
            }
            if (before != null) before.uncaughtException(thread, error);
        });
    }

    /** The game's surface, which can hold fewer pixels than it covers; the display scales it up. */
    private static class ScaledSurface extends SDLSurface {
        private int percent = 100;

        ScaledSurface(Context context) { super(context); }

        void setPercent(int p) {
            percent = p;
            resize(getWidth(), getHeight());
        }
        private void resize(int w, int h) {
            if (percent >= 100) getHolder().setSizeFromLayout();
            else if (w > 0 && h > 0) getHolder().setFixedSize(w * percent / 100, h * percent / 100);
        }
        /** Always the whole screen: a SurfaceView would shrink to the size set with setFixedSize. */
        @Override protected void onMeasure(int widthSpec, int heightSpec) {
            setMeasuredDimension(MeasureSpec.getSize(widthSpec), MeasureSpec.getSize(heightSpec));
        }
        private int refresh;

        /** Asks for a display rate in Hz; 0: Android chooses, and changes it with every touch. */
        void setRefresh(int hz) {
            refresh = hz;
            applyRefresh();
        }
        private void applyRefresh() {
            Surface s = getHolder().getSurface();
            if (Build.VERSION.SDK_INT >= 30 && s != null && s.isValid())
                s.setFrameRate(refresh, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
        }
        @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
            super.surfaceChanged(holder, format, w, h);
            if (refresh > 0) applyRefresh(); // a new surface has forgotten it
        }
        /** Android takes the window back when this returns: the game must not be drawing on it then. */
        @Override public void surfaceDestroyed(SurfaceHolder holder) {
            super.surfaceDestroyed(holder); // tells the game to pause
            waitUntilStopped();
        }
        @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) {
            super.onSizeChanged(w, h, oldW, oldH);
            if (percent < 100) resize(w, h);
        }

        /** Screen positions as positions in the surface's own pixels, which SDL expects. */
        private MotionEvent toSurface(MotionEvent e) {
            MotionEvent copy = MotionEvent.obtain(e);
            if (getWidth() > 0 && getHeight() > 0 && mWidth > 1 && mHeight > 1) {
                Matrix m = new Matrix();
                m.setScale(mWidth / getWidth(), mHeight / getHeight());
                copy.transform(m);
            }
            return copy;
        }
        @Override public boolean dispatchTouchEvent(MotionEvent e) {
            MotionEvent copy = toSurface(e);
            try { return super.dispatchTouchEvent(copy); } finally { copy.recycle(); }
        }
        @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
            if (!e.isFromSource(InputDevice.SOURCE_CLASS_POINTER)) return super.dispatchGenericMotionEvent(e);
            MotionEvent copy = toSurface(e);
            try { return super.dispatchGenericMotionEvent(copy); } finally { copy.recycle(); }
        }
    }

    @Override protected SDLSurface createSDLSurface(Context context) { return new ScaledSurface(context); }

    // On-screen buttons. The game says which to show; each one sends a key it already handles.
    private static final int MESSAGE_BUTTONS = 0x8001, MESSAGE_RESOLUTION = 0x8002, MESSAGE_STARTED = 0x8003, MESSAGE_REFRESH = 0x8004;
    private static final int SHOW_MAP = 1, SHOW_PLACE = 2, SHOW_TOOL = 4, SELECTING = 8, SHOW_BOARD = 16, SHOW_MARKET = 32, SHOW_CONFIRM = 64, SHOW_TIME = 128, PAUSED = 256;
    private static final int SPEED_SHIFT = 9, FASTER_SHIFT = 11; // two bits each: 1x, 2x, 4x, 8x
    private static final int[] SPEED_KEYS = {KeyEvent.KEYCODE_F5, KeyEvent.KEYCODE_F6, KeyEvent.KEYCODE_F7, KeyEvent.KEYCODE_F8};
    private LinearLayout side, tools, time;
    private TextView pause, speed;
    private int faster;
    private View place, rotate, select, board, market;

    private void addButtons() {
        side = new LinearLayout(this);
        side.setOrientation(LinearLayout.VERTICAL);
        button(side, "⟲", R.string.turn_left, KeyEvent.KEYCODE_Q);
        button(side, "⟳", R.string.turn_right, KeyEvent.KEYCODE_E);
        select = button(side, "⬚", R.string.select, KeyEvent.KEYCODE_SCROLL_LOCK);
        button(side, "⛵", R.string.next_ship, KeyEvent.KEYCODE_F4);
        board = button(side, "⚓", R.string.board, KeyEvent.KEYCODE_G);
        market = button(side, "⌂", R.string.market, KeyEvent.KEYCODE_M);
        tools = new LinearLayout(this);
        button(tools, "✕", R.string.cancel, KeyEvent.KEYCODE_ESCAPE);
        rotate = button(tools, "↻", R.string.rotate, KeyEvent.KEYCODE_R);
        place = button(tools, "✓", R.string.place, KeyEvent.KEYCODE_BREAK);
        time = new LinearLayout(this);
        pause = button(time, "⏸", R.string.pause, KeyEvent.KEYCODE_P);
        speed = button(time, "1×", R.string.speed, KeyEvent.KEYCODE_F5);
        speed.setOnClickListener(v -> press(SPEED_KEYS[faster]));
        FrameLayout frame = new FrameLayout(this);
        int wrap = ViewGroup.LayoutParams.WRAP_CONTENT;
        frame.addView(side, new FrameLayout.LayoutParams(wrap, wrap, Gravity.START | Gravity.CENTER_VERTICAL));
        frame.addView(tools, new FrameLayout.LayoutParams(wrap, wrap, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL));
        // Below the engine's status row and beside the map buttons; its messages appear top centre.
        FrameLayout.LayoutParams top = new FrameLayout.LayoutParams(wrap, wrap, Gravity.TOP | Gravity.START);
        top.setMargins(dp(56), dp(36), 0, 0);
        frame.addView(time, top);
        frame.setOnApplyWindowInsetsListener((v, insets) -> { // keep clear of a camera cutout
            if (insets.getDisplayCutout() != null) {
                v.setPadding(insets.getDisplayCutout().getSafeInsetLeft(), 0, insets.getDisplayCutout().getSafeInsetRight(), dp(12));
            }
            return insets;
        });
        frame.setPadding(0, 0, 0, dp(12));
        int match = ViewGroup.LayoutParams.MATCH_PARENT;
        mLayout.addView(frame, new ViewGroup.LayoutParams(match, match));
        showButtons(0);
    }

    private int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    private TextView button(LinearLayout row, String symbol, int name, int key) {
        TextView b = new TextView(this);
        b.setText(symbol);
        b.setContentDescription(getString(name));
        b.setTooltipText(getString(name));
        b.setTextColor(Color.WHITE);
        b.setTextSize(22);
        b.setGravity(Gravity.CENTER);
        b.setFocusable(false); // keyboard focus stays with the game
        paint(b, 0xB0123F4B);
        b.setOnClickListener(v -> press(key));
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(dp(48), dp(48));
        p.setMargins(dp(4), dp(4), dp(4), dp(4));
        row.addView(b, p);
        return b;
    }

    private static void press(int key) { onNativeKeyDown(key); onNativeKeyUp(key); }

    private void paint(View b, int colour) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(colour);
        d.setCornerRadius(dp(12));
        d.setStroke(dp(1), 0xFFE59A4C);
        b.setBackground(d);
    }

    private static void show(View v, boolean on) { v.setVisibility(on ? View.VISIBLE : View.GONE); }

    private void showButtons(int bits) {
        show(side, (bits & SHOW_MAP) != 0);
        show(tools, (bits & SHOW_TOOL) != 0);
        show(place, (bits & (SHOW_PLACE | SHOW_CONFIRM)) != 0);
        show(rotate, (bits & SHOW_PLACE) != 0);
        show(time, (bits & SHOW_TIME) != 0);
        boolean paused = (bits & PAUSED) != 0;
        pause.setText(paused ? "▶" : "⏸");
        pause.setContentDescription(getString(paused ? R.string.resume : R.string.pause));
        paint(pause, paused ? 0xE0B36A1E : 0xB0123F4B);
        speed.setText((1 << ((bits >> SPEED_SHIFT) & 3)) + "×");
        faster = (bits >> FASTER_SHIFT) & 3;
        show(board, (bits & SHOW_BOARD) != 0);
        show(market, (bits & SHOW_MARKET) != 0);
        paint(select, (bits & SELECTING) != 0 ? 0xE0B36A1E : 0xB0123F4B);
    }

    @Override protected boolean onUnhandledMessage(int command, Object param) {
        if (command == MESSAGE_RESOLUTION && mSurface instanceof ScaledSurface) {
            ((ScaledSurface) mSurface).setPercent((Integer) param);
            return true;
        }
        if (command == MESSAGE_REFRESH && mSurface instanceof ScaledSurface) {
            ((ScaledSurface) mSurface).setRefresh((Integer) param);
            return true;
        }
        if (command == MESSAGE_STARTED) {
            // 1: a world is being loaded, 2: the same in German, 0: its first picture is there
            if (!Integer.valueOf(0).equals(param)) {
                showLoading(Integer.valueOf(2).equals(param) ? "Wird geladen…" : "Loading…");
                return true;
            }
            if (loading != null) mLayout.removeView(loading);
            loading = null;
            return true;
        }
        if (command != MESSAGE_BUTTONS || side == null) return super.onUnhandledMessage(command, param);
        showButtons((Integer) param);
        return true;
    }

    /** Copies the engine's own files out of the APK: once after each installation. */
    private void unpack(String dir) throws IOException {
        File to = new File(getFilesDir(), dir);
        if (!to.isDirectory() && !to.mkdirs()) throw new IOException(to.getPath());
        byte[] buffer = new byte[16384];
        long installed = new File(getPackageCodePath()).lastModified();
        for (String name : getAssets().list(dir)) {
            File file = new File(to, name), part = new File(to, name + ".part");
            if (file.lastModified() > installed) continue;
            try (InputStream in = getAssets().open(dir + "/" + name);
                 OutputStream out = new FileOutputStream(part)) {
                for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
            }
            if (!part.renameTo(file)) throw new IOException(file.getPath());
        }
    }

    // SDL keeps native state after the activity ends; a fresh process makes a restart safe.
    @Override protected void onDestroy() {
        boolean finishing = isFinishing();
        super.onDestroy();
        if (finishing) System.exit(0);
    }
}
