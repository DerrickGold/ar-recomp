package io.github.derrickgold.arrecomp.builder;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.util.Log;
import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.Map;
import org.json.JSONObject;

/**
 * Owns the Builder server process for as long as the Workshop is open or a
 * build is running, so a build keeps going when the app is in the background
 * (with a wake lock; Samsung then runs it on the little cores only, about four
 * times slower, which is why the page keeps the screen on while building).
 * The notification shows the build's progress from the server's progress
 * endpoint.
 */
public final class BuilderService extends Service {
    static final String TAG = "ARBuilder";
    private static final int ONGOING_ID = 1;
    private static final int RESULT_ID = 2;
    private static final String CHANNEL_PROGRESS = "build-progress";
    private static final String CHANNEL_RESULT = "build-result";
    private static final String HOST_EVENT = "android-host: ";
    private static final String READY = "builder GUI: ";

    /** Everything the Workshop screen shows comes through here, on the main thread. */
    interface Listener {
        void onPreparing(String message, int percent);
        void onReady(String url);
        void onBuilding(boolean building);
        void onLaunch(JSONObject event);
        void onStopped(String message);
    }

    final class Local extends Binder {
        BuilderService service() { return BuilderService.this; }
    }

    private final Handler main = new Handler(Looper.getMainLooper());
    private final ArrayDeque<String> recentOutput = new ArrayDeque<>();
    private Listener listener;
    private java.lang.Process server;
    private Thread worker;
    private volatile String url;
    private volatile boolean stopping;
    private boolean building;
    private String lastState = "";
    private int lastPercent = -1;
    private String lastPhase = "";
    private String preparing;
    private int preparingPercent = -1;
    private String stoppedMessage;
    private PowerManager.WakeLock wakeLock;

    @Override
    public IBinder onBind(Intent intent) {
        return new Local();
    }

    @Override
    public void onCreate() {
        super.onCreate();
        NotificationManager manager = getSystemService(NotificationManager.class);
        NotificationChannel progress = new NotificationChannel(CHANNEL_PROGRESS,
                "Build progress", NotificationManager.IMPORTANCE_LOW);
        progress.setShowBadge(false);
        manager.createNotificationChannel(progress);
        manager.createNotificationChannel(new NotificationChannel(CHANNEL_RESULT,
                "Build finished", NotificationManager.IMPORTANCE_DEFAULT));
        wakeLock = getSystemService(PowerManager.class)
                .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "ARBuilder:build");
        wakeLock.setReferenceCounted(false);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        startForeground(ONGOING_ID, ongoing("The Workshop is open", -1),
                ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        if (worker == null || !worker.isAlive()) {
            stopping = false;
            stoppedMessage = null;
            url = null;
            lastState = "";
            worker = new Thread(this::run, "builder-server");
            worker.start();
        }
        return START_NOT_STICKY;
    }

    /** Android 15 limits dataSync services to six hours a day. */
    @Override
    public void onTimeout(int startId, int type) {
        Log.w(TAG, "foreground service time limit reached");
        shutdown("Android stopped the Workshop after its daily background time limit.");
    }

    @Override
    public void onDestroy() {
        stopServer();
        if (wakeLock.isHeld()) wakeLock.release();
        super.onDestroy();
    }

    void setListener(Listener listener) {
        this.listener = listener;
        if (listener == null) {
            // Nobody is looking at the Workshop: stay only while building.
            if (!building) shutdown(null);
            return;
        }
        if (stoppedMessage != null) listener.onStopped(stoppedMessage);
        else if (url != null) listener.onReady(url);
        else if (preparing != null) listener.onPreparing(preparing, preparingPercent);
        listener.onBuilding(building);
    }

    boolean isBuilding() { return building; }

    /** Stops the server and this service. */
    void shutdown(String message) {
        stopping = true;
        stopServer();
        main.post(() -> {
            if (message != null && listener != null) listener.onStopped(message);
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf();
        });
    }

    private void run() {
        try {
            Payload payload = Payload.ensure(this, (done, total) -> {
                int percent = total > 0 ? (int) (done * 100 / total) : -1;
                post(() -> preparing("Preparing the build tools (first run only)", percent));
            });
            if (stopping) return;
            post(() -> preparing("Starting the Workshop", -1));
            startServer(payload);
        } catch (Exception e) {
            Log.e(TAG, "Workshop failed", e);
            String detail = e.getMessage() == null ? e.toString() : e.getMessage();
            post(() -> stopped("The Workshop could not start: " + detail));
        }
    }

