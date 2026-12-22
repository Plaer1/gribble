package org.gribble.renderercheck;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.net.Uri;
import android.os.Bundle;
import android.system.Os;
import android.util.Log;
import android.widget.ImageView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.Map;
import java.util.concurrent.Executors;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

public class RenderActivity extends Activity {
    private static final ExecutorService worker = Executors.newSingleThreadExecutor();
    // Profile maintenance must never overlap a running Hub.
    protected static void enqueueRendererWork(Runnable task) { worker.execute(task); }
    private volatile boolean stopped;
    private volatile Process process;
    private TextView label;
    private LiveSurface surface;
    private volatile boolean applying;
    private boolean handedOff;

    protected String settingsLocation() { return "about:settings#appearance"; }
    protected File rendererHome() { return getFilesDir(); }
    protected void prepareSettings(File home) throws Exception {}
    protected void addControls(android.widget.LinearLayout root) {}
    protected void discardSettings() {}
    protected void onSaved() {}
    protected Boolean editorQuery(String message) { return null; }
    protected void onReady() {}
    protected void configureLaunch(ProcessBuilder launch, File home) throws Exception {}
    protected void onNavigation(String url, boolean loading, boolean back, boolean forward) {}
    protected final void navigate(String url) { surface.navigate(url); }
    protected final void jumpToSetting(int index, int ticket) { surface.jumpToSetting(index, ticket); }
    protected final void navigateBack() { surface.back(); }
    protected final void navigateForward() { surface.forward(); }
    protected void onPickerFinished() {}
    protected final void pickElement(int mode) { surface.pickElement(mode); }
    protected final boolean applyPageStyle(String style, boolean reset) { return surface.applyPageStyle(style, reset); }
    protected final void reloadPage() { surface.reload(); }
    protected final void focusPage() { surface.requestFocus(); }
    protected File errorLog(File home) { return new File(getCacheDir(), "hub.log"); }
    protected void renderFailed(Exception error) {
        label.setText(error.getMessage() == null ? "Unable to start Gribble" : error.getMessage());
        label.setVisibility(android.view.View.VISIBLE);
        if (surface != null) {
            surface.stop();
            surface.setVisibility(android.view.View.GONE);
        }
    }

    protected final void applySettings() {
        if (process == null || applying || stopped) return;
        applying = true;
        surface.commit();
    }

