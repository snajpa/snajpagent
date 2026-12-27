// SPDX-License-Identifier: GPL-2.0-only
package org.snajpagent.terminal;

import android.Manifest;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.os.Binder;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.system.ErrnoException;
import android.system.Os;
import org.json.JSONArray;
import org.json.JSONException;
import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;

/** Activity lifetimes never own the terminal, its input queue or its delta base. */
public final class TerminalService extends Service {
    private static final String CHANNEL = "workspace";
    private static final String STOP = "stop", OFF = "voice-off";
    private boolean microphone;
    private int shown;
    private String voiceSession = "";
    private final Handler main = new Handler(Looper.getMainLooper());
    private final ExecutorService input = Executors.newSingleThreadExecutor();
    private final AtomicBoolean posted = new AtomicBoolean();
    private volatile Process process;
    private volatile Screen screen;
    private boolean running, destroyed;
    private String status = "Terminal stopped";
    private Runnable listener;

    final class Connection extends Binder {
        TerminalService service() { return TerminalService.this; }
    }

    @Override public IBinder onBind(Intent intent) { return new Connection(); }
    @Override public void onRebind(Intent intent) { refresh(); }
    @Override public boolean onUnbind(Intent intent) { listener = null; return true; }
    void listen(Runnable callback) { listener = callback; refresh(); }
    Screen screen() { return screen; }
    String status() { return status; }
    boolean running() { return running; }

    private void refresh() {
        Screen now = screen;
        int voice = now == null || now.owner < 0 ? 0 : now.voice[now.owner];
        String session = voice == 0 ? "" : now.sessions[now.owner];
        if (running && !destroyed && (voice != shown || !session.equals(voiceSession))) {
            try {
                foreground(voice != 0 && microphone);
            } catch (SecurityException e) {
                if (voice != 0) send("action", now.sessions[now.owner], "/voice off");
                foreground(false);
            }
        }
        if (listener != null) listener.run();
    }