    private void startServer(Payload payload) throws IOException, InterruptedException {
        File files = getFilesDir();
        String nativeDir = getApplicationInfo().nativeLibraryDir;
        File workspace = new File(files, "workspace");
        File game = new File(files, "game");
        File temporary = new File(getCacheDir(), "tmp");
        // The Builder creates and marks its own workspace; it refuses a folder
        // it did not create.
        for (File directory : new File[] {game, temporary}) {
            if (!directory.isDirectory() && !directory.mkdirs()) throw new IOException("mkdir " + directory);
        }
        ProcessBuilder builder = new ProcessBuilder(
                nativeDir + "/libbuilder.so", "gui",
                "--root", payload.utils().getPath(),
                "--output-dir", game.getPath(), "--standalone-output",
                "--build-workspace", workspace.getPath(), "--input-id", payload.id,
                "--snesbuild", nativeDir + "/libsnesbuild.so",
                "--android-sysroot", payload.sysroot().getPath(),
                "--android-sdl-include", payload.sdlInclude().getPath(),
                "--android-sdl-lib", nativeDir,
                "--no-open", "--allow-stubs")
                .directory(files)
                .redirectErrorStream(true);
        Map<String, String> environment = builder.environment();
        File external = getExternalFilesDir(null);
        if (external != null) {
            File imports = new File(external, "Imports");
            if (imports.isDirectory() || imports.mkdirs())
                environment.put("AR_ANDROID_IMPORT_DIR", imports.getPath());
        }
        environment.put("HOME", files.getPath());
        environment.put("TMPDIR", temporary.getPath());
        environment.put("XDG_CACHE_HOME", getCacheDir().getPath());
        environment.put("XDG_CONFIG_HOME", new File(files, "config").getPath());
        environment.put("SNESBUILD_ZIG", nativeDir + "/libzig.so");
        environment.put("ZIG_LIB_DIR", payload.zigLib().getPath());
        synchronized (this) {
            if (stopping) return;
            server = builder.start();
        }
        Thread poller = new Thread(this::pollProgress, "builder-progress");
        poller.start();
        BufferedReader reader = new BufferedReader(new InputStreamReader(
                server.getInputStream(), StandardCharsets.UTF_8));
        for (String line; (line = reader.readLine()) != null; ) {
            Log.i(TAG, line);
            remember(line);
            if (line.startsWith(HOST_EVENT)) {
                hostEvent(line.substring(HOST_EVENT.length()));
            } else if (url == null && line.contains(READY)) {
                String address = line.substring(line.indexOf(READY) + READY.length()).trim();
                if (address.startsWith("http://127.0.0.1:")) {
                    url = address;
                    post(() -> {
                        preparing = null;
                        if (listener != null) listener.onReady(address);
                    });
                }
            }
        }
        int code = server.waitFor();
        poller.interrupt();
        url = null;
        if (!stopping) {
            String message = "The Workshop stopped (exit " + code + ").";
            synchronized (recentOutput) {
                if (!recentOutput.isEmpty()) message += "\n\n" + String.join("\n", recentOutput);
            }
            String detail = message;
            post(() -> {
                setBuilding(false);
                stopped(detail);
                if (listener == null) shutdown(null);
            });
        }
    }

    private void remember(String line) {
        synchronized (recentOutput) {
            recentOutput.addLast(line);
            while (recentOutput.size() > 20) recentOutput.removeFirst();
        }
    }

    private void hostEvent(String json) {
        try {
            JSONObject event = new JSONObject(json);
            if ("launch".equals(event.optString("event"))) {
                post(() -> {
                    if (listener != null) listener.onLaunch(event);
                });
            }
        } catch (Exception e) {
            Log.w(TAG, "ignored host event: " + json, e);
        }
    }

    /** About once a second: cheap, and the notification never needs more. */
    private void pollProgress() {
        while (!Thread.currentThread().isInterrupted()) {
            String base = url;
            if (base != null) {
                try {
                    JSONObject status = new JSONObject(get(base + "progress"));
                    String state = status.optString("state");
                    JSONObject progress = status.optJSONObject("progress");
                    int percent = progress == null ? -1 : progress.optInt("percent", -1);
                    String phase = progress == null ? "" : progress.optString("phaseLabel");
                    post(() -> onProgress(state, percent, phase));
                } catch (Exception e) {
                    // The server is starting or stopping; the reader thread decides.
                }
            }
            try {
                Thread.sleep(1000);
            } catch (InterruptedException e) {
                return;
            }
        }
    }

