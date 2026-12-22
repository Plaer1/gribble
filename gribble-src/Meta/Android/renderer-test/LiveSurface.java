package org.gribble.renderercheck;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.Configuration;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.text.InputType;
import android.util.Log;
import android.view.GestureDetector;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import java.io.File;
import java.io.IOException;
import java.io.DataInputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class LiveSurface extends SurfaceView implements SurfaceHolder.Callback {
    public interface TabEvents {
        void navigation(String url, String title, boolean loading, boolean back, boolean forward, int window);
    }
    private final TabEvents tab;
    private final Activity activity;
    private final GestureDetector gestures;
    private final ExecutorService writer = Executors.newSingleThreadExecutor();
    private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG);
    private final float density;
    private volatile OutputStream commands;
    private volatile int width, height;
    private volatile boolean visible;
    private volatile boolean stopped;
    private ByteBuffer pixels;
    private final Object frameLock = new Object();
    private Bitmap frame;

    // The surface reader may be writing the next frame. Never expose its mutable bitmap.
    public Bitmap previewFrame() {
        synchronized (frameLock) {
            if (frame == null || stopped || tab == null) return null;
            float scale = Math.min(320f / frame.getWidth(), 360f / frame.getHeight());
            Bitmap copy = Bitmap.createBitmap(Math.max(1, Math.round(frame.getWidth()*scale)),
                Math.max(1, Math.round(frame.getHeight()*scale)), Bitmap.Config.ARGB_8888);
            new Canvas(copy).drawBitmap(frame, null, new Rect(0,0,copy.getWidth(),copy.getHeight()), new Paint(Paint.FILTER_BITMAP_FLAG));
            return copy;
        }
    }
    private int frames;
    private final ViewportDialogs dialogs;
    private boolean scrolling, dragging;
    private boolean committing;
    private final Runnable commitTimeout = this::timeout;
    private void timeout() {
        if (!committing || stopped) return;
        committing = false;
        ((RenderActivity) activity).commitFailed();
    }

    LiveSurface(RenderActivity host) { this(host, null); }

    public LiveSurface(Activity host, TabEvents tab) {
        super(host);
        activity = host;
        this.tab = tab;
        dialogs = new ViewportDialogs(host, (op, token, answer) -> send(op, token, answer, 0));
        density = getResources().getDisplayMetrics().density;
        setFocusableInTouchMode(true);
        getHolder().addCallback(this);
        gestures = new GestureDetector(host, new GestureDetector.SimpleOnGestureListener() {
            @Override public boolean onDown(MotionEvent e) { return true; }
            @Override public boolean onSingleTapUp(MotionEvent e) {
                send('T', px(e.getX()), px(e.getY()), 0);
                return true;
            }
            @Override public boolean onScroll(MotionEvent first, MotionEvent current, float dx, float dy) {
                if (!scrolling && !dragging) {
                    dragging = first != null && Math.abs(dx) > Math.abs(dy);
                    scrolling = !dragging;
                    if (dragging) send('D', px(first.getX()), px(first.getY()), 0);
                }
                send(dragging ? 'M' : 'W', px(current.getX()), px(current.getY()), px(dy));
                return true;
            }
        });
        // Each tap belongs to the displayed document. A second link can appear
        // at the same position while Android still considers it a double tap.
        gestures.setOnDoubleTapListener(null);
        gestures.setIsLongpressEnabled(false);
    }

    private int px(float position) { return Math.round(position / density); }

    public void prepare(File home) throws IOException {
        try (RandomAccessFile file = new RandomAccessFile(new File(home, "viewport.rgba"), "rw")) {
            file.setLength(8 + 4 * 2048 * 2048);
            pixels = file.getChannel().map(FileChannel.MapMode.READ_WRITE, 0, file.length()).order(ByteOrder.LITTLE_ENDIAN);
        }
    }

    static boolean isNight(Configuration config) {
        return (config.uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES;
    }

    private String sentZone;
    private Boolean sentNight;
    public synchronized void updateEnvironment(boolean night, String zone) {
        if (commands == null || stopped) return;
        boolean changed = !zone.equals(sentZone);
        if (!changed && sentNight != null && sentNight == night) return;
        byte[] bytes = zone.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        if (bytes.length == 0 || bytes.length > 128) return;
        send('z', bytes.length, night ? 1 : 0, changed ? 1 : 0, bytes);
        sentZone = zone;
        sentNight = night;
    }

    private void syncEnvironment() {
        updateEnvironment(isNight(getResources().getConfiguration()), java.util.TimeZone.getDefault().getID());
    }

    private final BroadcastReceiver zoneChanges = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) { syncEnvironment(); }
    };

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        activity.registerReceiver(zoneChanges, new IntentFilter(Intent.ACTION_TIMEZONE_CHANGED), Context.RECEIVER_NOT_EXPORTED);
        syncEnvironment();
    }

    @Override protected void onDetachedFromWindow() {
        activity.unregisterReceiver(zoneChanges);
        super.onDetachedFromWindow();
    }

    @Override protected void onConfigurationChanged(Configuration config) {
        super.onConfigurationChanged(config);
        updateEnvironment(isNight(config), java.util.TimeZone.getDefault().getID());
    }

    public void pump(Process hub, Runnable ready) throws IOException {
        commands = hub.getOutputStream();
        syncEnvironment();
        send('V', visible ? 1 : 0, 0, 0);
        resize();
        DataInputStream events = new DataInputStream(hub.getInputStream());
        // Browser tabs may queue navigation before Android attaches the surface.
        if (tab != null) activity.runOnUiThread(ready);
        for (int code; !stopped && (code = events.read()) != -1;) {
            switch (code) {
                case 'r':
                case 'a':
                case 'u':
                case 't':
                case 'm':
                case 'l':
                case 'd':
                case 'c':
                case 'k':
                case 'p':
                case 'b':
                case 'f':
                case 'T':
                case 'L':
                    int length = Integer.reverseBytes(events.readInt());
                    if (length < 1 || length > (code == 'l' ? 131072 : 65536)) throw new IOException("Invalid browser event");
                    byte[] event = new byte[length];
                    events.readFully(event);
                    try {
                        org.json.JSONArray state = new org.json.JSONArray(new String(event, java.nio.charset.StandardCharsets.UTF_8));
                        if (code == 'r') {
                            int count = state.getInt(0);
                            if (state.length() != 1 || count < 0) throw new IOException("Invalid page count");
                            activity.runOnUiThread(() -> {
                                if (!stopped && !activity.isFinishing() && onPageBlocks != null)
                                    onPageBlocks.accept(count);
                            });
                            break;
                        }
                        if (code == 'a') {
                            int mode = state.getInt(0);
                            if (state.length() != 1 || mode < -1 || mode > 1) throw new IOException("Invalid site theme");
                            activity.runOnUiThread(() -> {
                                if (!stopped && !activity.isFinishing() && onSiteTheme != null)
                                    onSiteTheme.accept(mode);
                            });
                            break;
                        }
                        if (code == 'u') {
                            int ticket = state.getInt(0);
                            int phase = state.getInt(1);
                            activity.runOnUiThread(() -> discardEvent(ticket, phase));
                            continue;
                        }
                        if (code == 't') {
                            int ticket = state.getInt(0);
                            if (state.length() != 9 || state.getJSONArray(8).length() > 32)
                                throw new IOException("Invalid performance sample");
                            activity.runOnUiThread(() -> {
                                if (stopped || activity.isFinishing() || ticket != performanceTicket) return;
                                if (performance != null) performance.received(state);
                                if (previewPerformance != null) previewPerformance.received(state);
                            });
                            break;
                        }
                        if (code == 'm') {
                            int ticket = state.getInt(0);
                            org.json.JSONArray rows = state.getJSONArray(1);
                            if (rows.length() > 128) throw new IOException("Invalid process count");
                            activity.runOnUiThread(() -> {
                                if (stopped || activity.isFinishing() || ticket != processTicket || inventory == null) return;
                                ProcessInventory callback = inventory;
                                inventory = null;
                                callback.received(rows);
                            });
                            break;
                        }
                        if (code == 'l') {
                            int ticket = state.getInt(0);
                            boolean ok = state.getBoolean(1);
                            long dropped = state.getLong(2);
                            org.json.JSONArray rows = state.getJSONArray(3);
                            if (rows.length() > 200) throw new IOException("Invalid request log size");
                            activity.runOnUiThread(() -> {
                                if (stopped || activity.isFinishing() || ticket != logTicket || logSnapshot == null) return;
                                LogSnapshot callback = logSnapshot;
                                logSnapshot = null;
                                callback.received(ok, dropped, rows);
                            });
                            break;
                        }
                        if (code == 'd') {
                            String id = state.getString(0);
                            activity.runOnUiThread(() -> {
                                SiteFixResult callback = siteFixResult;
                                siteFixResult = null;
                                if (!stopped && !activity.isFinishing() && callback != null) callback.received(id);
                            });
                            break;
                        }
                        if (code == 'c') {
                            long count = state.getLong(0);
                            int mask = state.getInt(1);
                            activity.runOnUiThread(() -> {
                                if (!stopped && !activity.isFinishing() && statistics != null)
                                    statistics.report(count,mask);
                            });
                            break;
                        }
                        if (code == 'p' || code == 'b' || code == 'k') {
                            boolean clearing = code == 'k';
                            boolean preferences = code == 'p';
                            int revision = state.getInt(0);
                            boolean ok = state.getBoolean(1);
                            activity.runOnUiThread(() -> {
                                if (stopped || activity.isFinishing()) return;
                                PolicyResult callback;
                                if (clearing) {
                                    finishRemoval(revision, ok);
                                    return;
                                }
                                if (preferences) {
                                    if (revision != preferenceRevision || preferencesApplied == null) return;
                                    callback = preferencesApplied;
                                    preferencesApplied = null;
                                } else {
                                    if (revision != policyRevision || applied == null) return;
                                    callback = applied;
                                    applied = null;
                                }
                                callback.received(ok);
                            });
                            break;
                        }
                        if (code == 'f') {
                            int ticket = state.getInt(0);
                            int index = state.getInt(1), total = state.getInt(2);
                            activity.runOnUiThread(() -> {
                                if (!stopped && !activity.isFinishing() && ticket == findTicket && matches != null)
                                    matches.result(index, total);
                            });
                            break;
                        }
                        if (code == 'T') {
                            int ticket = state.getInt(0);
                            String host = state.getString(1);
                            int mode = state.getInt(2);
                            String selector = state.getString(3);
                            activity.runOnUiThread(() -> {
                                if (stopped || activity.isFinishing() || ticket != pickTicket || picked == null) return;
                                Pick callback = picked;
                                picked = null;
                                callback.result(host, mode, selector);
                            });
                            break;
                        }
                        String url = state.getString(0);
                        boolean loading = state.getBoolean(1), back = state.getBoolean(2), forward = state.getBoolean(3);
                        String title = state.optString(4, "");
                        int window = state.optInt(5);
                        org.json.JSONArray history = state.optJSONArray(6);
                        activity.runOnUiThread(() -> {
                            if (stopped || activity.isFinishing()) return;
                            navigationHistory = history;
                            if (tab != null) tab.navigation(url, title, loading, back, forward, window);
                            else ((RenderActivity)activity).onNavigation(url, loading, back, forward);
                        });
                    } catch (org.json.JSONException error) {
                        throw new IOException("Invalid browser event", error);
                    }
                    break;
                case 'i':
                    // Never leave the previous document under the new window's address.
                    if (visible) {
                        Canvas blank = getHolder().lockCanvas();
                        if (blank != null) {
                            try { blank.drawColor(android.graphics.Color.WHITE); }
                            finally { getHolder().unlockCanvasAndPost(blank); }
                        }
                    }
                    activity.runOnUiThread(() -> {
                        if (stopped) return;
                        dialogs.close();
                        if (hasFocus()) keyboard(false);
                    });
                    break;
                case 'I':
                    post(() -> {
                        if (tab == null && !stopped && !activity.isFinishing()) ((RenderActivity)activity).onPickerFinished();
                    });
                    break;
                case 'F':
                    present();
                    if (tab == null && frames == 1) post(ready);
                    send('A', 0, 0, 0);
                    break;
                case 'E':
                    post(() -> {
                        if (committing && !stopped) stop();
                    });
                    break;
                case 'X': post(dialogs::closeSelect); break;
                case 'J':
                case 'S':
                case 'P':
                    Runnable display = dialogs.read(code, events, () -> tab == null || visible);
                    activity.runOnUiThread(() -> {
                        if (stopped || activity.isFinishing()) return;
                        display.run();
                    });
                    break;
                case 'K': activity.runOnUiThread(() -> { if (!stopped && visible && hasWindowFocus()) keyboard(true); }); break;
                case 'H': activity.runOnUiThread(() -> { if (!stopped && visible && hasFocus()) keyboard(false); }); break;
                case 'B': if (tab == null) post(activity::finish); break;
                default: throw new IOException("Unexpected viewport message " + code);
            }
        }
    }

    private void present() throws IOException {
        int w = pixels.getInt(0), h = pixels.getInt(4);
        if (w < 1 || w > 2048 || h < 1 || h > 2048) throw new IOException("Invalid frame dimensions");
        synchronized (frameLock) {
            if (frame == null || w != frame.getWidth() || h != frame.getHeight()) {
                frame = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
                Log.i("GribbleCheck", "Viewport " + w + "x" + h);
            }
            pixels.position(8);
            frame.copyPixelsFromBuffer(pixels);
        }
        if (!visible) return;
        Canvas canvas = getHolder().lockCanvas();
        if (canvas == null) return;
        try {
            canvas.drawBitmap(frame, null, new Rect(0, 0, canvas.getWidth(), canvas.getHeight()), paint);
        } finally {
            getHolder().unlockCanvasAndPost(canvas);
        }
        if (++frames == 1 || frames % 60 == 0) Log.i("GribbleCheck", "Presented " + frames);
    }

    public static final int MAX_FORM_BYTES = 4 * 1024 * 1024;

    private org.json.JSONArray navigationHistory;
    public org.json.JSONArray getNavigationHistory() { return navigationHistory; }

    public void reportAddresses(boolean enabled) {
        if (!enabled) navigationHistory = null;
        send('1', enabled ? 1 : 0, 0, 0);
    }

    public void restoreAddresses(String url, org.json.JSONArray history) {
        byte[] address = url.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        byte[] data = history.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8);
        if (data.length > 24576 || address.length == 0 || address.length > 8192) {
            navigate(url);
            return;
        }
        byte[] payload = ByteBuffer.allocate(address.length + data.length).put(address).put(data).array();
        send('2', payload.length, address.length, 0, payload);
    }

    public void navigate(String url) {
        navigate(url, null);
    }

    public void navigate(String url, String form) {
        byte[] bytes = url.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        if (bytes.length == 0 || bytes.length > 8192) throw new IllegalArgumentException("Invalid address length");
        if (form == null) {
            send('N', bytes.length, 0, 0, bytes);
            return;
        }
        if (form.isEmpty() || form.length() > MAX_FORM_BYTES) throw new IllegalArgumentException("Invalid form length");
        byte[] body = form.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        if (body.length > MAX_FORM_BYTES) throw new IllegalArgumentException("Form too large");
        byte[] payload = ByteBuffer.allocate(bytes.length + body.length).put(bytes).put(body).array();
        send('n', payload.length, bytes.length, 0, payload);
    }

    public interface SiteFixResult { void received(String id); }
    private SiteFixResult siteFixResult;

    public boolean checkSiteFixes(boolean reload, SiteFixResult result) {
        if (stopped || tab == null || commands == null || siteFixResult != null) return false;
        siteFixResult = result;
        send('d', reload ? 1 : 0, 0, 0);
        return true;
    }

    public interface Performance { void received(org.json.JSONArray sample); }
    private Performance performance;
    private int performanceTicket;
    private Performance previewPerformance;

    // Both subscribers share the same Hub stream. A hover must not replace the visible monitor.
    public void watchPreview(Performance callback) {
        if (tab == null || stopped || commands == null) return;
        boolean start = performance == null && previewPerformance == null;
        previewPerformance = callback;
        if (start) startPerformance();
    }

    public void unwatchPreview(Performance callback) {
        if (previewPerformance != callback) return;
        previewPerformance = null;
        if (!stopped && performance == null) send('t', 0, 0, 0);
    }

    private void startPerformance() {
        performanceTicket = performanceTicket == Integer.MAX_VALUE ? 1 : performanceTicket + 1;
        send('t', performanceTicket, 0, 0);
    }

    public int monitorPerformance(Performance callback) {
        if (tab == null || stopped || commands == null) return 0;
        performance = callback;
        startPerformance();
        return performanceTicket;
    }

    public void stopMonitoring(int ticket) {
        if (ticket != performanceTicket || performance == null) return;
        performance = null;
        if (!stopped && previewPerformance == null) send('t', 0, 0, 0);
    }

    public interface ProcessInventory { void received(org.json.JSONArray rows); }
    private ProcessInventory inventory;
    private int processTicket;

    public boolean requestProcesses(ProcessInventory callback) {
        if (tab == null || stopped || commands == null) return false;
        inventory = callback;
        processTicket = processTicket == Integer.MAX_VALUE ? 1 : processTicket + 1;
        send('m', processTicket, 0, 0);
        return true;
    }

    public interface LogSnapshot { void received(boolean ok, long dropped, org.json.JSONArray rows); }
    private LogSnapshot logSnapshot;
    private int logTicket;

    public boolean requestLog(boolean enabled, Long clearSince, LogSnapshot callback) {
        if (tab == null || stopped || commands == null) return false;
        logSnapshot = callback;
        logTicket = logTicket == Integer.MAX_VALUE ? 1 : logTicket + 1;
        byte[] payload = (clearSince == null ? "read" : clearSince.toString()).getBytes(java.nio.charset.StandardCharsets.US_ASCII);
        send('l', payload.length, logTicket, enabled ? 1 : 0, payload);
        return true;
    }

    public interface Statistics { void report(long count, int protections); }
    private Statistics statistics;
    public void readBlockingCount(Statistics callback) {
        if (tab == null || stopped || commands == null) return;
        statistics = callback;
        send('c', 0, 0, 0);
    }

    public interface PolicyResult { void received(boolean ok); }
    private PolicyResult applied;
    private int policyRevision;

    private PolicyResult removal;
    private int removalTicket;

    public boolean clearBrowsingData(boolean storage, boolean cache, PolicyResult result) {
        return clearBrowsingData(storage, cache, Long.MIN_VALUE, result);
    }

    public boolean clearBrowsingData(boolean storage, boolean cache, long since, PolicyResult result) {
        boolean timed = since != Long.MIN_VALUE;
        if (timed && (since <= 0 || since >= (1L << 62))) return false;
        int mask = (storage ? 1 : 0) | (cache ? 2 : 0);
        if (mask == 0 || stopped || tab == null || commands == null || removal != null) return false;
        removal = result;
        int ticket = removalTicket = removalTicket == Integer.MAX_VALUE ? 1 : removalTicket + 1;
        if (timed)
            send('K', ticket, ((int) (since >>> 32) << 2) | mask, (int) since);
        else
            send('k', ticket, mask, 0);
        removalHandler.postDelayed(removalTimeout, 10000);
        return true;
    }

    // A background or sleeping tab can be detached from the view hierarchy.
    private final android.os.Handler removalHandler = new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable removalTimeout = () -> finishRemoval(removalTicket, false);

    private void finishRemoval(int ticket, boolean ok) {
        if (ticket != removalTicket || removal == null) return;
        removalHandler.removeCallbacks(removalTimeout);
        PolicyResult result = removal;
        removal = null;
        result.received(ok);
    }

    private PolicyResult preferencesApplied;
    private int preferenceRevision;

    public boolean updateWebsitePreferences(byte[] bytes, PolicyResult result) {
        if (stopped || tab == null || commands == null || bytes.length == 0 || bytes.length > 8 * 1024 * 1024) return false;
        preferencesApplied = result;
        send('p', bytes.length, ++preferenceRevision, 0, bytes);
        return true;
    }

    public boolean updateBlocking(byte[] bytes, PolicyResult result) {
        if (stopped || tab == null || commands == null || bytes.length == 0 || bytes.length > 8 * 1024 * 1024) return false;
        applied = result;
        send('b', bytes.length, ++policyRevision, 0, bytes);
        return true;
    }

    public interface Matches { void result(int index, int total); }
    private int findTicket;
    private Matches matches;

    public boolean findText(String query, boolean matchCase, Matches listener) {
        byte[] bytes = query.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        if (tab == null || stopped || commands == null || bytes.length == 0 || bytes.length > 8192) return false;
        matches = listener;
        send('F', bytes.length, matchCase ? 1 : 0, ++findTicket, bytes);
        return true;
    }

    public boolean moveMatch(boolean next) {
        if (stopped || matches == null) return false;
        send('f', next ? 1 : -1, 0, findTicket);
        return true;
    }

    public void endFind() {
        matches = null;
        ++findTicket;
        send('f', 0, 0, 0);
    }

    public interface Pick { void result(String host, int mode, String selector); }
    private int pickTicket;
    private Pick picked;

    public void startPick(int mode, Pick callback) {
        if (tab == null || stopped) return;
        pickTicket = pickTicket == Integer.MAX_VALUE ? 1 : pickTicket + 1;
        picked = callback;
        send('Y', mode, pickTicket, 0);
    }

    public void cancelPick() {
        picked = null;
        pickElement(0);
    }

    void pickElement(int mode) { send('Y', mode, 0, 0); }

    public void stopLoading() { send('O', 0, 0, 0); }

    public boolean applyPageStyle(String style, boolean reset) {
        byte[] bytes = style.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        if (bytes.length == 0 || bytes.length > 2 * 1024 * 1024 || stopped || commands == null) return false;
        send('H', bytes.length, reset ? 1 : 0, 0, bytes);
        return true;
    }

    public void forward() { send('G', 0, 0, 0); }
    public void reload() { send('Z', 0, 0, 0); }

    private void send(int op, int x, int y, int value) {
        send(op, x, y, value, null);
    }

    private synchronized void send(int op, int x, int y, int value, byte[] data) {
        OutputStream pipe = commands;
        if (pipe == null || stopped) return;
        writer.execute(() -> {
            if (stopped && op != 'Q') return;
            try {
                byte[] packet = ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN)
                        .putInt(op).putInt(x).putInt(y).putInt(value).array();
                pipe.write(packet);
                if (data != null) pipe.write(data);
                pipe.flush();
            } catch (IOException error) {
                if (!stopped) Log.e("GribbleCheck", "Hub pipe closed", error);
            }
        });
    }

    void commit() {
        committing = true;
        send('E', 0, 0, 0);
        postDelayed(commitTimeout, 5000);
    }

    public interface Discard {
        boolean approve();
        void complete(boolean released);
    }

    public java.util.function.IntConsumer onPageBlocks;
    public java.util.function.IntConsumer onSiteTheme;
    public Runnable onWake;
    private Discard discard;
    private int discardTicket;
    private boolean committingDiscard;

    public boolean requestDiscard(Discard callback) {
        if (tab == null || visible || stopped || commands == null || discard != null) return false;
        discard = callback;
        int ticket = ++discardTicket;
        committingDiscard = false;
        send('u', ticket, 0, 0);
        activity.getWindow().getDecorView().postDelayed(() -> {
            if (discard == callback && ticket == discardTicket && !committingDiscard) {
                send('j', ticket, 0, 0);
                discardEvent(ticket, 0);
            }
        }, 5000);
        return true;
    }

    public void wakeTab() {
        if (!stopped) send('w', 0, 0, 0);
    }

    private void discardEvent(int ticket, int phase) {
        if (phase == 3) {
            if (!stopped && onWake != null) onWake.run();
            return;
        }
        if (discard == null || ticket != discardTicket) return;
        if (phase == 1) {
            committingDiscard = !visible && !activity.isFinishing() && discard.approve();
            send('j', ticket, committingDiscard ? 1 : 0, 0);
        } else {
            Discard callback = discard;
            discard = null;
            callback.complete(phase == 2);
        }
    }

    public synchronized void stop() {
        removeCallbacks(commitTimeout);
        if (stopped) return;
        send('Q', 0, 0, 0);
        stopped = true;
        previewPerformance = null;
        discardEvent(discardTicket, 0);
        onPageBlocks = null;
        onSiteTheme = null;
        onWake = null;
        performance = null;
        inventory = null;
        picked = null;
        matches = null;
        applied = null;
        finishRemoval(removalTicket, false);
        preferencesApplied = null;
        siteFixResult = null;
        statistics = null;
        logSnapshot = null;
        dialogs.close();
        writer.shutdown();
    }

    void jumpToSetting(int index, int ticket) {
        if (!stopped && tab == null && commands != null) send('I', index, ticket, 0);
    }

    public void closeWindow(int ticket) {
        if (ticket > 0 && tab != null && !stopped) send('q', ticket, 0, 0);
    }

    public void back() {
        if (commands == null) { if (tab == null) activity.finish(); }
        else send('B', 0, 0, 0);
    }

    private void resize() {
        if (width > 0 && height > 0) send('R', width, height, 0);
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        visible = true;
        send('V', 1, 0, 0);
    }
    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        visible = false;
        if (tab != null) dialogs.cancel();
        send('V', 0, 0, 0);
    }
    @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
        width = px(w);
        height = px(h);
        resize();
    }
    @Override public boolean onTouchEvent(MotionEvent event) {
        if (committing) return true;
        if (tab != null && event.getActionMasked() == MotionEvent.ACTION_DOWN) requestFocus();
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) scrolling = dragging = false;
        gestures.onTouchEvent(event);
        if (dragging && (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL)) {
            send(action == MotionEvent.ACTION_UP ? 'U' : 'X', px(event.getX()), px(event.getY()), 0);
            dragging = false;
        }
        return true;
    }

    private void keyboard(boolean show) {
        InputMethodManager ime = activity.getSystemService(InputMethodManager.class);
        if (show) {
            requestFocus();
            ime.showSoftInput(this, 0);
        } else {
            ime.hideSoftInputFromWindow(getWindowToken(), 0);
        }
    }

    @Override public boolean onCheckIsTextEditor() { return true; }
    @Override public InputConnection onCreateInputConnection(EditorInfo out) {
        out.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
        out.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_ACTION_DONE;
        return new BaseInputConnection(this, false) {
            @Override public boolean commitText(CharSequence text, int position) {
                text.codePoints().forEach(cp -> send('C', cp, 0, 0));
                return true;
            }
            @Override public boolean deleteSurroundingText(int before, int after) {
                for (int i = 0; i < Math.min(before, 128); i++) send('C', 8, 0, 0);
                return true;
            }
            @Override public boolean performEditorAction(int action) {
                send('C', 10, 0, 0);
                keyboard(false);
                return true;
            }
        };
    }

    @Override public boolean onKeyDown(int key, KeyEvent event) {
        int cp = key == KeyEvent.KEYCODE_DEL ? 8 : key == KeyEvent.KEYCODE_ENTER ? 10 : event.getUnicodeChar();
        if (cp <= 0) return super.onKeyDown(key, event);
        send('C', cp, 0, 0);
        return true;
    }
}
