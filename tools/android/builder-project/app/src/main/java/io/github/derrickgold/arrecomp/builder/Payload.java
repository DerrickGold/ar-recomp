package io.github.derrickgold.arrecomp.builder;

import android.content.Context;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * The read-only build inputs the APK carries as one stored zip: the Builder's
 * project root (utils/, the desktop release payload), Zig's trimmed library,
 * the NDK sysroot slice and the SDL headers. Extracted once per payload
 * identity into files/payload/<id>/; older identities are removed.
 */
final class Payload {
    interface Progress {
        void onProgress(long done, long total);
    }

    final String id;
    final File directory;

    private Payload(String id, File directory) {
        this.id = id;
        this.directory = directory;
    }

    File utils() { return new File(directory, "utils"); }
    File zigLib() { return new File(directory, "ziglib"); }
    File sysroot() { return new File(directory, "sysroot"); }
    File sdlInclude() { return new File(directory, "sdl-include"); }

    static Payload ensure(Context context, Progress progress) throws IOException {
        String id;
        long total;
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(
                context.getAssets().open("builder-payload.id"), StandardCharsets.UTF_8))) {
            id = reader.readLine().trim();
            String size = reader.readLine();
            total = size == null ? 0 : Long.parseLong(size.trim());
        }
        // The Builder accepts only a lowercase SHA-256 as the input identity.
        if (!id.matches("[0-9a-f]{64}")) throw new IOException("bad payload identity");
        File base = new File(context.getFilesDir(), "payload");
        File directory = new File(base, id);
        File complete = new File(directory, ".complete");
        if (!complete.isFile()) {
            File partial = new File(base, id + ".part");
            deleteTree(partial);
            extract(context, partial, total, progress);
            deleteTree(directory);
            if (!new File(partial, ".complete").createNewFile() || !partial.renameTo(directory)) {
                throw new IOException("could not publish the build tools");
            }
        }
        File[] others = base.listFiles();
        if (others != null) {
            for (File other : others) {
                if (!other.getName().equals(id)) deleteTree(other);
            }
        }
        return new Payload(id, directory);
    }

    private static void extract(Context context, File destination, long total, Progress progress)
            throws IOException {
        String root = destination.getCanonicalPath() + File.separator;
        byte[] buffer = new byte[1 << 16];
        long done = 0;
        long reported = 0;
        try (InputStream asset = context.getAssets().open("builder-payload.zip");
             ZipInputStream zip = new ZipInputStream(asset)) {
            for (ZipEntry entry; (entry = zip.getNextEntry()) != null; ) {
                File target = new File(destination, entry.getName());
                if (!target.getCanonicalPath().startsWith(root)) {
                    throw new IOException("payload entry escapes its folder: " + entry.getName());
                }
                if (entry.isDirectory()) {
                    if (!target.isDirectory() && !target.mkdirs()) throw new IOException("mkdir " + target);
                    continue;
                }
                File parent = target.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
                    throw new IOException("mkdir " + parent);
                }
                try (OutputStream out = new FileOutputStream(target)) {
                    for (int n; (n = zip.read(buffer)) > 0; ) {
                        out.write(buffer, 0, n);
                        done += n;
                        if (progress != null && done - reported > (4 << 20)) {
                            reported = done;
                            progress.onProgress(done, total);
                        }
                    }
                }
            }
        }
        if (progress != null) progress.onProgress(total, total);
    }

    static void deleteTree(File file) {
        File[] children = file.listFiles();
        if (children != null) {
            for (File child : children) deleteTree(child);
        }
        //noinspection ResultOfMethodCallIgnored
        file.delete();
    }
}
