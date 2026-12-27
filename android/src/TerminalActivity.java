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
import android.widget.HorizontalScrollView;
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
import java.util.Arrays;

public final class TerminalActivity extends Activity implements ServiceConnection {
    private static final int NOTICE = 1, AUDIO = 2, CONFIG = 3, IMPORT = 4, EXPORT = 5;
    private static final int ACCENT = 0xff74dacc, MUTED = 0xffb3bec9, PANEL = 0xff192028;
    private TerminalService service;
    private TerminalView terminal;
    private LinearLayout tabs;
    private HorizontalScrollView strip;
    private TextView ctrl, message, setup;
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
        item.setMinWidth(dp(46));
        item.setMaxWidth(dp(200));
        item.setSingleLine(true);
        item.setEllipsize(TextUtils.TruncateAt.END);
        item.setPadding(dp(10), 0, dp(10), 0);
        item.setGravity(Gravity.CENTER);
        item.setOnClickListener(v -> action.run());
        item.setBackgroundResource(android.R.drawable.list_selector_background);
        parent.addView(item, -2, dp(46));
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
                return WindowInsets.CONSUMED;
            });
        }
        LinearLayout header = row();
        tabs = row();
        strip = new HorizontalScrollView(this);
        strip.setHorizontalScrollBarEnabled(false);
        strip.addView(tabs);
        header.addView(strip, new LinearLayout.LayoutParams(0, -2, 1));
        TextView plus = button(header, "+", () -> send("tab"));
        plus.setContentDescription("New tab");
        plus.setTextSize(24);
        plus.setTextColor(ACCENT);
        TextView menu = button(header, "⋮", () -> {});
        menu.setContentDescription("Workspace menu");
        menu.setTextSize(24);
        menu.setOnClickListener(this::menu);
        root.addView(header, -1, -2);
        setup = new TextView(this);
        setup.setBackgroundColor(0xff223638);
        setup.setTextColor(ACCENT);
        setup.setPadding(dp(12), dp(10), dp(12), dp(10));
        setup.setText("Set up a provider: import config.ini…");
        setup.setOnClickListener(v -> configure());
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
            key.setLayoutParams(new LinearLayout.LayoutParams(-2, dp(46), 1));
        }
        HorizontalScrollView bar = new HorizontalScrollView(this);
        bar.setBackgroundColor(PANEL);
        bar.setFillViewport(true);
        bar.addView(keys);
        root.addView(bar, -1, -2);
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
        setup.setVisibility(new File(getFilesDir(), ".snajpagent/config.ini").isFile()
            ? View.GONE : View.VISIBLE);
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

    private void draw() {
        Screen screen = service.screen();
        message.setVisibility(screen == null ? View.VISIBLE : View.GONE);
        terminal.show(screen);
        if (screen == null) {
            message.setText(service.status() + (service.running() ? "" : "\n\nTap to reopen."));
            tabs.removeAllViews();
            previous = null;
            return;
        }
        if (previous != null && previous.active == screen.active &&
            Arrays.equals(previous.ids, screen.ids) && Arrays.equals(previous.titles, screen.titles))
            return;
        previous = screen;
        tabs.removeAllViews();
        for (int i = 0; i < screen.ids.length; ++i) {
            long id = screen.ids[i];
            String title = id + "  " + screen.titles[i];
            TextView tab = button(tabs, title, () -> send("focus", id));
            if (i == screen.active) {
                tab.setSelected(true);
                tab.setTextColor(ACCENT);
                tab.setBackgroundColor(0xff223638);
                strip.post(() -> strip.smoothScrollTo(tab.getRight() - strip.getWidth(), 0));
            }
        }
    }

    private void menu(View anchor) {
        PopupMenu options = new PopupMenu(this, anchor);
        boolean live = service != null && service.running();
        String[] labels = {"New session", "Close tab", "Workspace help", "Paste", "Microphone…",
            "Import file…", "Export file…", "Import config.ini…", live ? "Save & stop…" : "Start terminal"};
        for (int i = 0; i < labels.length; ++i)
            options.getMenu().add(0, i, i, labels[i]).setEnabled(live || i >= 5);
        options.setOnMenuItemClickListener(item -> {
            switch (item.getItemId()) {
            case 0: send("new"); break;
            case 1: send("close"); break;
            case 2: send("help"); break;
            case 3: terminal.paste(); break;
            case 4: microphone(); break;
            case 5: pick(IMPORT); break;
            case 6: chooseExport(); break;
            case 7: configure(); break;
            case 8:
                if (!live) start();
                else new AlertDialog.Builder(this).setTitle("Save & stop?")
                    .setMessage("Interrupt work and stop the agents in this workspace. " +
                        "To keep working in the background, just press Home.")
                    .setNegativeButton("Cancel", null).setPositiveButton("Stop", (d, w) -> send("stop"))
                    .show();
                break;
            }
            return true;
        });
        options.show();
    }

    private void microphone() {
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED)
            requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, AUDIO);
        else microphoneReady();
    }

    private void microphoneReady() {
        boolean ready = service != null && service.enableMicrophone();
        Toast.makeText(this, ready ? "Use /voice on in a session. /voice off stops capture." :
            "Microphone unavailable. Check the app’s permissions.", Toast.LENGTH_LONG).show();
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
        if (result != RESULT_OK || data == null || data.getData() == null) return;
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