    void commitFailed() {
        applying = false;
        android.widget.Toast.makeText(this, "Gribble is still busy. Try Apply again.", android.widget.Toast.LENGTH_LONG).show();
        onReady();
    }

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::handleBack);
        label = new TextView(this);
        label.setGravity(android.view.Gravity.CENTER);
        label.setText("Starting Gribble…");
        if (getIntent().getBooleanExtra("snapshot", false)) {
            setContentView(label);
        } else {
            surface = new LiveSurface(this);
            android.widget.LinearLayout root = new android.widget.LinearLayout(this);
            root.setOrientation(android.widget.LinearLayout.VERTICAL);
            root.setOnApplyWindowInsetsListener((view, insets) -> {
                android.graphics.Insets bars = insets.getInsets(android.view.WindowInsets.Type.systemBars()
                        | android.view.WindowInsets.Type.ime() | android.view.WindowInsets.Type.displayCutout());
                view.setPadding(bars.left, bars.top, bars.right, bars.bottom);
                return insets;
            });
            addControls(root);
            android.widget.FrameLayout stage = new android.widget.FrameLayout(this);
            stage.addView(surface);
            stage.addView(label);
            root.addView(stage, new android.widget.LinearLayout.LayoutParams(-1, 0, 1));
            setContentView(root);
            surface.requestFocus();
        }
        worker.execute(() -> {
            try {
                Bitmap bitmap = render();
                if (bitmap == null) return;
                runOnUiThread(() -> {
                    if (stopped) return;
                    ImageView image = new ImageView(this);
                    image.setBackgroundColor(0xff132536);
                    image.setImageBitmap(bitmap);
                    image.setContentDescription("Native Gribble output");
                    setContentView(image);
                    Log.i("GribbleCheck", "Frame " + bitmap.getWidth() + "x" + bitmap.getHeight());
                });
            } catch (Exception error) {
                Log.e("GribbleCheck", "Render failed", error);
                runOnUiThread(() -> { if (!stopped) {
                        renderFailed(error);
                    } });
            } finally {
                stopHub();
                if (!handedOff) discardSettings();
            }
        });
    }

    private void stopHub() {
        Process hub = process;
        if (hub != null && hub.isAlive()) hub.destroyForcibly();
    }

    private void handleBack() {
        if (applying) finish();
        else if (surface != null && process != null && process.isAlive()) surface.back();
        else finish();
    }

    @Override public void onDestroy() {
        stopped = true;
        if (surface != null) {
            surface.stop();
            new android.os.Handler(getMainLooper()).postDelayed(this::stopHub, 2000);
        } else {
            stopHub();
        }
        super.onDestroy();
    }

    static byte[] catalogBootstrap(String locale, String json) {
        String script = "if (!document.getElementById('gribble-ui-messages')) {"
            + "const data = document.createElement('script');"
            + "data.type = 'application/json'; data.id = 'gribble-ui-messages';"
            + "data.lang = " + org.json.JSONObject.quote(locale) + ";"
            + "data.textContent = " + org.json.JSONObject.quote(json) + ";"
            + "document.head.appendChild(data); }\n";
        return script.getBytes(StandardCharsets.UTF_8);
    }

    public static void prepareRuntime(android.content.Context context, File home, ProcessBuilder launch,
            File log, java.util.function.BooleanSupplier cancelled) throws Exception {
        File bin = new File(context.getApplicationInfo().nativeLibraryDir);
        File links = new File(home, "lib");
        links.mkdirs();
        try (BufferedReader names = new BufferedReader(new InputStreamReader(context.getAssets().open("aliases.txt")))) {
            String name;
            while ((name = names.readLine()) != null) {
                File alias = new File(links, name);
                if (java.nio.file.Files.isSymbolicLink(alias.toPath())) java.nio.file.Files.delete(alias.toPath());
                Os.symlink(new File(bin, name + ".so").getPath(), alias.getPath());
            }
        }
        String language = context.getResources().getConfiguration().getLocales().get(0).getLanguage();
        String locale = "zh".equals(language) ? "zh-CN" : "hi".equals(language) ? "hi" : "en";
        try (ZipInputStream zip = new ZipInputStream(context.getAssets().open("share.zip"))) {
            ZipEntry entry;
            byte[] buffer = new byte[65536];
            while ((entry = zip.getNextEntry()) != null) {
                if (cancelled.getAsBoolean()) throw new InterruptedException();
                File file = new File(home, entry.getName());
                if (KitchenPack.PATH.equals(entry.getName())) {
                    File parent = file.getParentFile();
                    if (!parent.getCanonicalPath().startsWith(home.getCanonicalPath() + "/share/"))
                        throw new IOException("Invalid artwork path");
                    java.nio.file.Files.deleteIfExists(file.toPath());
                }
                if (!file.getCanonicalPath().startsWith(home.getCanonicalPath() + "/share/"))
                    throw new IOException("Invalid resource path");
                file.getParentFile().mkdirs();
                try (FileOutputStream stream = new FileOutputStream(file)) {
                    if (!"en".equals(locale) && "share/Lagom/ladybird/about-pages/localization.js".equals(entry.getName())) {
                        // Prebuilt services may leave the HTML message marker untouched.
                        // Supply the same data node once per page, without rewriting each HTML template.
                        try (java.io.InputStream catalog = context.getAssets().open("locales/" + locale + ".json")) {
                            stream.write(catalogBootstrap(locale, new String(catalog.readAllBytes(), StandardCharsets.UTF_8)));
                        } catch (java.io.FileNotFoundException ignored) {
                            // The shared helper falls back to English.
                        }
                    }
                    int count;
                    while ((count = zip.read(buffer)) > 0) stream.write(buffer, 0, count);
                }
            }
        }
        KitchenPack pack = KitchenPack.get(context);
        if (pack != null) pack.install(context, home, cancelled);
        launch.directory(home);
        launch.redirectError(log);
        Map<String,String> env = launch.environment();
        env.put("HOME", home.getPath());
        env.put("GRIBBLE_UI_LOCALE", locale);
        env.put("GRIBBLE_ANDROID_NIGHT", LiveSurface.isNight(context.getResources().getConfiguration()) ? "1" : "0");
        env.put("TZ", java.util.TimeZone.getDefault().getID());
        env.put("LD_LIBRARY_PATH", bin + ":" + links);
        env.put("TMPDIR", context.getCacheDir().getPath());
        for (String key : new String[]{"XDG_RUNTIME_DIR", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"}) {
            File dir = new File(home, key);
            dir.mkdirs();
            env.put(key, dir.getPath());
        }
    }

    private Bitmap render() throws Exception {
        File home = rendererHome();
        home.mkdirs();
        File bin = new File(getApplicationInfo().nativeLibraryDir);
        File png = new File(getCacheDir(), "frame.png");
        if (png.exists() && !png.delete()) throw new IOException("Cannot clear previous frame");
        String html = "<!doctype html><style>body{margin:0;height:100vh;display:grid;place-items:center;background:#132536;color:#96efd3;font:28px sans-serif}main{padding:20px;border:3px solid;border-radius:16px}</style><main>Loading</main><script>document.querySelector('main').textContent='Gribble '+(6*7)</script>";
        ProcessBuilder launch = new ProcessBuilder(new File(bin, "libladybird-hub.so").getPath(),
            "--headless=screenshot", "--force-cpu-painting", "--window-width=360", "--window-height=240", "--screenshot-delay=2",
            "--screenshot-path=" + png, "data:text/html," + Uri.encode(html));
        if (surface != null) {
            surface.prepare(home);
            try (java.io.InputStream page = getAssets().open("viewport.html")) {
                html = new String(page.readAllBytes(), java.nio.charset.StandardCharsets.UTF_8);
            }
            String destination = getIntent().getBooleanExtra("fixture", false)
                    ? "data:text/html," + Uri.encode(html) : settingsLocation();
            launch.command(new File(bin, "libladybird-hub.so").getPath(), "--headless=manual",
                "--force-cpu-painting", "--window-width=400", "--window-height=800", destination);
            launch.environment().put("GRIBBLE_ANDROID_VIEWPORT", "1");
        }
        prepareRuntime(this, home, launch, errorLog(home), () -> stopped);
        if (stopped) throw new InterruptedException();
        prepareSettings(home);
        configureLaunch(launch, home);
        if (stopped) throw new InterruptedException();
        process = launch.start();
        if (stopped) throw new InterruptedException();
        if (surface != null) {
            surface.pump(process, () -> { if (!stopped) {
                    label.setVisibility(android.view.View.GONE);
                    onReady();
                } });
            if (applying && !stopped) {
                if (!process.waitFor(5, TimeUnit.SECONDS) || process.exitValue() != 0)
                    throw new IOException("Settings could not be saved. Go back to try again.");
                handedOff = true;
                runOnUiThread(() -> {
                    if (!stopped && !isFinishing()) onSaved();
                    else discardSettings();
                });
                return null;
            }
            if (stopped) process.waitFor(2, TimeUnit.SECONDS);
            if (!stopped && !isFinishing()) throw new IOException("Viewport disconnected");
            return null;
        }
        if (!process.waitFor(25, TimeUnit.SECONDS)) throw new IOException("Hub timed out");
        if (process.exitValue() != 0) throw new IOException("Hub exited " + process.exitValue());
        Bitmap bitmap = BitmapFactory.decodeFile(png.getPath());
        if (bitmap == null) throw new IOException("Missing native frame");
        return bitmap;
    }
}
