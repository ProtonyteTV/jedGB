package com.jedplatforms.jedgb;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import android.widget.Toast;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

public class MainActivity extends SDLActivity {
    private static final int PICK_ROM_COMMAND = 0x8000;    // matches mobile_android.cpp
    private static final int PICK_ROM_REQUEST = 1;

    @Override
    protected boolean onUnhandledMessage(int command, Object param) {
        if (command != PICK_ROM_COMMAND) return false;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");                             // .gb files have no type of their own
        startActivityForResult(intent, PICK_ROM_REQUEST);
        return true;
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK_ROM_REQUEST || result != Activity.RESULT_OK || data == null) return;
        try {
            File copy = copyToStorage(data.getData());
            SDLActivity.onNativeDropFile(copy.getAbsolutePath());
        } catch (Exception e) {
            Toast.makeText(this, "Could not open that file", Toast.LENGTH_LONG).show();
        }
    }

    // The emulator needs a real path: saves and states are written beside the copy
    private File copyToStorage(Uri uri) throws Exception {
        String name = "game.gb";
        try (Cursor c = getContentResolver().query(uri, new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (c != null && c.moveToFirst() && c.getString(0) != null) name = c.getString(0);
        }
        File dir = new File(getFilesDir(), "roms");
        dir.mkdirs();
        File copy = new File(dir, new File(name).getName());
        File part = new File(dir, "incoming.tmp");
        try (InputStream in = getContentResolver().openInputStream(uri);
             OutputStream out = new FileOutputStream(part)) {
            byte[] buffer = new byte[65536];
            for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
        }
        if (!part.renameTo(copy)) throw new java.io.IOException("rename failed");
        return copy;
    }
}
