package org.gribble.renderercheck;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Color;
import android.text.Editable;
import android.text.TextWatcher;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ArrayAdapter;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;
import java.util.ArrayList;
import android.widget.SeekBar;
import android.widget.ScrollView;
import java.io.DataInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import org.json.JSONArray;
import org.json.JSONException;

final class ViewportDialogs {
    interface Reply { void send(int op, int token, int value); }
    private final Activity host;
    private final Reply reply;
    private AlertDialog select, color, question;

    ViewportDialogs(Activity host, Reply reply) {
        this.host = host;
        this.reply = reply;
    }

    Runnable read(int op, DataInputStream events, java.util.function.BooleanSupplier visible) throws IOException {
        int size = Integer.reverseBytes(events.readInt());
        if (size < 1 || size > 1024 * 1024) throw new IOException("Invalid dialog payload");
        byte[] bytes = new byte[size];
        events.readFully(bytes);
        try {
            JSONArray data = new JSONArray(new String(bytes, StandardCharsets.UTF_8));
            int token = data.getInt(0);
            if (op == 'J') {
                String message = data.getString(1);
                boolean confirm = data.getBoolean(2);
                return () -> { if (visible.getAsBoolean()) ask(token, message, confirm); else reply.send(op, token, 0); };
            }
            if (op == 'P') {
                int rgb = data.getInt(1);
                return () -> { if (visible.getAsBoolean()) pickColor(token, rgb); else reply.send(op, token, -1); };
            }
            JSONArray rows = data.getJSONArray(1);
            String[] labels = new String[rows.length()];
            boolean[] enabled = new boolean[rows.length()];
            int selected = -1;
            for (int i = 0; i < rows.length(); i++) {
                JSONArray row = rows.getJSONArray(i);
                labels[i] = row.getString(0);
                enabled[i] = row.getBoolean(1);
                if (row.getBoolean(2)) selected = i;
            }
            int checked = selected;
            return () -> { if (visible.getAsBoolean()) choose(token, labels, enabled, checked); else reply.send(op, token, -1); };
        } catch (JSONException e) {
            throw new IOException("Invalid dialog data", e);
        }
    }

    void closeSelect() {
        if (select != null) select.dismiss();
        select = null;
    }

    void cancel() {
        if (select != null) select.cancel();
        if (question != null) question.cancel();
        if (color != null) color.cancel();
        close();
    }

    void close() {
        closeSelect();
        if (color != null) color.dismiss();
        color = null;
        if (question != null) question.dismiss();
        question = null;
    }

    private void ask(int token, String message, boolean confirm) {
        if (confirm && host instanceof RenderActivity) {
            Boolean answer = ((RenderActivity)host).editorQuery(message);
            if (answer != null) {
                reply.send('J', token, answer ? 1 : 0);
                return;
            }
        }
        if (question != null) question.dismiss();
        AlertDialog.Builder builder = new AlertDialog.Builder(host)
            .setMessage(message)
            .setPositiveButton(android.R.string.ok, (dialog, which) -> reply.send('J', token, 1))
            .setOnCancelListener(dialog -> reply.send('J', token, 0));
        if (confirm) builder.setNegativeButton(android.R.string.cancel,
            (dialog, which) -> reply.send('J', token, 0));
        question = builder.show();
    }

