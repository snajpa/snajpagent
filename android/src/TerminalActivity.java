// SPDX-License-Identifier: GPL-2.0-only
package org.snajpagent.terminal;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ComponentName;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageManager;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.os.IBinder;
import android.provider.OpenableColumns;
import android.system.Os;
import android.system.OsConstants;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.widget.ArrayAdapter;
import android.widget.EditText;
import android.widget.HorizontalScrollView;
import android.widget.ListView;
import android.widget.SearchView;
import android.widget.LinearLayout;
import android.widget.PopupMenu;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;

public final class TerminalActivity extends Activity implements ServiceConnection {
    private static final int NOTICE = 1, AUDIO = 2, CONFIG = 3, IMPORT = 4, EXPORT = 5;
    private static final int VOICE = 6;
    private static final int ACCENT = 0xff74dacc, MUTED = 0xffb3bec9, PANEL = 0xff192028;
    private TerminalService service;
    private TerminalView terminal;
    private LinearLayout tabs;
    private HorizontalScrollView strip;
    private TextView ctrl, message, setup, sessions, plus, mic, shortcut, mute, off, keyboard;
    private LinearLayout dock;
    private HorizontalScrollView bar;
    private String pendingVoice;
    private boolean typing;
    private String exportName;
    private Screen previous;
    private boolean bound, visible;

    int dp(int size) { return Math.round(size * getResources().getDisplayMetrics().density); }

    private LinearLayout row() {
        LinearLayout row = new LinearLayout(this);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setBackgroundColor(PANEL);
        return row;
    }

