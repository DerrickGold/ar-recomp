/*
 * RecompLauncher save door, version 1.
 *
 * Android keeps an app's own folders (its internal storage and Android/data) away from every other
 * app, so RecompLauncher can't back up saves kept there. This file opens a small door to the save
 * folders you name, for RecompLauncher only: every request is checked against RecompLauncher's
 * package name and signing certificate, and anything else gets nothing. Players then get cloud saves
 * (and phone + PC saves, if you want) without setting anything up.
 *
 * Copy this file into your app unchanged, at src/main/java/com/recomplauncher/savedoor/, and add the
 * <provider> from docs/DEVELOPERS.md ("Save door") to your AndroidManifest.xml. Nothing else in your
 * app changes. It needs no permission and no library.
 *
 * https://github.com/elripalda/RecompLauncher/blob/main/docs/DEVELOPERS.md
 */
package com.recomplauncher.savedoor;

import android.content.ComponentName;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.content.pm.Signature;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;

public final class RecompSaveDoor extends ContentProvider {
    public static final int VERSION = 1;

    private static final String LAUNCHER = "com.recomplauncher.app";
    // SHA-256 of the certificate RecompLauncher's releases are signed with.
    private static final String LAUNCHER_CERT = "d8da33070e8d7a714ec7fc5af25bec00656410276c8b9b9d7d13e7996cace3c5";
    // The <meta-data> under the <provider> that names the save folders.
    private static final String PLACES = "recomplauncher.saves";
    // A save folder is never this big; a list past it is refused rather than cut short, so a
    // backup is never missing files without anyone knowing.
    private static final int MOST_FILES = 4000;
    private static final int DEEPEST = 24;
    private static final String PART = ".rl-part";

    @Override
    public boolean onCreate() {
        return true;
    }

    // ---------- who may ask ----------

    // Only RecompLauncher, signed with its own key. Android vouches for the calling package's name
    // (it's checked against the caller's user id), and the certificate is checked here.
    private boolean fromLauncher() {
        String caller;
        try {
            caller = getCallingPackage();
        } catch (SecurityException e) {
            return false;
        }
        if (!LAUNCHER.equals(caller)) {
            return false;
        }
        PackageManager pm = getContext().getPackageManager();
        try {
            if (Build.VERSION.SDK_INT >= 28) {
                return pm.hasSigningCertificate(LAUNCHER, fromHex(LAUNCHER_CERT), PackageManager.CERT_INPUT_SHA256);
            }
            @SuppressWarnings("deprecation")
            PackageInfo info = pm.getPackageInfo(LAUNCHER, PackageManager.GET_SIGNATURES);
            @SuppressWarnings("deprecation")
            Signature[] sigs = info.signatures;
            if (sigs == null || sigs.length != 1) {
                return false;
            }
            return LAUNCHER_CERT.equals(sha256(sigs[0].toByteArray()));
        } catch (Exception e) {
            return false;
        }
    }

    private void mustBeLauncher() {
        if (!fromLauncher()) {
            throw new SecurityException("Only RecompLauncher can open this door.");
        }
    }

    // ---------- the save folders ----------

    // The folders named in the manifest, in order: "{files}/saves;{external}/saves". {files} is the
    // app's internal files folder (where SDL, Godot and LÖVE save by default), {data} the app's whole
    // private folder and {external} its folder in Android/data.
    private List<File> places() {
        Context c = getContext();
        List<File> out = new ArrayList<>();
        String spec;
        try {
            ProviderInfo info = c.getPackageManager().getProviderInfo(new ComponentName(c, RecompSaveDoor.class), PackageManager.GET_META_DATA);
            spec = info.metaData == null ? null : info.metaData.getString(PLACES);
        } catch (PackageManager.NameNotFoundException e) {
            return out;
        }
        if (spec == null) {
            return out;
        }
        for (String one : spec.split("[;\\n]")) {
            File f = place(c, one.trim());
            if (f != null) {
                out.add(f);
            }
        }
        return out;
    }

    private static File place(Context c, String t) {
        File root;
        String rest;
        if (t.startsWith("{files}")) {
            root = c.getFilesDir();
            rest = t.substring(7);
        } else if (t.startsWith("{data}")) {
            root = new File(c.getApplicationInfo().dataDir);
            rest = t.substring(6);
        } else if (t.startsWith("{external}")) {
            root = c.getExternalFilesDir(null);
            rest = t.substring(10);
        } else {
            return null;
        }
        if (root == null) {
            return null;
        }
        File f = root;
        for (String part : rest.split("/")) {
            if (part.isEmpty()) {
                continue;
            }
            if (!plainName(part)) {
                return null;
            }
            f = new File(f, part);
        }
        return f;
    }

    private static boolean plainName(String s) {
        return !s.isEmpty() && !s.equals(".") && !s.equals("..") && s.indexOf('\\') < 0 && s.indexOf('\0') < 0;
    }

    // "<folder number>/<path in it>", as the launcher names a file, to the file. Null for anything
    // that isn't a plain path inside one of the folders.
    private File fileOf(List<String> parts) {
        if (parts.size() < 2) {
            return null;
        }
        List<File> places = places();
        int i;
        try {
            i = Integer.parseInt(parts.get(0));
        } catch (NumberFormatException e) {
            return null;
        }
        if (i < 0 || i >= places.size()) {
            return null;
        }
        File root = places.get(i);
        File f = root;
        for (int k = 1; k < parts.size(); k++) {
            if (!plainName(parts.get(k))) {
                return null;
            }
            f = new File(f, parts.get(k));
        }
        try {
            String top = root.getCanonicalPath() + File.separator;
            String here = f.getCanonicalPath();
            // A link inside the folder can point anywhere; only what is really inside counts.
            return here.startsWith(top) ? f : null;
        } catch (IOException e) {
            return null;
        }
    }

