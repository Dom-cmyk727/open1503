package org.open1503.android;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;

/** Lets the app the player shares with read the error report or a save: only those, and only the ones shared. */
public class SharedFiles extends ContentProvider {
    static Uri uri(Context c, File file) {
        return new Uri.Builder().scheme("content").authority(c.getPackageName() + ".files").appendPath(file.getName()).build();
    }

    private File file(Uri uri) throws FileNotFoundException {
        String name = uri.getLastPathSegment();
        if (name == null || !new File(name).getName().equals(name)) throw new FileNotFoundException("no such file");
        File report = Report.file(getContext());
        File file = name.equals(report.getName()) ? report : new File(SavesActivity.dir(getContext()), name);
        if (file != report && !name.endsWith(SavesActivity.EXTENSION)) throw new FileNotFoundException("no such file");
        return file;
    }

    @Override public boolean onCreate() { return true; }
    @Override public String getType(Uri uri) {
        String name = uri.getLastPathSegment();
        return name != null && name.endsWith(".txt") ? "text/plain" : SavesActivity.TYPE;
    }
    @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new FileNotFoundException("read only");
        return ParcelFileDescriptor.open(file(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }
    @Override public Cursor query(Uri uri, String[] columns, String where, String[] args, String order) {
        String[] names = columns != null ? columns : new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        MatrixCursor c = new MatrixCursor(names);
        File file;
        try { file = file(uri); } catch (FileNotFoundException e) { return c; }
        Object[] row = new Object[names.length];
        for (int i = 0; i < names.length; i++) {
            if (OpenableColumns.DISPLAY_NAME.equals(names[i])) row[i] = file.getName();
            if (OpenableColumns.SIZE.equals(names[i])) row[i] = file.length();
        }
        c.addRow(row);
        return c;
    }
    @Override public Uri insert(Uri uri, ContentValues v) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String where, String[] args) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues v, String where, String[] args) { throw new UnsupportedOperationException(); }
}