    private TextView button(LinearLayout parent, String label, Runnable action) {
        TextView item = new TextView(this);
        item.setText(label);
        item.setTextSize(14);
        item.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        item.setTextColor(MUTED);
        item.setMinWidth(dp(48));
        item.setMaxWidth(dp(200));
        item.setSingleLine(true);
        item.setEllipsize(TextUtils.TruncateAt.END);
        item.setPadding(dp(10), 0, dp(10), 0);
        item.setGravity(Gravity.CENTER);
        item.setOnClickListener(v -> action.run());
        item.setBackgroundResource(android.R.drawable.list_selector_background);
        parent.addView(item, -2, dp(48));
        return item;
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            root.setOnApplyWindowInsetsListener((v, insets) -> {
                android.graphics.Insets edges = insets.getInsets(WindowInsets.Type.systemBars() |
                    WindowInsets.Type.displayCutout() | WindowInsets.Type.ime());
                v.setPadding(edges.left, edges.top, edges.right, edges.bottom);
                typing = insets.isVisible(WindowInsets.Type.ime());
                controls(previous);
                return WindowInsets.CONSUMED;
            });
        } else {
            root.getViewTreeObserver().addOnGlobalLayoutListener(() -> {
                android.graphics.Rect visible = new android.graphics.Rect();
                root.getWindowVisibleDisplayFrame(visible);
                boolean ime = root.getRootView().getHeight() - visible.bottom > dp(100);
                if (typing != ime) { typing = ime; controls(previous); }
            });
        }
        LinearLayout header = row();
        sessions = button(header, "", this::switcher);
        sessions.setCompoundDrawablesWithIntrinsicBounds(R.drawable.sessions, 0, 0, 0);
        sessions.setContentDescription("Switch session");
        tabs = row();
        strip = new HorizontalScrollView(this);
        strip.setHorizontalScrollBarEnabled(false);
        strip.addView(tabs);
        header.addView(strip, new LinearLayout.LayoutParams(0, -2, 1));
        plus = button(header, "+", this::createSession);
        plus.setContentDescription("New session");
        plus.setTextSize(24);
        plus.setTextColor(ACCENT);
        shortcut = button(header, "", this::voice);
        shortcut.setContentDescription("Voice on");
        shortcut.setCompoundDrawablesWithIntrinsicBounds(R.drawable.mic, 0, 0, 0);
        shortcut.getCompoundDrawables()[0].mutate().setTint(ACCENT);
        TextView menu = button(header, "⋮", () -> {});
        menu.setContentDescription("Workspace menu");
        menu.setTextSize(24);
        menu.setOnClickListener(this::menu);
        root.addView(header, -1, -2);
        setup = new TextView(this);
        setup.setBackgroundColor(0xff223638);
        setup.setTextColor(ACCENT);
        setup.setPadding(dp(12), dp(10), dp(12), dp(10));
        setup.setText("Set up a provider   ›");
        setup.setMinHeight(dp(48));
        setup.setGravity(Gravity.CENTER);
        setup.setOnClickListener(v -> providers());
        root.addView(setup, -1, -2);
        if (state != null) exportName = state.getString("export");
        message = new TextView(this);
        message.setText("Starting terminal…");
        message.setTextColor(MUTED);
        message.setPadding(dp(20), dp(24), dp(20), dp(24));
        message.setOnClickListener(v -> start());
        root.addView(message, -1, -2);
        terminal = new TerminalView(this);
        root.addView(terminal, new LinearLayout.LayoutParams(-1, 0, 1));
        dock = row();
        mic = button(dock, "Voice", this::voice);
        mic.setLayoutParams(new LinearLayout.LayoutParams(0, dp(48), 1));
        mic.setGravity(Gravity.CENTER_VERTICAL);
        mic.setCompoundDrawablesWithIntrinsicBounds(R.drawable.mic, 0, 0, 0);
        mic.setCompoundDrawablePadding(dp(9));
        mic.setPadding(dp(16), 0, dp(6), 0);
        mute = button(dock, "Mute", () -> {
            Screen s = previous;
            if (s != null && s.owner >= 0)
                action(s.owner, s.voice[s.owner] == 3 ? "/voice unmute" : "/voice mute");
        });
        off = button(dock, "Voice off", () -> {
            if (previous != null && previous.owner >= 0) action(previous.owner, "/voice off");
        });
        off.setTextColor(0xffff9a97);
        keyboard = button(dock, "", () -> terminal.performClick());
        keyboard.setContentDescription("Keyboard");
        keyboard.setCompoundDrawablesWithIntrinsicBounds(R.drawable.keyboard, 0, 0, 0);
        root.addView(dock, -1, -2);
        LinearLayout keys = row();
        button(keys, "Esc", () -> terminal.type("\033"));
        ctrl = button(keys, "Ctrl", () -> ctrl.setTextColor(terminal.toggleControl() ? ACCENT : MUTED));
        button(keys, "Tab", () -> terminal.type("\t"));
        String[] labels = {"←", "↑", "↓", "→", ":", "Enter"};
        String[] sequences = {"\033[D", "\033[A", "\033[B", "\033[C", ":", "\r"};
        for (int i = 0; i < sequences.length; i++) {
            String key = sequences[i];
            button(keys, labels[i], () -> terminal.type(key));
        }
        for (int i = 0; i < keys.getChildCount(); ++i) {
            TextView key = (TextView)keys.getChildAt(i);
            key.setPadding(dp(3), 0, dp(3), 0);
            key.setMinWidth(dp(38));
            key.setLayoutParams(new LinearLayout.LayoutParams(-2, dp(48), 1));
        }
        bar = new HorizontalScrollView(this);
        bar.setBackgroundColor(PANEL);
        bar.setFillViewport(true);
        bar.addView(keys);
        root.addView(bar, -1, -2);
        if (state != null) pendingVoice = state.getString("voice");
        controls(null);
        setContentView(root);
        terminal.requestFocus();
        // Rotation can recreate a stopped Activity. Only an explicit launch starts work.
        if (state == null) start();
        else bind();
        if (Build.VERSION.SDK_INT >= 33 && state == null &&
            !getPreferences(MODE_PRIVATE).getBoolean("asked", false)) {
            getPreferences(MODE_PRIVATE).edit().putBoolean("asked", true).apply();
            requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS}, NOTICE);
        }
    }

    private void bind() {
        if (!bound) bound = bindService(new Intent(this, TerminalService.class), this, BIND_AUTO_CREATE);
    }

    private void start() {
        startForegroundService(new Intent(this, TerminalService.class));
        bind();
    }

    @Override protected void onStart() {
        super.onStart();
        visible = true;
        setup.setVisibility(configured() ? View.GONE : View.VISIBLE);
        if (service != null) service.listen(this::draw);
    }

    @Override protected void onStop() {
        visible = false;
        if (service != null) service.listen(null);
        super.onStop();
    }

    @Override public void onServiceConnected(ComponentName name, IBinder binder) {
        service = ((TerminalService.Connection)binder).service();
        if (visible) service.listen(this::draw);
    }

    @Override public void onServiceDisconnected(ComponentName name) { service = null; }

    @Override public void onDestroy() {
        if (bound) unbindService(this);
        super.onDestroy();
    }

    void send(Object... args) {
        if (service != null) service.send(args);
    }

    void releaseControl() { ctrl.setTextColor(MUTED); }

    private void controls(Screen s) {
        boolean live = s != null, active = live && s.owner >= 0;
        sessions.setEnabled(live);
        plus.setEnabled(live);
        plus.setAlpha(live ? 1f : .35f);
        shortcut.setVisibility(live && typing && !active && s.attached[s.active]
            ? View.VISIBLE : View.GONE);
        bar.setVisibility(live && typing ? View.VISIBLE : View.GONE);
        dock.setVisibility(active || (live && !typing) ? View.VISIBLE : View.GONE);
        mute.setVisibility(active && s.voice[s.owner] > 1 ? View.VISIBLE : View.GONE);
        off.setVisibility(active ? View.VISIBLE : View.GONE);
        keyboard.setVisibility(active ? View.GONE : View.VISIBLE);
        if (!live) return;
        boolean ready = active || s.attached[s.active];
        mic.setVisibility(ready ? View.VISIBLE : View.INVISIBLE);
        String label = active ? s.mic() + "  ·  " + s.name(s.owner) : "Voice";
        mic.setText(label);
        mic.setContentDescription(active ? label : "Voice on");
        int color = active && s.voice[s.owner] != 2 ? 0xffffce80 : ACCENT;
        mic.setTextColor(color);
        mic.getCompoundDrawables()[0].mutate().setTint(color);
        dock.setBackgroundColor(active ? 0xff173338 : PANEL);
        if (active) mute.setText(s.voice[s.owner] == 3 ? "Unmute" : "Mute");
    }

    private void draw() {
        Screen screen = service.screen();
        message.setVisibility(screen == null ? View.VISIBLE : View.GONE);
        terminal.show(screen);
        if (screen == null) {
            message.setText(service.status() + (service.running() ? "" : "\n\nTap to reopen."));
            tabs.removeAllViews();
            previous = null;
            controls(null);
            return;
        }
        Screen old = previous;
        previous = screen;
        if (old != null && old.active == screen.active && Arrays.equals(old.ids, screen.ids) &&
            Arrays.equals(old.titles, screen.titles) && Arrays.equals(old.busy, screen.busy) &&
            Arrays.equals(old.sessions, screen.sessions) && Arrays.equals(old.voice, screen.voice) &&
            Arrays.equals(old.attached, screen.attached)) return;
        controls(screen);
        boolean focus = old == null || old.ids[old.active] != screen.ids[screen.active] ||
            !old.name(old.active).equals(screen.name(screen.active));
        tabs.removeAllViews();
        for (int i = 0; i < screen.ids.length; ++i) {
            long id = screen.ids[i];
            String title = id + "  " + screen.name(i);
            String badge = screen.owner == i ? "  ◉" : screen.busy[i] ? "  •" : "";
            TextView tab = button(tabs, title + badge, () -> focus(id));
            tab.setContentDescription(title);
            if (i == screen.active) {
                tab.setSelected(true);
                tab.setTextColor(ACCENT);
                tab.setBackgroundColor(0xff223638);
                if (focus) strip.post(() -> {
                    if (tab.getParent() != tabs) return;
                    int left = strip.getScrollX();
                    if (tab.getLeft() < left) strip.scrollTo(tab.getLeft(), 0);
                    else if (tab.getRight() > left + strip.getWidth())
                        strip.scrollTo(tab.getRight() - strip.getWidth(), 0);
                });
            }
        }
    }

    private void focus(long id) {
        Screen s = previous;
        if (s != null && id != s.ids[s.active]) send("focus", id);
    }

    private static final class Entry {
        final long id;
        final String text;
        Entry(Screen s, int i) {
            id = s.ids[i];
            String suffix = s.voice[i] != 0 ? "   ·   " + s.mic() : s.busy[i] ? "   •" : "";
            text = id + "    " + s.name(i) + suffix;
        }
        @Override public String toString() { return text; }
    }

    private void switcher() {
        Screen s = previous;
        if (s == null) return;
        LinkedHashMap<String, Entry> entries = new LinkedHashMap<>();
        for (int i = 0; i < s.ids.length; ++i) {
            String session = s.sessions[i];
            if (!session.isEmpty() && (i == s.active || !entries.containsKey(session)))
                entries.put(session, new Entry(s, i));
        }
        if (entries.isEmpty()) { allSessions(); return; }
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        ListView list = new ListView(this);
        list.setChoiceMode(ListView.CHOICE_MODE_SINGLE);
        ArrayAdapter<Entry> rows = new ArrayAdapter<>(this,
            android.R.layout.simple_list_item_single_choice, new ArrayList<>(entries.values()));
        int at = rows.getPosition(entries.get(s.sessions[s.active]));
        list.setAdapter(rows);
        if (at >= 0) { list.setItemChecked(at, true); list.setSelection(Math.max(0, at - 2)); }
        if (entries.size() > 6) {
            SearchView search = new SearchView(this);
            search.setIconifiedByDefault(false);
            search.setQueryHint("Find session");
            search.setOnQueryTextListener(new SearchView.OnQueryTextListener() {
                public boolean onQueryTextSubmit(String q) { return false; }
                public boolean onQueryTextChange(String q) {
                    list.clearChoices();
                    rows.getFilter().filter(q);
                    return true;
                }
            });
            box.addView(search);
        }
        box.addView(list, new LinearLayout.LayoutParams(-1, -2, 1));
        AlertDialog picker = new AlertDialog.Builder(this).setTitle("Sessions").setView(box)
            .setNeutralButton("All sessions", (d, w) -> allSessions())
            .setPositiveButton("New session", (d, w) -> createSession()).create();
        list.setOnItemClickListener((parent, v, position, row) -> {
            Entry selected = rows.getItem(position);
            picker.dismiss();
            if (selected != null) focus(selected.id);
        });
        picker.show();
    }

    private void allSessions() {
        Screen s = previous;
        if (s == null) return;
        for (int i = 0; i < s.ids.length; ++i) {
            if (s.sessions[i].isEmpty() && "sessions".equals(s.titles[i])) {
                send("focus", s.ids[i]);
                return;
            }
        }
        send("tab");
    }

    private void createSession() {
        if (!configured()) { providers(); return; }
        EditText name = new EditText(this);
        name.setSingleLine(true);
        name.setHint("Name (optional)");
        name.setContentDescription("Session name");
        name.setInputType(android.text.InputType.TYPE_CLASS_TEXT |
            android.text.InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        new AlertDialog.Builder(this).setTitle("New session").setView(name)
            .setNegativeButton("Cancel", null).setPositiveButton("Create", (d, w) -> {
                String value = name.getText().toString().trim();
                if (value.isEmpty()) send("new");
                else send("new", value);
            }).show();
    }

    private void menu(View anchor) {
        PopupMenu options = new PopupMenu(this, anchor);
        boolean live = previous != null;
        if (live) {
            options.getMenu().add("New tab").setOnMenuItemClickListener(i -> {
                send("tab"); return true;
            });
            if (previous.ids.length > 1 && previous.active != previous.owner)
                options.getMenu().add("Close tab").setOnMenuItemClickListener(i -> {
                    send("close"); return true;
                });
            options.getMenu().add("Paste").setOnMenuItemClickListener(i -> {
                terminal.paste(); return true;
            });
        }
        options.getMenu().add("Import file…").setOnMenuItemClickListener(i -> {
            pick(IMPORT); return true;
        });
        options.getMenu().add("Export file…").setOnMenuItemClickListener(i -> {
            chooseExport(); return true;
        });
        options.getMenu().add("Settings").setOnMenuItemClickListener(i -> {
            settings(); return true;
        });
        if (live) options.getMenu().add("Workspace help").setOnMenuItemClickListener(i -> {
            send("help"); return true;
        });
        options.getMenu().add(live ? "Save & stop…" : "Start terminal")
            .setOnMenuItemClickListener(i -> {
                if (!live) start();
                else new AlertDialog.Builder(this).setTitle("Save & stop?")
                    .setMessage("Interrupt work and stop all sessions in this workspace?")
                    .setNegativeButton("Cancel", null)
                    .setPositiveButton("Stop", (d, w) -> send("stop")).show();
                return true;
            });
        options.show();
    }

    private boolean configured() {
        return new File(getFilesDir(), ".snajpagent/config.ini").isFile();
    }

    private void providers() { startActivity(new Intent(this, ProvidersActivity.class)); }

    private void settings() {
        Screen s = previous;
        ArrayList<String> items = new ArrayList<>(Arrays.asList("Providers", "Text size",
            "Import config.ini…"));
        if (configured()) {
            items.add("Voice settings");
            if (s != null && s.attached[s.active] && s.owner != s.active)
                items.add("Reload configuration");
        }
        new AlertDialog.Builder(this).setTitle("Settings")
            .setItems(items.toArray(new String[0]), (dialog, i) -> {
                if (i == 0) providers();
                if (i == 1) {
                    String[] sizes = {"11", "13", "15", "17", "19"};
                    int size = getPreferences(MODE_PRIVATE).getInt("size", 13);
                    new AlertDialog.Builder(this).setTitle("Text size")
                        .setSingleChoiceItems(sizes, (size - 11) / 2, (d, index) -> {
                            int value = Integer.parseInt(sizes[index]);
                            getPreferences(MODE_PRIVATE).edit().putInt("size", value).apply();
                            terminal.textSize(value);
                            d.dismiss();
                        }).show();
                }
                if (i == 2) configure();
                if (i == 3) startActivityForResult(new Intent(this, ProvidersActivity.class)
                    .putExtra(ProvidersActivity.VOICE, true), VOICE);
                if (i == 4) send("action", s.sessions[s.active], "/configure");
            }).show();
    }

    private void action(int index, String command) {
        send("action", previous.sessions[index], command);
    }

    private void voice() {
        Screen s = previous;
        if (s == null) return;
        if (s.owner >= 0) { focus(s.ids[s.owner]); return; }
        if (!s.attached[s.active]) return;
        pendingVoice = s.sessions[s.active];
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED)
            requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, AUDIO);
        else microphoneReady();
    }

    private void microphoneReady() {
        String id = pendingVoice;
        pendingVoice = null;
        if (previous == null || previous.owner >= 0 || !previous.attached[previous.active] ||
            !previous.sessions[previous.active].equals(id)) return;
        if (service != null && visible && service.enableMicrophone()) send("action", id, "/voice on");
        else Toast.makeText(this, "Check microphone permission in Android settings.",
            Toast.LENGTH_LONG).show();
    }

    @Override public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(code, permissions, results);
        if (code == AUDIO) microphoneReady();
    }

    private void configure() {
        new AlertDialog.Builder(this).setTitle("Import config.ini?")
            .setMessage("Replace the private config with a trusted file. It can run commands and " +
                "choose where data goes. Use /configure in open sessions to reload it.")
            .setNegativeButton("Cancel", null).setPositiveButton("Choose", (d, w) -> pick(CONFIG))
            .show();
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putString("export", exportName);
        state.putString("voice", pendingVoice);
    }

    private void chooseExport() {
        File dir = new File(getFilesDir(), "work");
        String[] names = Files.isSymbolicLink(dir.toPath()) ? null : dir.list((parent, name) ->
            Files.isRegularFile(new File(parent, name).toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS));
        if (names == null || names.length == 0) {
            Toast.makeText(this, "Save a file in ~/work first.", Toast.LENGTH_LONG).show();
            return;
        }
        Arrays.sort(names);
        new AlertDialog.Builder(this).setTitle("Export from ~/work").setItems(names, (d, i) -> {
            exportName = names[i];
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT)
                .addCategory(Intent.CATEGORY_OPENABLE).setType("application/octet-stream")
                .putExtra(Intent.EXTRA_TITLE, exportName), EXPORT);
        }).show();
    }

    private void pick(int kind) {
        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
            .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), kind);
    }

    private String importName(Intent data) {
        String prefix = "import-" + System.currentTimeMillis();
        String[] columns = {OpenableColumns.DISPLAY_NAME};
        try (android.database.Cursor c = getContentResolver().query(data.getData(), columns,
                null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) {
                String suffix = c.getString(0).replaceAll("[^A-Za-z0-9._-]", "_");
                return prefix + "-" + suffix.substring(Math.max(0, suffix.length() - 128));
            }
        }
        return prefix;
    }

    private static void copy(InputStream in, OutputStream out, boolean config) throws IOException {
        byte[] buf = new byte[16384];
        int n;
        long length = 0;
        while ((n = in.read(buf)) >= 0) {
            length += n;
            if (config && length > 65536) throw new IOException(); // SNAG_CONFIG_FILE_MAX
            out.write(buf, 0, n);
        }
    }

    @Override protected void onActivityResult(int kind, int result, Intent data) {
        super.onActivityResult(kind, result, data);
        if (result != RESULT_OK) return;
        if (kind == VOICE) {
            Toast.makeText(this, "Saved. Use /configure in open sessions.", Toast.LENGTH_SHORT).show();
            return;
        }
        if (data == null || data.getData() == null) return;
        if (kind != CONFIG && kind != IMPORT && kind != EXPORT) return;
        String selected = exportName;
        if (!"content".equals(data.getData().getScheme())) return;
        new Thread(() -> {
            File tmp = null;
            try {
                File dir = new File(getFilesDir(), kind == CONFIG ? ".snajpagent" : "work");
                if (!dir.mkdir() && !dir.isDirectory()) throw new IOException();
                if (Files.isSymbolicLink(dir.toPath())) throw new IOException();
                Os.chmod(dir.getPath(), 0700);
                if (kind == EXPORT) {
                    if (selected == null || !selected.equals(new File(selected).getName()))
                        throw new IOException();
                    // An agent may still be writing in work. Recheck the opened file, not just its name.
                    int flags = OsConstants.O_RDONLY | OsConstants.O_NOFOLLOW | OsConstants.O_NONBLOCK;
                    java.io.FileDescriptor fd = Os.open(new File(dir, selected).getPath(), flags, 0);
                    try {
                        if (!OsConstants.S_ISREG(Os.fstat(fd).st_mode)) throw new IOException();
                        try (InputStream in = new FileInputStream(fd);
                             OutputStream out = getContentResolver().openOutputStream(data.getData())) {
                            if (out == null) throw new IOException();
                            copy(in, out, false);
                        }
                    } finally {
                        Os.close(fd);
                    }
                    runOnUiThread(() -> Toast.makeText(this, "Exported " + selected, Toast.LENGTH_LONG).show());
                    return;
                }
                tmp = File.createTempFile("import-", ".tmp", getCacheDir());
                try (InputStream in = getContentResolver().openInputStream(data.getData());
                     FileOutputStream out = new FileOutputStream(tmp)) {
                    if (in == null) throw new IOException();
                    copy(in, out, kind == CONFIG);
                    out.getFD().sync();
                }
                String name = kind == CONFIG ? "config.ini" : importName(data);
                File target = new File(dir, name);
                Os.chmod(tmp.getPath(), 0600);
                Files.move(tmp.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE);
                runOnUiThread(() -> {
                    if (kind == CONFIG) setup.setVisibility(View.GONE);
                    Toast.makeText(this, "Imported " + name, Toast.LENGTH_LONG).show();
                });
            } catch (IOException | RuntimeException | android.system.ErrnoException e) {
                String failure = kind == EXPORT ? "Export failed" : "Import failed";
                runOnUiThread(() -> Toast.makeText(this, failure, Toast.LENGTH_LONG).show());
            } finally {
                if (tmp != null) tmp.delete();
            }
        }, "terminal-file").start();
    }
}
