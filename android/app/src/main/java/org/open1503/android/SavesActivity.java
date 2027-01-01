package org.open1503.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.text.format.DateUtils;
import android.text.format.Formatter;
import android.util.SparseBooleanArray;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;

/** Copies saves out of the app's own folder, which file managers cannot open, and into it; deletes them. */
public class SavesActivity extends Activity {
    static final String EXTENSION = ".o153save", TYPE = "application/octet-stream";
    private static final byte[] MAGIC = {'1', '5', '3', 'S'};
    private static final int IMPORT = 1, EXPORT_ONE = 2, EXPORT_FOLDER = 3;

    private static volatile boolean busy;
    private static volatile String result; // of the last copy, also for a page opened since
    private static SavesActivity open;

    private TextView status;
    private ListView list;
    private Button bring, export, share, all, delete;
    private File[] saves = {};
    /** The saves an open file picker is choosing a place for. */
    private ArrayList<String> exporting = new ArrayList<>();

    /** Where the engine keeps them: XDG_DATA_HOME/open1503/saves. */
    static File dir(Context c) { return new File(c.getExternalFilesDir(null), "open1503/saves"); }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (state != null && state.getStringArrayList("exporting") != null) exporting = state.getStringArrayList("exporting");
        int pad = (int) (16 * getResources().getDisplayMetrics().density);
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setFitsSystemWindows(true);
        status = new TextView(this);
        status.setTextSize(17);
        status.setPadding(pad, pad, pad, pad);
        page.addView(status);
        list = new ListView(this);
        list.setChoiceMode(ListView.CHOICE_MODE_MULTIPLE);
        list.setOnItemClickListener((parent, view, at, id) -> buttons());
        page.addView(list, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        LinearLayout row = new LinearLayout(this);
        bring = button(row, R.string.saves_import, v -> pick());
        export = button(row, R.string.saves_export, v -> export());
        share = button(row, R.string.saves_share, v -> share());
        all = button(row, R.string.saves_all, v -> selectAll());
        delete = button(row, R.string.saves_delete, v -> askDelete());
        page.addView(row);
        setContentView(page);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }

    private Button button(LinearLayout row, int text, View.OnClickListener action) {
        Button b = new Button(this);
        b.setText(text);
        b.setPadding(0, b.getPaddingTop(), 0, b.getPaddingBottom()); // five in a row on a phone
        b.setOnClickListener(action);
        row.addView(b, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1));
        return b;
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putStringArrayList("exporting", exporting);
    }

    @Override protected void onResume() {
        super.onResume();
        open = this;
        refresh();
    }
    @Override protected void onDestroy() {
        if (open == this) open = null;
        if (isFinishing()) result = null;
        super.onDestroy();
    }

    /** Reads the folder again, keeping the selection. */
    private void refresh() {
        List<String> chosen = selected();
        File[] found = dir(this).listFiles((d, name) -> name.endsWith(EXTENSION));
        saves = found != null ? found : new File[0];
        long[] when = new long[saves.length];
        Integer[] order = new Integer[saves.length];
        for (int i = 0; i < saves.length; i++) { when[i] = saves[i].lastModified(); order[i] = i; }
        Arrays.sort(order, (a, b) -> Long.compare(when[b], when[a]));
        File[] sorted = new File[saves.length];
        String[] rows = new String[saves.length];
        for (int i = 0; i < saves.length; i++) {
            File f = sorted[i] = saves[order[i]];
            rows[i] = title(f.getName()) + "\n" + DateUtils.formatDateTime(this, when[order[i]],
                DateUtils.FORMAT_SHOW_DATE | DateUtils.FORMAT_SHOW_YEAR | DateUtils.FORMAT_SHOW_TIME | DateUtils.FORMAT_NUMERIC_DATE)
                + "  ·  " + Formatter.formatShortFileSize(this, f.length());
        }
        saves = sorted;
        list.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_list_item_multiple_choice, rows));
        for (int i = 0; i < saves.length; i++) list.setItemChecked(i, chosen.contains(saves[i].getName()));
        String text = getString(saves.length == 0 ? R.string.saves_none : R.string.saves_choose);
        status.setText(busy ? getString(R.string.saves_busy) : result != null ? result : text);
        buttons();
    }

    private void buttons() {
        boolean some = !busy && !selected().isEmpty();
        bring.setEnabled(!busy);
        export.setEnabled(some);
        share.setEnabled(some);
        delete.setEnabled(some);
        all.setEnabled(!busy && saves.length > 0);
    }

    private ArrayList<String> selected() {
        ArrayList<String> names = new ArrayList<>();
        SparseBooleanArray checked = list.getCheckedItemPositions();
        for (int i = 0; checked != null && i < saves.length; i++) if (checked.get(i)) names.add(saves[i].getName());
        return names;
    }

    /** Selects all, or none when all are selected. */
    private void selectAll() {
        boolean on = selected().size() < saves.length;
        for (int i = 0; i < saves.length; i++) list.setItemChecked(i, on);
        buttons();
    }

    /** Names what would go and asks; for several saves at once it asks a second time. */
    private void askDelete() {
        ArrayList<String> names = selected();
        if (names.isEmpty()) return;
        StringBuilder text = new StringBuilder();
        for (int i = 0; i < saves.length; i++) {
            if (names.contains(saves[i].getName())) text.append(list.getAdapter().getItem(i)).append("\n\n");
        }
        text.append(getString(R.string.saves_delete_final));
        boolean every = names.size() == saves.length;
        confirm(getResources().getQuantityString(R.plurals.saves_delete_ask, names.size(), names.size()), text, () -> {
            if (names.size() == 1) delete(names);
            else confirm(getString(every ? R.string.saves_delete_all : R.string.saves_delete_sure, names.size()),
                getString(R.string.saves_delete_final), () -> delete(names));
        });
    }

    private void confirm(String title, CharSequence text, Runnable yes) {
        AlertDialog d = new AlertDialog.Builder(this).setTitle(title).setMessage(text)
            .setNegativeButton(android.R.string.cancel, null)
            .setPositiveButton(R.string.saves_delete, (dialog, which) -> yes.run()).show();
        d.setCanceledOnTouchOutside(false);
        d.getButton(AlertDialog.BUTTON_POSITIVE).setTextColor(0xFFE5534B);
    }

    private void delete(List<String> names) {
        int done = 0;
        StringBuilder failed = new StringBuilder();
        for (String name : names) {
            File f = new File(dir(this), name);
            if (f.delete() || !f.exists()) done++;
            else failed.append('\n').append(getString(R.string.saves_failed, title(name), getString(R.string.saves_not_deleted)));
        }
        result = getString(R.string.saves_deleted, done) + failed;
        refresh();
    }

    private void pick() {
        launch(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
            .putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true), IMPORT);
    }

    /** One save goes to a file, which every cloud app offers; several go to a folder. */
    private void export() {
        exporting = selected();
        if (exporting.size() == 1) {
            launch(new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType(TYPE)
                .putExtra(Intent.EXTRA_TITLE, exporting.get(0)), EXPORT_ONE);
        } else {
            // Opens in Documents: Android refuses the storage's top folder, where it would start.
            launch(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).putExtra(DocumentsContract.EXTRA_INITIAL_URI,
                DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:Documents")), EXPORT_FOLDER);
        }
    }

    private void launch(Intent picker, int request) {
        try {
            startActivityForResult(picker, request);
        } catch (RuntimeException e) { // no file picker on this device
            status.setText(String.valueOf(e.getMessage()));
        }
    }

    private void share() {
        ArrayList<Uri> uris = new ArrayList<>();
        for (String name : selected()) uris.add(SharedFiles.uri(this, new File(dir(this), name)));
        Intent send = new Intent(uris.size() == 1 ? Intent.ACTION_SEND : Intent.ACTION_SEND_MULTIPLE).setType(TYPE)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        if (uris.size() == 1) send.putExtra(Intent.EXTRA_STREAM, uris.get(0));
        else send.putParcelableArrayListExtra(Intent.EXTRA_STREAM, uris);
        ClipData clip = ClipData.newRawUri(null, uris.get(0)); // carries the permission through the chooser
        for (int i = 1; i < uris.size(); i++) clip.addItem(new ClipData.Item(uris.get(i)));
        send.setClipData(clip);
        startActivity(Intent.createChooser(send, getString(R.string.saves_share)));
    }

    @Override protected void onActivityResult(int request, int code, Intent data) {
        if (code != RESULT_OK || data == null || busy) return;
        ArrayList<Uri> uris = new ArrayList<>();
        ClipData clip = data.getClipData();
        if (request == IMPORT && clip != null) for (int i = 0; i < clip.getItemCount(); i++) uris.add(clip.getItemAt(i).getUri());
        else if (data.getData() != null) uris.add(data.getData());
        if (uris.isEmpty()) return;
        ArrayList<String> names = new ArrayList<>(exporting);
        busy = true;
        new Thread(() -> {
            String text;
            try {
                text = request == IMPORT ? importAll(uris) : exportAll(names, uris.get(0), request == EXPORT_FOLDER);
            } catch (RuntimeException e) {
                text = String.valueOf(e.getMessage());
            }
            result = text;
            busy = false;
            runOnUiThread(() -> { if (open != null) open.refresh(); });
        }).start();
    }

    // ----- Export

    private String exportAll(List<String> names, Uri to, boolean folder) {
        int done = 0;
        StringBuilder failed = new StringBuilder();
        for (String name : names) {
            Uri target = folder ? null : to;
            try (InputStream in = new FileInputStream(new File(dir(this), name))) {
                if (folder) {
                    target = DocumentsContract.createDocument(getContentResolver(),
                        DocumentsContract.buildDocumentUriUsingTree(to, DocumentsContract.getTreeDocumentId(to)), TYPE, name);
                }
                if (target == null) throw new IOException("no file created");
                try (OutputStream out = getContentResolver().openOutputStream(target, "wt")) {
                    if (out == null) throw new IOException("cannot be written");
                    copy(in, out);
                }
                done++;
            } catch (IOException | RuntimeException e) {
                failed.append('\n').append(getString(R.string.saves_failed, title(name), e.getMessage()));
                try { // no half save is left behind
                    if (target != null) DocumentsContract.deleteDocument(getContentResolver(), target);
                } catch (FileNotFoundException | RuntimeException gone) {
                    // nothing there to delete
                }
            }
        }
        return getString(R.string.saves_exported, done) + failed;
    }

    // ----- Import

    private String importAll(List<Uri> from) {
        int done = 0, same = 0;
        StringBuilder failed = new StringBuilder();
        for (Uri uri : from) {
            String name = String.valueOf(uri.getLastPathSegment());
            try {
                long size = -1, modified = 0;
                try (Cursor c = getContentResolver().query(uri, null, null, null, null)) {
                    if (c != null && c.moveToFirst()) {
                        int at = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                        if (at >= 0 && !c.isNull(at)) name = c.getString(at);
                        at = c.getColumnIndex(OpenableColumns.SIZE);
                        if (at >= 0 && !c.isNull(at)) size = c.getLong(at);
                        at = c.getColumnIndex(DocumentsContract.Document.COLUMN_LAST_MODIFIED);
                        if (at >= 0 && !c.isNull(at)) modified = c.getLong(at);
                    }
                }
                if (importOne(uri, name, size, modified)) done++; else same++;
            } catch (IOException | RuntimeException e) {
                failed.append('\n').append(getString(R.string.saves_failed, name, e.getMessage()));
            }
        }
        return getString(R.string.saves_imported, done) + (same > 0 ? "\n" + getString(R.string.saves_same, same) : "") + failed;
    }

    /** False when the same save is already here under its name. */
    private boolean importOne(Uri uri, String name, long size, long modified) throws IOException {
        File dir = dir(this), part = new File(dir, "import.part"); // the engine lists only finished files
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException(dir.getPath());
        try {
            try (InputStream in = getContentResolver().openInputStream(uri); OutputStream out = new FileOutputStream(part)) {
                if (in == null) throw new IOException(getString(R.string.saves_incomplete));
                byte[] head = new byte[MAGIC.length];
                int got = 0;
                for (int n; got < head.length && (n = in.read(head, got, head.length - got)) > 0; ) got += n;
                if (!Arrays.equals(head, MAGIC)) throw new IOException(getString(R.string.saves_not_a_save));
                out.write(head);
                copy(in, out);
            }
            if (size > 0 && part.length() != size) throw new IOException(getString(R.string.saves_incomplete));
            String base = slot(name);
            File to = new File(dir, base + EXTENSION);
            for (int i = 2; to.exists(); i++) {
                if (to.length() == part.length() && Arrays.equals(Files.readAllBytes(to.toPath()), Files.readAllBytes(part.toPath()))) return false;
                to = new File(dir, base + "_" + i + EXTENSION);
            }
            if (modified > 0) part.setLastModified(Math.min(modified, System.currentTimeMillis())); // "Continue" takes the newest
            if (!part.renameTo(to)) throw new IOException(to.getPath());
            return true;
        } finally {
            part.delete();
        }
    }

    private static String title(String name) {
        int end = name.toLowerCase(Locale.ROOT).lastIndexOf(EXTENSION);
        return end > 0 ? name.substring(0, end) : name;
    }

    /** The name as the engine writes slots (sanitize_save_slot_name), and none that it overwrites by itself. */
    private static String slot(String name) {
        String s = title(name).replace(' ', '_').replaceAll("[^A-Za-z0-9_-]", "").replaceAll("^_+|_+$", "");
        if (s.length() > 60) s = s.substring(0, 60);
        if (s.isEmpty()) return "Colony";
        String l = s.toLowerCase(Locale.ROOT);
        return l.startsWith("autosave") || l.equals("quicksave") ? "Import_" + s : s;
    }

    private static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] buffer = new byte[1 << 16];
        for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
    }
}