    private void onProgress(String state, int percent, String phase) {
        boolean nowBuilding = "building".equals(state);
        if (nowBuilding != building) setBuilding(nowBuilding);
        if (nowBuilding && (percent != lastPercent || !phase.equals(lastPhase))) {
            String text = phase.isEmpty() ? "Building the game" : phase;
            getSystemService(NotificationManager.class).notify(ONGOING_ID,
                    ongoing(text + (percent >= 0 ? " · " + percent + "%" : ""), percent));
        }
        if (!state.equals(lastState) && "building".equals(lastState)) {
            boolean succeeded = "succeeded".equals(state);
            finished(succeeded ? "Your game is ready to play." : "The build did not finish. Open the Workshop for details.",
                    succeeded);
        }
        lastState = state;
        lastPercent = percent;
        lastPhase = phase;
    }

    private void setBuilding(boolean value) {
        building = value;
        if (value) {
            getSystemService(NotificationManager.class).cancel(RESULT_ID);
            // Bounded: a build that hangs must not hold the CPU awake forever.
            wakeLock.acquire(2 * 60 * 60 * 1000L);
        } else {
            if (wakeLock.isHeld()) wakeLock.release();
            getSystemService(NotificationManager.class).notify(ONGOING_ID,
                    ongoing("The Workshop is open", -1));
        }
        if (listener != null) listener.onBuilding(value);
        if (!value && listener == null) shutdown(null);
    }

    private void finished(String text, boolean succeeded) {
        Notification notification = new Notification.Builder(this, CHANNEL_RESULT)
                .setSmallIcon(android.R.drawable.stat_sys_download_done)
                .setContentTitle(succeeded ? "Build complete" : "Build failed")
                .setContentText(text)
                .setContentIntent(openWorkshop())
                .setAutoCancel(true)
                .build();
        getSystemService(NotificationManager.class).notify(RESULT_ID, notification);
    }

    private Notification ongoing(String text, int percent) {
        Notification.Builder builder = new Notification.Builder(this, CHANNEL_PROGRESS)
                .setSmallIcon(android.R.drawable.stat_sys_download)
                .setContentTitle(building ? "Building ActRaiser Recomp" : "ActRaiser Builder")
                .setContentText(text)
                .setContentIntent(openWorkshop())
                .setOnlyAlertOnce(true)
                .setOngoing(true)
                .setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE);
        if (building) builder.setProgress(100, Math.max(percent, 0), percent < 0);
        return builder.build();
    }

    private PendingIntent openWorkshop() {
        Intent intent = new Intent(this, BuilderActivity.class)
                .setFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        return PendingIntent.getActivity(this, 0, intent,
                PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private void preparing(String message, int percent) {
        preparing = message;
        preparingPercent = percent;
        if (listener != null) listener.onPreparing(message, percent);
    }

    private void stopped(String message) {
        stoppedMessage = message;
        if (listener != null) listener.onStopped(message);
    }

    private void stopServer() {
        java.lang.Process process;
        synchronized (this) {
            stopping = true;
            process = server;
            server = null;
        }
        String base = url;
        url = null;
        if (process == null) return;
        // Ask the server to stop its helpers first, then make sure it is gone.
        new Thread(() -> {
            if (base != null) {
                try {
                    post(base + "close");
                } catch (Exception ignored) {
                }
            }
            try {
                if (!process.waitFor(3, java.util.concurrent.TimeUnit.SECONDS)) process.destroyForcibly();
            } catch (InterruptedException e) {
                process.destroyForcibly();
            }
        }, "builder-stop").start();
    }

    private void post(Runnable task) {
        main.post(task);
    }

    static String get(String address) throws IOException {
        HttpURLConnection connection = (HttpURLConnection) new URL(address).openConnection();
        connection.setConnectTimeout(2000);
        connection.setReadTimeout(5000);
        try (InputStream in = connection.getInputStream()) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buffer = new byte[8192];
            for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
            return out.toString("UTF-8");
        } finally {
            connection.disconnect();
        }
    }

    private static void post(String address) throws IOException {
        HttpURLConnection connection = (HttpURLConnection) new URL(address).openConnection();
        connection.setConnectTimeout(2000);
        connection.setReadTimeout(3000);
        connection.setRequestMethod("POST");
        connection.setDoOutput(true);
        connection.getOutputStream().close();
        try {
            connection.getResponseCode();
        } finally {
            connection.disconnect();
        }
    }
}
