// SPDX-License-Identifier: GPL-2.0-only
package org.snajpagent.terminal;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.text.InputType;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.ArrayAdapter;
import android.widget.EditText;
import android.widget.Spinner;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;
import org.json.JSONArray;
import org.json.JSONException;
import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;

/** Private account screen. The CLI owns configuration, credentials and device polling. */
public final class ProvidersActivity extends Activity {
    private static final int INK = 0xffe6edf2, ACCENT = 0xff74dacc, MUTED = 0xffa4b2bf;
    private LinearLayout body;
    private ScrollView scroll;
    private final ArrayList<JSONArray> providers = new ArrayList<>();
    private volatile Process child;
    private volatile boolean cancelled;
    private boolean running, voiceSettings;
    static final String VOICE = "voice-settings";

    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        voiceSettings = getIntent().getBooleanExtra(VOICE, false);
        if (!voiceSettings) getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(0xff101419);
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            root.setOnApplyWindowInsetsListener((v, insets) -> {
                android.graphics.Insets edges = insets.getInsets(WindowInsets.Type.systemBars() |
                    WindowInsets.Type.displayCutout() | WindowInsets.Type.ime());
                v.setPadding(edges.left, edges.top, edges.right, edges.bottom);
                return WindowInsets.CONSUMED;
            });
        }
        LinearLayout header = new LinearLayout(this);
        header.setBackgroundColor(0xff192028);
        header.setGravity(Gravity.CENTER_VERTICAL);
        TextView title = label(voiceSettings ? "Voice settings" : "Providers", 18, INK);
        header.addView(title, new LinearLayout.LayoutParams(0, -2, 1));
        TextView done = label("Done", 15, ACCENT);
        done.setMinHeight(dp(52));
        done.setOnClickListener(v -> { cancel(); finish(); });
        header.addView(done);
        root.addView(header, -1, -2);
        scroll = new ScrollView(this);
        body = new LinearLayout(this);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(0, dp(8), 0, dp(16));
        scroll.addView(body);
        root.addView(scroll, -1, -1);
        setContentView(root);
        request(null, "status");
    }

    private TextView label(String name, int size, int color) {
        TextView v = new TextView(this);
        v.setText(name);
        v.setTextColor(color);
        v.setTextSize(size);
        v.setGravity(Gravity.CENTER_VERTICAL);
        v.setPadding(dp(20), dp(8), dp(20), dp(8));
        return v;
    }

    private void row(String name, String detail, int color, Runnable tap) {
        LinearLayout item = new LinearLayout(this);
        item.setOrientation(LinearLayout.VERTICAL);
        item.setBackgroundResource(android.R.drawable.list_selector_background);
        TextView title = label(name, 16, color);
        title.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        if (detail.isEmpty()) title.setMinHeight(dp(52));
        item.addView(title);
        if (!detail.isEmpty()) {
            TextView subtitle = label(detail, 14, MUTED);
            subtitle.setPadding(dp(20), 0, dp(20), dp(12));
            item.addView(subtitle);
        }
        item.setOnClickListener(v -> tap.run());
        body.addView(item, -1, -2);
    }

    private void page(String title) {
        getSystemService(InputMethodManager.class).hideSoftInputFromWindow(body.getWindowToken(), 0);
        body.removeAllViews();
        scroll.scrollTo(0, 0);
        body.addView(label(title, 14, MUTED));
    }

    private void list() {
        page(providers.isEmpty() ? "Log in" : "Configured");
        for (JSONArray p : providers) {
            String state = p.optString(3);
            String model = p.optString(4);
            String detail = (model.isEmpty() ? "" : "Default · " + model + "   /   ") + state;
            row(p.optString(0), detail, INK, () -> manage(p));
        }
        if (!providers.isEmpty()) body.addView(label("Add provider", 14, MUTED));
        preset("codex", "ChatGPT · device login", "chatgpt", "https://chatgpt.com/backend-api/codex");
        preset("openai", "OpenAI · API key", "api_key", "https://api.openai.com");
        preset("openrouter", "OpenRouter · API key", "api_key", "https://openrouter.ai/api/v1");
        preset("meta", "Meta · device login", "meta", "https://api.meta.ai/v1");
        row("Custom", "Responses API", INK, () -> form("", "api_key", ""));
    }

    private void preset(String name, String title, String type, String url) {
        for (JSONArray p : providers) if (name.equals(p.optString(0))) return;
        row(name, title, ACCENT, () -> form(name, type, url));
    }

    private void manage(JSONArray p) {
        String name = p.optString(0), state = p.optString(3), url = p.optString(2);
        page(name);
        if (!url.isEmpty()) body.addView(label(url, 14, INK));
        boolean missing = "not logged in".equals(state);
        if ("invalid login".equals(state)) {
            body.addView(label("Check this provider in config.ini", 14, MUTED));
            back();
            return;
        }
        if (!missing) row("Default model", p.optString(4), ACCENT, () -> {
            page(name + "  /  Default model");
            EditText model = field("Model ID", false);
            model.setText(p.optString(4));
            row("Save", "", ACCENT, () -> {
                String value = model.getText().toString().trim();
                if (value.isEmpty()) model.setError("Enter a model ID");
                else request(null, "default", name, value);
            });
            back();
        });
        if ("config.ini".equals(state)) body.addView(label("Key from config.ini", 14, MUTED));
        else if (missing && !url.isEmpty())
            row("Log in", "", ACCENT, () -> form(name, p.optString(1), url));
        else if (!missing) row("Log out", "", 0xffff9a97, () ->
            new AlertDialog.Builder(this).setTitle("Log out of " + name + "?")
                .setMessage("Remove this device’s stored login. Open sessions may still have access.")
                .setNegativeButton("Cancel", null).setPositiveButton("Log out",
                    (d, w) -> request(null, "logout", name)).show());
        back();
    }

    private void audio(JSONArray settings) {
        if (settings.optBoolean(3)) { page("Manage resident voice in config.ini"); return; }
        page("Provider");
        ArrayList<String> choices = new ArrayList<>();
        choices.add("Session provider");
        for (JSONArray p : providers) choices.add(p.optString(0));
        Spinner provider = new Spinner(this);
        provider.setContentDescription("Voice provider");
        provider.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item,
            choices));
        provider.setSelection(Math.max(0, choices.indexOf(settings.optString(0))));
        body.addView(provider, -1, dp(52));
        body.addView(label("Realtime model", 14, MUTED));
        EditText model = field("Provider default", false);
        model.setContentDescription("Realtime model ID");
        model.setText(settings.optString(1));
        body.addView(label("Voice", 14, MUTED));
        EditText voice = field("Provider default", false);
        voice.setContentDescription("Voice name");
        voice.setText(settings.optString(2));
        row("Save", "", ACCENT, () -> {
            int selected = provider.getSelectedItemPosition();
            request(null, "audio", selected > 0 ? choices.get(selected) : "",
                model.getText().toString().trim(), voice.getText().toString().trim());
        });
    }

    private EditText field(String hint, boolean secret) {
        EditText field = new EditText(this);
        field.setSingleLine(true);
        field.setHint(hint);
        field.setContentDescription(hint);
        field.setMinHeight(dp(54));
        field.setTextSize(16);
        field.setSaveEnabled(false);
        field.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);
        field.setImeOptions(EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING |
            EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_ACTION_DONE);
        field.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS |
            (secret ? InputType.TYPE_TEXT_VARIATION_PASSWORD : InputType.TYPE_TEXT_VARIATION_URI));
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
        params.setMargins(dp(17), dp(2), dp(17), dp(6));
        body.addView(field, params);
        return field;
    }

    private void back() { row("Back to providers", "", MUTED, this::list); }

    private void form(String name, String type, String endpoint) {
        page("Log in   /   " + (name.isEmpty() ? "Custom" : name));
        EditText custom = name.isEmpty() ? field("Provider name", false) : null;
        EditText url = name.isEmpty() ? field("Base URL", false) : null;
        if (!name.isEmpty()) body.addView(label(endpoint, 14, INK));
        boolean first = !new File(getFilesDir(), ".snajpagent/config.ini").isFile();
        EditText model = first ? field("Model ID", false) : null;
        boolean device = type.equals("chatgpt") || type.equals("meta");
        EditText key = device ? null : field(type.equals("api_key") ? "API key" : "Access token", true);
        row(device ? "Get device code" : "Log in", "", ACCENT, () -> {
            String provider = custom == null ? name : custom.getText().toString().trim();
            String base = url == null ? endpoint : url.getText().toString().trim();
            if (custom != null) {
                if (!provider.matches("[A-Za-z0-9._-]{1,63}")) {
                    custom.setError("Use letters, numbers, dots, _ or -"); return;
                }
                for (JSONArray p : providers) if (provider.equals(p.optString(0))) {
                    custom.setError("Provider already configured"); return;
                }
            }
            if (!safeUrl(base)) {
                if (url != null) url.setError("Use HTTPS or local loopback");
                else toast("Check the provider URL in config.ini");
                return;
            }
            String id = model == null ? "" : model.getText().toString().trim();
            if (model != null && id.isEmpty()) { model.setError("Enter a model ID"); return; }
            if (key != null && key.length() == 0) { key.setError("Required"); return; }
            byte[] secret = null;
            if (key != null) {
                java.nio.ByteBuffer bytes = StandardCharsets.UTF_8.encode(
                    java.nio.CharBuffer.wrap(key.getText()));
                secret = new byte[bytes.remaining()];
                bytes.get(secret);
                if (bytes.hasArray()) Arrays.fill(bytes.array(), (byte)0);
                key.getText().clear();
            }
            request(secret, "login", provider, type, base, id);
        });
        if ("chatgpt".equals(type)) row("Use access token", "", MUTED,
            () -> form(name, "codex_token", endpoint));
        if ("codex_token".equals(type)) row("Use device login", "", MUTED,
            () -> form(name, "chatgpt", endpoint));
        back();
    }

    private boolean safeUrl(String base) {
        try {
            java.net.URI uri = new java.net.URI(base);
            String host = uri.getHost();
            return host != null && uri.getUserInfo() == null && uri.getQuery() == null &&
                uri.getFragment() == null && ("https".equals(uri.getScheme()) ||
                ("http".equals(uri.getScheme()) && (host.equals("127.0.0.1") ||
                host.equals("localhost") || host.equals("[::1]"))));
        } catch (java.net.URISyntaxException e) { return false; }
    }

    private void code(JSONArray reply) {
        if (cancelled || isFinishing() || isDestroyed()) return;
        Uri url = Uri.parse(reply.optString(0));
        if (!"https".equals(url.getScheme()) || url.getHost() == null || url.getUserInfo() != null) {
            cancel(); toast("Check the sign-in page"); return;
        }
        page(reply.optBoolean(2) ? "Confirm this code" : "Enter this code");
        TextView value = label(reply.optString(1), 28, INK);
        value.setTypeface(Typeface.MONOSPACE);
        value.setTextIsSelectable(true);
        body.addView(value);
        row("Open browser", url.getHost(), ACCENT, () -> {
            try { startActivity(new Intent(Intent.ACTION_VIEW, url)); }
            catch (ActivityNotFoundException e) { toast("No browser available"); }
        });
        row("Cancel", "", MUTED, this::cancel);
    }

    private void toast(String message) { Toast.makeText(this, message, Toast.LENGTH_LONG).show(); }

    private void cancel() {
        cancelled = true;
        cancelChild();
    }

    @Override protected void onDestroy() { cancel(); super.onDestroy(); }

    private void request(byte[] secret, String... args) {
        if (running) return;
        running = true;
        cancelled = false;
        boolean status = "status".equals(args[0]);
        boolean audio = "audio".equals(args[0]);
        boolean loading = status || (audio && args.length == 1);
        page(loading ? "Loading…" : "Working…");
        if ("login".equals(args[0])) row("Cancel", "", MUTED, this::cancel);
        new Thread(() -> {
            int result = -1;
            ArrayList<JSONArray> rows = new ArrayList<>();
            try {
                ProcessBuilder builder = TerminalService.command(this);
                builder.command().add("--internal-providers");
                builder.command().addAll(Arrays.asList(args));
                builder.redirectError(new File("/dev/null"));
                Process p = builder.start();
                child = p;
                if (cancelled) p.destroy();
                try (OutputStream out = p.getOutputStream()) {
                    if (secret != null && !cancelled) out.write(secret);
                } finally {
                    if (secret != null) Arrays.fill(secret, (byte)0);
                }
                try (BufferedReader in = new BufferedReader(new InputStreamReader(
                        p.getInputStream(), StandardCharsets.UTF_8))) {
                    String line;
                    while ((line = in.readLine()) != null) {
                        JSONArray record = new JSONArray(line);
                        if (loading) rows.add(record);
                        else runOnUiThread(() -> code(record));
                    }
                }
                result = p.waitFor();
            } catch (android.system.ErrnoException | IOException | InterruptedException |
                     JSONException | RuntimeException e) {
                cancelChild();
            } finally {
                child = null;
                if (secret != null) Arrays.fill(secret, (byte)0);
            }
            boolean ok = result == 0;
            runOnUiThread(() -> {
                running = false;
                if (isDestroyed() || isFinishing()) return;
                if (loading && !ok) {
                    page("Cannot read settings. Check config.ini.");
                } else if (status) {
                    providers.clear();
                    providers.addAll(rows);
                    if (voiceSettings) request(null, "audio");
                    else list();
                } else if (audio) {
                    if (loading && !rows.isEmpty()) audio(rows.get(0));
                    else if (ok) { setResult(RESULT_OK); finish(); }
                    else { toast("Check voice settings"); request(null, "audio"); }
                } else {
                    if (!ok && !cancelled) toast("Could not " + (args[0].equals("login") ?
                        "log in. Check provider and model." : "save provider settings."));
                    request(null, "status");
                }
            });
        }, "provider-command").start();
    }

    private void cancelChild() {
        Process p = child;
        if (p != null) p.destroy();
    }
}
