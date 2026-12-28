package org.open1503.android;

import android.content.Context;
import android.graphics.Color;
import android.graphics.Matrix;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Vibrator;
import android.system.ErrnoException;
import android.system.Os;

import android.view.Choreographer;
import android.view.Gravity;
import android.view.HapticFeedbackConstants;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.View;
import android.view.ViewGroup;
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
    private static native void audioFocus(int focus);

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
        takeSound();
    }

    @Override protected void onPause() {
        Choreographer.getInstance().removeFrameCallback(refreshes);
        if (sound != null) getSystemService(AudioManager.class).abandonAudioFocusRequest(sound);
        sound = null;
        super.onPause();
    }

    // As anno::app::AudioFocus.
    private static final int SILENT = 0, QUIET = 1, NO_MUSIC = 2, FULL = 3;
    private AudioFocusRequest sound;

    /** Asks for the speaker, unless another app is playing: its music goes on and the game leaves out its own. */
    private void takeSound() {
        AudioManager audio = getSystemService(AudioManager.class);
        if (sound != null) return;
        if (audio.isMusicActive()) { // the game's own sound rests while it is in the background
            audioFocus(NO_MUSIC);
            return;
        }
        sound = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME)
                .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setAcceptsDelayedFocusGain(true) // during a call: the sound comes after it
            .setWillPauseWhenDucked(true) // the engine lowers its own volume
            .setOnAudioFocusChangeListener(change -> audioFocus(change == AudioManager.AUDIOFOCUS_GAIN ? FULL
                : change == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK ? QUIET
                : change == AudioManager.AUDIOFOCUS_LOSS ? NO_MUSIC : SILENT)).build();
        audioFocus(audio.requestAudioFocus(sound) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED ? FULL : SILENT);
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
            Os.setenv("OPEN1503_VIBRATOR", getSystemService(Vibrator.class).hasVibrator() ? "1" : "0", true);
            Os.setenv("TMPDIR", getCacheDir().getPath(), true);
        } catch (ErrnoException | IOException e) {
            throw new IllegalStateException(e);
        }
        super.onCreate(state);
        if (mLayout != null) {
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

    // Messages of the game. It draws the on-screen buttons itself.
    private static final int MESSAGE_RESOLUTION = 0x8002, MESSAGE_STARTED = 0x8003, MESSAGE_REFRESH = 0x8004,
        MESSAGE_HAPTIC = 0x8005;

    private int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    @Override protected boolean onUnhandledMessage(int command, Object param) {
        if (command == MESSAGE_RESOLUTION && mSurface instanceof ScaledSurface) {
            ((ScaledSurface) mSurface).setPercent((Integer) param);
            return true;
        }
        if (command == MESSAGE_REFRESH && mSurface instanceof ScaledSurface) {
            ((ScaledSurface) mSurface).setRefresh((Integer) param);
            return true;
        }
        if (command == MESSAGE_HAPTIC && mSurface != null) { // 1: long press, 2: done, 3: refused
            int kind = (Integer) param;
            boolean named = Build.VERSION.SDK_INT >= 30;
            mSurface.performHapticFeedback(kind == 1 ? HapticFeedbackConstants.LONG_PRESS
                : kind == 2 ? (named ? HapticFeedbackConstants.CONFIRM : HapticFeedbackConstants.VIRTUAL_KEY)
                : (named ? HapticFeedbackConstants.REJECT : HapticFeedbackConstants.LONG_PRESS));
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
        return super.onUnhandledMessage(command, param);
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