    private void foreground(boolean mic) {
        PendingIntent open = PendingIntent.getActivity(this, 0,
            new Intent(this, TerminalActivity.class), PendingIntent.FLAG_IMMUTABLE);
        PendingIntent stop = PendingIntent.getService(this, 1,
            new Intent(this, TerminalService.class).setAction(STOP), PendingIntent.FLAG_IMMUTABLE);
        NotificationManager manager = getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel(CHANNEL,
            "Terminal sessions", NotificationManager.IMPORTANCE_LOW));
        Screen now = screen;
        int voice = now == null || now.owner < 0 ? 0 : now.voice[now.owner];
        Notification.Builder builder = new Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.terminal).setContentTitle("snajpagent")
            .setContentText(voice != 0 ? "Voice · " + now.mic() : "Terminal running")
            .setVisibility(Notification.VISIBILITY_PRIVATE).setOngoing(true)
            .setContentIntent(open).setOnlyAlertOnce(true);
        if (voice != 0) {
            PendingIntent off = PendingIntent.getService(this, 2,
                new Intent(this, TerminalService.class).setAction(OFF).setData(
                    android.net.Uri.fromParts("session", now.sessions[now.owner], null)),
                PendingIntent.FLAG_IMMUTABLE);
            builder.addAction(new Notification.Action.Builder(null, "Voice off", off).build());
        }
        Notification note = builder.addAction(new Notification.Action.Builder(
            null, "Save & stop", stop).build()).build();
        int types = Build.VERSION.SDK_INT >= 34 ? ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE : 0;
        if (mic && Build.VERSION.SDK_INT >= 30) types |= ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE;
        if (running && microphone == mic) manager.notify(1, note);
        else if (Build.VERSION.SDK_INT >= 29) startForeground(1, note, types);
        else startForeground(1, note);
        microphone = mic;
        shown = voice;
        voiceSession = voice == 0 ? "" : now.sessions[now.owner];
    }

    boolean enableMicrophone() {
        if (!running || checkSelfPermission(Manifest.permission.RECORD_AUDIO) !=
                PackageManager.PERMISSION_GRANTED) return false;
        try {
            foreground(true);
            return true;
        } catch (SecurityException e) {
            return false;
        }
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && OFF.equals(intent.getAction())) {
            if (running && intent.getData() != null)
                send("action", intent.getData().getSchemeSpecificPart(), "/voice off");
            else stopSelf();
        } else if (intent != null && STOP.equals(intent.getAction())) {
            if (running) send("stop");
            else stopSelf();
        } else if (!running) {
            foreground(false);
            screen = null;
            status = "Starting terminal…";
            running = true;
            refresh();
            new Thread(this::runTerminal, "terminal-output").start();
        }
        return START_NOT_STICKY;
    }

    static ProcessBuilder command(Context context) throws IOException, ErrnoException {
        File home = context.getFilesDir().getCanonicalFile();
        Os.chmod(home.getPath(), 0700);
        File work = new File(home, "work");
        if ((!work.mkdir() && !work.isDirectory()) || java.nio.file.Files.isSymbolicLink(work.toPath()))
            throw new IOException("work directory");
        Os.chmod(work.getPath(), 0700);
        File executable = new File(context.getApplicationInfo().nativeLibraryDir, "libsnajpagent.so");
        ProcessBuilder builder = new ProcessBuilder(executable.getPath());
        builder.directory(work);
        builder.environment().put("HOME", home.getPath());
        builder.environment().put("TMPDIR", context.getCacheDir().getCanonicalPath());
        builder.environment().put("SHELL", "/system/bin/sh");
        builder.environment().put("TERM", "xterm-256color");
        builder.environment().put("LANG", "C.UTF-8");
        return builder;
    }

    private Process start(String workspace) throws IOException, ErrnoException {
        ProcessBuilder builder = command(this);
        builder.command().add("vm");
        builder.command().add("--internal-app");
        if (!workspace.isEmpty()) {
            builder.command().add("--resume");
            builder.command().add(workspace);
        }
        return builder.start();
    }

    private void runTerminal() {
        SharedPreferences prefs = getSharedPreferences(CHANNEL, MODE_PRIVATE);
        String resume = prefs.getString("id", "");
        String result = "Terminal stopped";
        try {
            for (;;) {
                Process child = start(resume);
                process = child;
                // Diagnostics may contain private paths. Never publish them to logcat.
                StringBuilder error = new StringBuilder();
                Thread diagnostics = new Thread(() -> {
                    try (InputStream stream = child.getErrorStream()) {
                        byte[] bytes = new byte[1024];
                        int n;
                        while ((n = stream.read(bytes)) > 0) {
                            if (error.length() < 1024) error.append(new String(bytes, 0, n,
                                StandardCharsets.UTF_8));
                        }
                    } catch (IOException ignored) { }
                }, "terminal-diagnostics");
                diagnostics.start();
                try (BufferedReader reader = new BufferedReader(new InputStreamReader(
                        child.getInputStream(), StandardCharsets.UTF_8))) {
                    String line;
                    while ((line = reader.readLine()) != null) {
                        Screen next = new Screen(line, screen);
                        if (!next.workspace.isEmpty() && !next.workspace.equals(resume)) {
                            resume = next.workspace;
                            prefs.edit().putString("id", resume).apply();
                        }
                        screen = next;
                        if (!posted.getAndSet(true)) main.post(() -> {
                            posted.set(false);
                            refresh();
                        });
                    }
                }
                int exit = child.waitFor();
                process = null;
                diagnostics.join();
                if (exit == 0) break;
                if (screen == null && !resume.isEmpty()) {
                    resume = "";
                    continue;
                }
                result = "Terminal exited (" + exit + "). " + error.toString().trim();
                break;
            }
        } catch (IOException | ErrnoException | InterruptedException | JSONException e) {
            result = "Cannot run terminal: " + e.getMessage();
            Process child = process;
            if (child != null) child.destroy();
        } finally {
            process = null;
            String message = result;
            main.post(() -> {
                if (destroyed) return;
                running = false;
                screen = null;
                status = message;
                stopForeground(STOP_FOREGROUND_REMOVE);
                stopSelf();
                refresh();
            });
        }
    }

    void send(Object... args) {
        if (!running || destroyed) return;
        JSONArray record = new JSONArray();
        for (Object arg : args) record.put(arg);
        byte[] bytes = (record.toString() + "\n").getBytes(StandardCharsets.UTF_8);
        Process target = process;
        input.execute(() -> {
            if (target == null || target != process) return;
            try {
                OutputStream stream = target.getOutputStream();
                stream.write(bytes);
                stream.flush();
            } catch (IOException e) {
                // The reader reports the actual exit and removes the notification.
                target.destroy();
            }
        });
    }

    @Override public void onDestroy() {
        destroyed = true;
        listener = null;
        input.shutdown();
        Process child = process;
        if (child != null) child.destroy();
        super.onDestroy();
    }
}
