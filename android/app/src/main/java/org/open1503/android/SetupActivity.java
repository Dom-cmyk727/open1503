package org.open1503.android;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Locale;

/** Imports the player's own game files, then starts the game. */
public class SetupActivity extends Activity {
    private TextView status;
    private Button choose, play, report;
    private static volatile boolean copying;
    private int files;
    private long bytes, shown;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        int pad = (int) (24 * getResources().getDisplayMetrics().density);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER);
        box.setPadding(pad, pad, pad, pad);
        status = new TextView(this);
        status.setTextSize(17);
        choose = new Button(this);
        choose.setText(R.string.choose);
        choose.setOnClickListener(v -> startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), 1));
        play = new Button(this);
        play.setText(R.string.play);
        play.setOnClickListener(v -> startActivity(new Intent(this, GameActivity.class)));
        box.addView(status);
        box.addView(play);
        box.addView(choose);
        Button saves = new Button(this);
        saves.setText(R.string.saves);
        saves.setOnClickListener(v -> startActivity(new Intent(this, SavesActivity.class)));
        box.addView(saves);
        report = new Button(this);
        report.setText(R.string.report);
        report.setOnClickListener(v -> shareReport());
        box.addView(report);
        ScrollView page = new ScrollView(this); // a small phone on its side has no room for all of it
        page.setFillViewport(true);
        page.addView(box);
        setContentView(page);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }

    @Override protected void onResume() { // also after the game has ended
        super.onResume();
        if (!copying) refresh();
    }

    private void shareReport() {
        try {
            startActivity(Intent.createChooser(Report.share(this), getString(R.string.report)));
        } catch (IOException | RuntimeException e) {
            status.setText(getString(R.string.report_failed, e.getMessage()));
        }
    }

    private static boolean isGame(File dir) {
        String[] names = dir.list();
        if (names != null) for (String n : names) if (marker(n)) return true;
        return false;
    }
    private static boolean marker(String name) {
        String n = name.toLowerCase(Locale.ROOT);
        return n.equals("anlagen.addon") || n.equals("anlagen.dat");
    }

    private void refresh() {
        boolean ready = !copying && isGame(GameActivity.gameDir(this));
        status.setText(!ready ? R.string.intro : Report.lastRunFailed(this) ? R.string.crashed : R.string.ready);
        report.setVisibility(GameActivity.log(this).exists() ? View.VISIBLE : View.GONE);
        play.setEnabled(ready);
        choose.setEnabled(!copying);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        if (request != 1 || result != RESULT_OK || data == null || copying) return;
        Uri tree = data.getData();
        copying = true;
        files = 0;
        bytes = 0;
        refresh();
        new Thread(() -> {
            String error = null;
            try {
                File dir = GameActivity.gameDir(this), part = new File(dir.getParentFile(), "game.part");
                String root = DocumentsContract.getTreeDocumentId(tree);
                if (!hasMarker(tree, root)) {
                    error = getString(R.string.wrong_folder);
                } else { // the old import stays until the new one is complete
                    delete(part);
                    copy(tree, root, part);
                    delete(dir);
                    if (!part.renameTo(dir)) throw new IOException(dir.getPath());
                }
            } catch (IOException | RuntimeException e) {
                error = getString(R.string.failed, e.getMessage());
            }
            copying = false;
            String message = error;
            runOnUiThread(() -> { refresh(); if (message != null) status.setText(message); });
        }).start();
    }

    private Cursor children(Uri tree, String id) throws IOException {
        Cursor c = getContentResolver().query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, id),
            new String[] {DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE}, null, null, null);
        if (c == null) throw new IOException("folder cannot be read");
        return c;
    }
    private boolean hasMarker(Uri tree, String id) throws IOException {
        try (Cursor c = children(tree, id)) { while (c.moveToNext()) if (marker(c.getString(1))) return true; }
        return false;
    }

    private void copy(Uri tree, String id, File to) throws IOException {
        if (!to.isDirectory() && !to.mkdirs()) throw new IOException(to.getPath());
        byte[] buffer = new byte[1 << 18];
        try (Cursor c = children(tree, id)) {
            while (c.moveToNext()) {
                String name = c.getString(1);
                if (name == null || name.contains("/") || name.equals("..") || name.equals(".")) continue;
                File out = new File(to, name);
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))) {
                    copy(tree, c.getString(0), out);
                    continue;
                }
                try (InputStream in = getContentResolver().openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0)));
                     OutputStream os = new FileOutputStream(out)) {
                    if (in == null) throw new IOException(name);
                    for (int n; (n = in.read(buffer)) > 0; ) { os.write(buffer, 0, n); bytes += n; }
                }
                files++;
                long now = System.currentTimeMillis();
                if (now - shown > 250) {
                    shown = now;
                    String text = getString(R.string.copying, files, bytes >> 20);
                    runOnUiThread(() -> status.setText(text));
                }
            }
        }
    }
    private static void delete(File f) {
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) delete(k);
        f.delete();
    }
}
