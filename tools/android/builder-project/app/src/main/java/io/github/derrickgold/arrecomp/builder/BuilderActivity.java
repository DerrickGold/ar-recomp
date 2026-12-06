package io.github.derrickgold.arrecomp.builder;

import android.Manifest;
import android.app.Activity;
import android.app.UiModeManager;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.os.IBinder;
import android.util.Log;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.webkit.ConsoleMessage;
import android.webkit.URLUtil;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import org.json.JSONObject;

/**
 * The Workshop: the Builder's own web page, served by BuilderService on
 * 127.0.0.1 and shown full screen. The page detects the phone and switches to
 * its touch layout. File pickers and downloads go through Android's document
 * picker; Play opens GameActivity.
 */
public class BuilderActivity extends Activity implements BuilderService.Listener {
    private static final int PICK_FILES = 1;
    private static final int SAVE_FILE = 2;

    private WebView web;
    private LinearLayout status;
    private TextView statusText;
    private ProgressBar statusProgress;
    private Button retry;
    private BuilderService service;
    private String origin;
    private ValueCallback<Uri[]> pendingPick;
    private String pendingDownload;
    private String stickDirection = "";
    private int stickDevice;

    private final ServiceConnection connection = new ServiceConnection() {
        @Override
        public void onServiceConnected(ComponentName name, IBinder binder) {
            service = ((BuilderService.Local) binder).service();
            service.setListener(BuilderActivity.this);
        }

        @Override
        public void onServiceDisconnected(ComponentName name) {
            service = null;
        }
    };

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        FrameLayout frame = new FrameLayout(this);
        frame.setBackgroundColor(Color.rgb(16, 18, 24));
        web = new WebView(this);
        web.setFocusableInTouchMode(true);
        web.setVisibility(View.INVISIBLE);
        web.setBackgroundColor(Color.rgb(16, 18, 24));
        configureWebView();
        frame.addView(web, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        frame.addView(buildStatusView(), new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        // Apps targeting Android 15 draw edge to edge; keep the page clear of
        // the status bar, navigation bar, display cutout and keyboard.
        frame.setOnApplyWindowInsetsListener((view, insets) -> {
            android.graphics.Insets bars = insets.getInsets(WindowInsets.Type.systemBars()
                    | WindowInsets.Type.displayCutout() | WindowInsets.Type.ime());
            view.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return WindowInsets.CONSUMED;
        });
        setContentView(frame);
        if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {Manifest.permission.POST_NOTIFICATIONS}, 0);
        }
        startWorkshop();
    }

    private void startWorkshop() {
        Intent intent = new Intent(this, BuilderService.class);
        startForegroundService(intent);
        bindService(intent, connection, Context.BIND_AUTO_CREATE);
    }

    private View buildStatusView() {
        status = new LinearLayout(this);
        status.setOrientation(LinearLayout.VERTICAL);
        status.setGravity(Gravity.CENTER);
        int pad = (int) (24 * getResources().getDisplayMetrics().density);
        status.setPadding(pad, pad, pad, pad);
        statusText = new TextView(this);
        statusText.setTextColor(Color.rgb(230, 232, 240));
        statusText.setTextSize(17);
        statusText.setGravity(Gravity.CENTER);
        statusText.setText("Opening the Workshop…");
        statusProgress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        statusProgress.setIndeterminate(true);
        retry = new Button(this);
        retry.setText("Start again");
        retry.setVisibility(View.GONE);
        retry.setOnClickListener(v -> {
            retry.setVisibility(View.GONE);
            statusProgress.setVisibility(View.VISIBLE);
            statusText.setText("Opening the Workshop…");
            // The service is still bound; starting it again restarts a
            // server that has stopped.
            startForegroundService(new Intent(this, BuilderService.class));
        });
        status.addView(statusText);
        status.addView(statusProgress, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        status.addView(retry, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return status;
    }

    private void configureWebView() {
        if ((getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
            WebView.setWebContentsDebuggingEnabled(true);
        }
        WebSettings settings = web.getSettings();
        settings.setJavaScriptEnabled(true);
        settings.setDomStorageEnabled(true);
        settings.setMediaPlaybackRequiresUserGesture(false);
        settings.setAllowFileAccess(false);
        settings.setAllowContentAccess(false);
        // Lets the page pick its phone layout and phone wording.
        UiModeManager mode = getSystemService(UiModeManager.class);
        boolean tv = getPackageManager().hasSystemFeature(PackageManager.FEATURE_LEANBACK)
                || (mode != null && mode.getCurrentModeType() == Configuration.UI_MODE_TYPE_TELEVISION)
                || getIntent().hasCategory(Intent.CATEGORY_LEANBACK_LAUNCHER);
        settings.setUserAgentString(settings.getUserAgentString() + " ActRaiserBuilderAndroid/1"
                + (tv ? " ActRaiserBuilderTV/1" : ""));
        web.setWebViewClient(new WebViewClient() {
            @Override
            public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                Uri uri = request.getUrl();
                if (origin != null && uri.toString().startsWith(origin)) return false;
                // Links out of the Workshop (help, licences) open in the browser.
                try {
                    startActivity(new Intent(Intent.ACTION_VIEW, uri));
                } catch (Exception e) {
                    Log.w(BuilderService.TAG, "no app for " + uri);
                }
                return true;
            }
        });
        web.setWebChromeClient(new WebChromeClient() {
            @Override
            public boolean onConsoleMessage(ConsoleMessage message) {
                Log.i(BuilderService.TAG, "page " + message.messageLevel() + ": " + message.message());
                return true;
            }

            @Override
            public boolean onShowFileChooser(WebView view, ValueCallback<Uri[]> callback,
                    FileChooserParams params) {
                if (pendingPick != null) pendingPick.onReceiveValue(null);
                pendingPick = callback;
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT)
                        .addCategory(Intent.CATEGORY_OPENABLE)
                        .setType("*/*");
                if (params.getMode() == FileChooserParams.MODE_OPEN_MULTIPLE) {
                    intent.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
                }
                try {
                    try {
                        startActivityForResult(intent, PICK_FILES);
                    } catch (ActivityNotFoundException missingDocumentsUi) {
                        intent.setAction(Intent.ACTION_GET_CONTENT);
                        startActivityForResult(intent, PICK_FILES);
                    }
                } catch (Exception e) {
                    pendingPick = null;
                    callback.onReceiveValue(null);
                    Toast.makeText(BuilderActivity.this, R.string.android_picker_unavailable,
                            Toast.LENGTH_LONG).show();
                }
                return true;
            }
        });
        web.setDownloadListener((url, userAgent, disposition, mime, length) -> {
            if (origin == null || !url.startsWith(origin)) {
                Toast.makeText(this, "This download is not available on Android yet.", Toast.LENGTH_LONG).show();
                return;
            }
            pendingDownload = url;
            Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT)
                    .addCategory(Intent.CATEGORY_OPENABLE)
                    .setType(mime == null || mime.isEmpty() ? "application/octet-stream" : mime)
                    .putExtra(Intent.EXTRA_TITLE, URLUtil.guessFileName(url, disposition, mime));
            startActivityForResult(intent, SAVE_FILE);
        });
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        if (request == PICK_FILES && pendingPick != null) {
            Uri[] uris = null;
            if (result == RESULT_OK && data != null) {
                ClipData clip = data.getClipData();
                if (clip != null) {
                    uris = new Uri[clip.getItemCount()];
                    for (int i = 0; i < uris.length; i++) uris[i] = clip.getItemAt(i).getUri();
                } else if (data.getData() != null) {
                    uris = new Uri[] {data.getData()};
                }
            }
            pendingPick.onReceiveValue(uris);
            pendingPick = null;
        } else if (request == SAVE_FILE) {
            String url = pendingDownload;
            pendingDownload = null;
            if (result == RESULT_OK && data != null && data.getData() != null && url != null) {
                saveDownload(url, data.getData());
            }
        }
    }

    private void saveDownload(String url, Uri destination) {
        new Thread(() -> {
            String message = "Saved.";
            try {
                HttpURLConnection connection = (HttpURLConnection) new URL(url).openConnection();
                try (InputStream in = connection.getInputStream();
                     OutputStream out = getContentResolver().openOutputStream(destination, "wt")) {
                    if (out == null) throw new java.io.IOException("no output");
                    byte[] buffer = new byte[1 << 16];
                    for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
                } finally {
                    connection.disconnect();
                }
            } catch (Exception e) {
                Log.w(BuilderService.TAG, "download failed", e);
                message = "The file could not be saved.";
            }
            String text = message;
            runOnUiThread(() -> Toast.makeText(this, text, Toast.LENGTH_SHORT).show());
        }, "builder-download").start();
    }

    @Override
    public void onPreparing(String message, int percent) {
        status.setVisibility(View.VISIBLE);
        statusText.setText(message);
        statusProgress.setIndeterminate(percent < 0);
        if (percent >= 0) statusProgress.setProgress(percent);
    }

    @Override
    public void onReady(String url) {
        String base = Uri.parse(url).buildUpon().path("/").build().toString();
        origin = base.endsWith("/") ? base.substring(0, base.length() - 1) : base;
        web.setVisibility(View.VISIBLE);
        if (!url.equals(web.getUrl())) {
            web.loadUrl(url);
            web.requestFocus();
        }
        status.setVisibility(View.GONE);
    }

    @Override
    public void onBuilding(boolean building) {
        // Off screen, Android runs the build on the slow cores only.
        if (building) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }

    @Override
    public void onLaunch(JSONObject event) {
        String library = event.optString("library");
        File game = new File(getFilesDir(), "game");
        if (!GameActivity.trusted(game, library)) {
            Toast.makeText(this, "The built game could not be found. Build it again.", Toast.LENGTH_LONG).show();
            return;
        }
        Intent intent = new Intent(this, GameActivity.class)
                .putExtra(GameActivity.EXTRA_LIBRARY, library)
                .putExtra(GameActivity.EXTRA_DATA_ROOT, event.optString("dataRoot", game.getPath()))
                .putExtra(GameActivity.EXTRA_MOD_RECOVERY, event.optString("modRecovery"));
        String rom = event.optString("rom");
        if (!rom.isEmpty()) intent.putExtra(GameActivity.EXTRA_ROM, rom);
        startActivity(intent);
    }

    @Override
    public void onStopped(String message) {
        web.setVisibility(View.INVISIBLE);
        status.setVisibility(View.VISIBLE);
        statusProgress.setVisibility(View.GONE);
        statusText.setText(message);
        retry.setVisibility(View.VISIBLE);
        onBuilding(false);
    }

    @Override
    protected void onPause() {
        super.onPause();
        stickDirection = "";
        // Stop page animations while the Workshop is not visible; a build
        // keeps going in BuilderService.
        web.onPause();
    }

    @Override
    protected void onResume() {
        super.onResume();
        web.onResume();
    }

    @Override
    public void onBackPressed() {
        if (web.getVisibility() != View.VISIBLE) {
            super.onBackPressed();
            return;
        }
        web.evaluateJavascript("window.workshopAndroidNavigate?.('back') ?? false", result -> {
            if (!"true".equals(result) && !isFinishing() && !isDestroyed()) {
                if (web.canGoBack()) web.goBack();
                else super.onBackPressed();
            }
        });
    }

    private void navigate(String action) {
        String script = "window.workshopAndroidNavigate?.(" + JSONObject.quote(action) + ") ?? false";
        web.evaluateJavascript(script, action.equals("confirm") ? result -> {
            if (!"true".equals(result) && !isFinishing() && !isDestroyed()) {
                web.dispatchKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_ENTER));
                web.dispatchKeyEvent(new KeyEvent(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_ENTER));
            }
        } : null);
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (web == null || web.getVisibility() != View.VISIBLE) return super.dispatchKeyEvent(event);
        String action;
        switch (event.getKeyCode()) {
            case KeyEvent.KEYCODE_DPAD_UP: action = "up"; break;
            case KeyEvent.KEYCODE_DPAD_DOWN: action = "down"; break;
            case KeyEvent.KEYCODE_DPAD_LEFT: action = "left"; break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: action = "right"; break;
            case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_BUTTON_A: action = "confirm"; break;
            case KeyEvent.KEYCODE_BUTTON_B: action = "back"; break;
            case KeyEvent.KEYCODE_BUTTON_X: action = "west"; break;
            case KeyEvent.KEYCODE_BUTTON_Y: action = "north"; break;
            case KeyEvent.KEYCODE_BUTTON_L1: action = "page-up"; break;
            case KeyEvent.KEYCODE_BUTTON_R1: action = "page-down"; break;
            case KeyEvent.KEYCODE_MENU:
            case KeyEvent.KEYCODE_BUTTON_START: action = "menu"; break;
            case KeyEvent.KEYCODE_BACK:
                if (event.getAction() == KeyEvent.ACTION_UP) onBackPressed();
                return true;
            default: return super.dispatchKeyEvent(event);
        }
        if (event.getAction() == KeyEvent.ACTION_DOWN &&
                (event.getRepeatCount() == 0 || action.equals("up") || action.equals("down")
                        || action.equals("left") || action.equals("right"))) navigate(action);
        return true;
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (web == null || web.getVisibility() != View.VISIBLE ||
                !event.isFromSource(InputDevice.SOURCE_JOYSTICK) || event.getAction() != MotionEvent.ACTION_MOVE)
            return super.dispatchGenericMotionEvent(event);
        float x = event.getAxisValue(MotionEvent.AXIS_HAT_X);
        float y = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
        if (x == 0 && y == 0) {
            x = event.getAxisValue(MotionEvent.AXIS_X);
            y = event.getAxisValue(MotionEvent.AXIS_Y);
        }
        String direction = "";
        if (Math.max(Math.abs(x), Math.abs(y)) >= .55f)
            direction = Math.abs(x) > Math.abs(y) ? (x < 0 ? "left" : "right") : (y < 0 ? "up" : "down");
        if ((event.getDeviceId() != stickDevice || !direction.equals(stickDirection)) &&
                !direction.isEmpty()) navigate(direction);
        stickDevice = event.getDeviceId();
        stickDirection = direction;
        return true;
    }

    @Override
    protected void onDestroy() {
        if (service != null) {
            service.setListener(null);
            unbindService(connection);
            service = null;
        }
        web.destroy();
        super.onDestroy();
    }
}