    private File fileOf(String path) {
        if (path == null) {
            return null;
        }
        List<String> parts = new ArrayList<>();
        for (String p : path.split("/", -1)) {
            parts.add(p);
        }
        return fileOf(parts);
    }

    // ---------- what the launcher asks ----------

    @Override
    public Bundle call(String method, String arg, Bundle extras) {
        mustBeLauncher();
        Bundle out = new Bundle();
        switch (method) {
            case "info":
                out.putInt("version", VERSION);
                out.putInt("places", places().size());
                return out;
            case "list":
                return list();
            case "move":
                return move(arg, extras == null ? null : extras.getString("to"));
            case "delete":
                return delete(arg);
            default:
                return null;
        }
    }

    // Every file in the save folders: its path ("0/slot1.sav"), size and last change.
    private Bundle list() {
        List<String> paths = new ArrayList<>();
        List<Long> sizes = new ArrayList<>();
        List<Long> times = new ArrayList<>();
        List<File> places = places();
        Bundle out = new Bundle();
        for (int i = 0; i < places.size(); i++) {
            File root = places.get(i);
            if (!walk(root, String.valueOf(i), paths, sizes, times, 0)) {
                out.putString("error", "Too many files in " + root.getName());
                return out;
            }
        }
        long[] s = new long[sizes.size()];
        long[] t = new long[times.size()];
        for (int k = 0; k < s.length; k++) {
            s[k] = sizes.get(k);
            t[k] = times.get(k);
        }
        out.putStringArray("files", paths.toArray(new String[0]));
        out.putLongArray("sizes", s);
        out.putLongArray("times", t);
        return out;
    }

    private boolean walk(File dir, String prefix, List<String> paths, List<Long> sizes, List<Long> times, int depth) {
        File[] kids = dir.listFiles();
        if (kids == null) {
            return true;
        }
        if (depth > DEEPEST) {
            return false;
        }
        for (File f : kids) {
            String name = f.getName();
            if (name.endsWith(PART) || isLink(f)) {
                continue;
            }
            String path = prefix + "/" + name;
            if (f.isDirectory()) {
                if (!walk(f, path, paths, sizes, times, depth + 1)) {
                    return false;
                }
                continue;
            }
            if (!f.isFile()) {
                continue;
            }
            if (paths.size() >= MOST_FILES) {
                return false;
            }
            paths.add(path);
            sizes.add(f.length());
            times.add(f.lastModified());
        }
        return true;
    }

    private static boolean isLink(File f) {
        try {
            File parent = f.getParentFile();
            String real = new File(parent.getCanonicalFile(), f.getName()).getCanonicalPath();
            return !real.equals(new File(parent.getCanonicalFile(), f.getName()).getAbsolutePath());
        } catch (IOException e) {
            return true;
        }
    }

    // The launcher writes each file under a temporary name first, then moves it into place, so the
    // game never finds half a save.
    private Bundle move(String from, String to) {
        Bundle out = new Bundle();
        File a = fileOf(from);
        File b = fileOf(to);
        if (a == null || b == null || !from.endsWith(PART) || !a.isFile()) {
            out.putBoolean("ok", false);
            return out;
        }
        out.putBoolean("ok", a.renameTo(b));
        return out;
    }

    // A save the launcher's copy doesn't have, taken away so the game sees exactly the copy.
    private Bundle delete(String path) {
        Bundle out = new Bundle();
        File f = fileOf(path);
        boolean ok = f != null && f.isFile() && f.delete();
        if (ok) {
            pruneEmpty(f.getParentFile(), path);
        }
        out.putBoolean("ok", ok);
        return out;
    }

    // Empty folders the deleted file leaves, up to (not including) the save folder itself.
    private void pruneEmpty(File dir, String path) {
        int depth = path.split("/").length - 2;
        for (int k = 0; k < depth && dir != null; k++) {
            String[] left = dir.list();
            if (left == null || left.length > 0 || !dir.delete()) {
                return;
            }
            dir = dir.getParentFile();
        }
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        mustBeLauncher();
        File f = fileOf(uri.getPathSegments());
        if (f == null) {
            throw new FileNotFoundException("Not a save file.");
        }
        if (mode.equals("r")) {
            return ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY);
        }
        // Writes only ever go to a temporary file (see move).
        if (!f.getName().endsWith(PART)) {
            throw new FileNotFoundException("Write to a temporary file first.");
        }
        File dir = f.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) {
            throw new FileNotFoundException("Couldn't make " + dir.getName());
        }
        int write = ParcelFileDescriptor.MODE_WRITE_ONLY | ParcelFileDescriptor.MODE_CREATE | ParcelFileDescriptor.MODE_TRUNCATE;
        return ParcelFileDescriptor.open(f, write);
    }

    // ---------- the rest of ContentProvider, unused ----------

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        mustBeLauncher();
        return null;
    }

    @Override
    public String getType(Uri uri) {
        return null;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        mustBeLauncher();
        return null;
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) {
        mustBeLauncher();
        return 0;
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
        mustBeLauncher();
        return 0;
    }

    // ---------- small helpers ----------

    private static byte[] fromHex(String s) {
        byte[] out = new byte[s.length() / 2];
        for (int i = 0; i < out.length; i++) {
            out[i] = (byte) Integer.parseInt(s.substring(i * 2, i * 2 + 2), 16);
        }
        return out;
    }

    private static String sha256(byte[] b) throws Exception {
        byte[] d = MessageDigest.getInstance("SHA-256").digest(b);
        StringBuilder sb = new StringBuilder();
        for (byte x : d) {
            sb.append(String.format("%02x", x));
        }
        return sb.toString();
    }
}