    private void choose(int token, String[] labels, boolean[] enabled, int selected) {
        closeSelect();
        // Keep original indices even if several entries have the same label.
        ArrayList<Integer> indices = new ArrayList<>();
        for (int i = 0; i < labels.length; i++) indices.add(i);
        ArrayAdapter<Integer> choices = new ArrayAdapter<Integer>(host, android.R.layout.select_dialog_singlechoice, indices) {
            @Override public boolean areAllItemsEnabled() { return false; }
            @Override public boolean isEnabled(int i) { return enabled[getItem(i)]; }
            @Override public View getView(int i, View view, ViewGroup parent) {
                TextView row = (TextView) super.getView(i, view, parent);
                row.setText(labels[getItem(i)]);
                row.setEnabled(isEnabled(i));
                return row;
            }
        };
        AlertDialog.Builder dialog = new AlertDialog.Builder(host)
            .setSingleChoiceItems(choices, selected, (d, index) -> {
                reply.send('S', token, choices.getItem(index));
                d.dismiss();
            })
            .setOnCancelListener(d -> reply.send('S', token, -1));
        if (labels.length > 24) {
            EditText search = new EditText(host);
            search.setHint("Find an option");
            search.setSingleLine();
            int pad = Math.round(20 * host.getResources().getDisplayMetrics().density);
            search.setPadding(pad, pad, pad, pad);
            dialog.setCustomTitle(search);
            search.addTextChangedListener(new TextWatcher() {
                public void beforeTextChanged(CharSequence text, int start, int count, int after) {}
                public void onTextChanged(CharSequence text, int start, int before, int count) {}
                public void afterTextChanged(Editable text) {
                    if (select == null) return;
                    String query = text.toString().trim().toLowerCase(Locale.ROOT);
                    indices.clear();
                    for (int i = 0; i < labels.length; i++)
                        if (labels[i].toLowerCase(Locale.ROOT).contains(query)) indices.add(i);
                    choices.notifyDataSetChanged();
                    ListView list = select.getListView();
                    list.clearChoices();
                    int current = indices.indexOf(selected);
                    if (current >= 0) list.setItemChecked(current, true);
                    list.setSelection(0);
                }
            });
        }
        select = dialog.show();
        if (labels.length > 24)
            select.getWindow().clearFlags(android.view.WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM);
    }

    private static String hex(int rgb) {
        return String.format(Locale.ROOT, "#%06X", rgb & 0xffffff);
    }

    private void pickColor(int token, int rgb) {
        if (color != null) color.dismiss();
        LinearLayout layout = new LinearLayout(host);
        layout.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(16 * host.getResources().getDisplayMetrics().density);
        layout.setPadding(pad, pad, pad, pad);
        View sample = new View(host);
        layout.addView(sample, -1, pad * 3);
        EditText field = new EditText(host);
        field.setHint("#RRGGBB");
        field.setSingleLine();
        layout.addView(field);
        String[] names = {"Red", "Green", "Blue"};
        SeekBar[] bars = new SeekBar[3];
        for (int i = 0; i < 3; i++) {
            SeekBar bar = bars[i] = new SeekBar(host);
            bar.setContentDescription(names[i]);
            bar.setMax(255);
            bar.setProgressTintList(android.content.res.ColorStateList.valueOf(0xff000000 | (255 << (16 - 8 * i))));
            layout.addView(bar, -1, pad * 3);
            bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                public void onStartTrackingTouch(SeekBar ignored) {}
                public void onStopTrackingTouch(SeekBar ignored) {}
                public void onProgressChanged(SeekBar ignored, int value, boolean user) {
                    if (user) field.setText(hex(bars[0].getProgress() << 16 | bars[1].getProgress() << 8 | bars[2].getProgress()));
                }
            });
        }
        ScrollView scroller = new ScrollView(host);
        scroller.addView(layout);
        color = new AlertDialog.Builder(host).setTitle("Choose color").setView(scroller)
            .setNegativeButton(android.R.string.cancel, (dialog, which) -> reply.send('P', token, -1))
            .setOnCancelListener(dialog -> reply.send('P', token, -1))
            .setPositiveButton(android.R.string.ok, (dialog, which) ->
                reply.send('P', token, Color.parseColor(field.getText().toString()) & 0xffffff))
            .show();
        field.addTextChangedListener(new TextWatcher() {
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            public void onTextChanged(CharSequence s, int start, int before, int count) {}
            public void afterTextChanged(Editable text) {
                String value = text.toString();
                boolean valid = value.matches("#[0-9a-fA-F]{6}");
                color.getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(valid);
                if (!valid) return;
                int result = Color.parseColor(value);
                sample.setBackgroundColor(result);
                for (int i = 0; i < 3; i++) bars[i].setProgress((result >> (16 - 8 * i)) & 255);
            }
        });
        field.setText(hex(rgb));
    }
}
