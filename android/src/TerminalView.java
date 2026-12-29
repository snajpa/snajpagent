// SPDX-License-Identifier: GPL-2.0-only
package org.snajpagent.terminal;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.text.InputType;
import android.view.GestureDetector;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import java.util.Arrays;
import org.json.JSONArray;

/** Paint the workspace's actual cell widths, including wide and combining glyphs. */
final class TerminalView extends View {
    private static final int PAPER = 0xff101419, INK = 0xffdae2ea, ACCENT = 0xff74dacc;
    private static final int[] ANSI = {0xff191c22, 0xffff7275, 0xff8ad69c, 0xfff7cb76,
        0xff7baaff, 0xffc693ec, 0xff65cbd2, 0xffd5d9de, 0xff858e99, 0xffff9391,
        0xffa8eeb0, 0xffffe49a, 0xffa7c8ff, 0xffe3b2fb, 0xff9de3eb, 0xffffffff};
    private static final int[] LEVEL = {0, 95, 135, 175, 215, 255};
    private static final String ESC = "\033";
    private final Paint text = new Paint(Paint.ANTI_ALIAS_FLAG), fill = new Paint();
    private final TerminalActivity activity;
    private final GestureDetector gestures;
    private float cell, line, baseline;
    private final float margin;
    private Screen frame;
    private int rows, columns;
    private boolean wide, expanded, ctrl;
    private float scroll;
    private int anchor = -1, end;

    TerminalView(TerminalActivity parent) {
        super(parent);
        activity = parent;
        setFocusableInTouchMode(true);
        setBackgroundColor(PAPER);
        setContentDescription("Workspace terminal");
        margin = parent.dp(7);
        text.setTypeface(Typeface.MONOSPACE);
        textSize(parent.getPreferences(0).getInt("size", 13));
        gestures = new GestureDetector(parent, new GestureDetector.SimpleOnGestureListener() {
            @Override public boolean onDown(MotionEvent e) { scroll = 0; return true; }
            @Override public boolean onSingleTapUp(MotionEvent e) {
                mouse(e, 0, false);
                mouse(e, 0, true);
                return performClick();
            }
            @Override public boolean onScroll(MotionEvent a, MotionEvent b, float dx, float dy) {
                scroll += dy;
                while (Math.abs(scroll) >= line) {
                    mouse(a, scroll > 0 ? 65 : 64, false);
                    scroll -= Math.copySign(line, scroll);
                }
                return true;
            }
            @Override public void onLongPress(MotionEvent e) {
                if (frame == null || !frame.copy) return;
                anchor = end = index(e);
                performHapticFeedback(android.view.HapticFeedbackConstants.LONG_PRESS);
                invalidate();
            }
        });
    }

    void textSize(int size) {
        text.setTextSize(size * getResources().getDisplayMetrics().scaledDensity);
        cell = text.measureText("M");
        line = (float)Math.ceil(text.getFontSpacing() * 1.08f);
        baseline = (line - text.descent() - text.ascent()) / 2;
        geometry(getWidth(), getHeight());
        invalidate();
    }

    void show(Screen next) {
        if (next == frame) return;
        int oldAnchor = anchor;
        if (next == null || !next.copy || frame == null || next.columns != frame.columns ||
            next.lines.length != frame.lines.length || next.ids[next.active] != frame.ids[frame.active])
            anchor = -1;
        if (next != null && frame == null) resize();
        Screen old = frame;
        frame = next;
        if (next == null || old == null || anchor != oldAnchor ||
            next.cursorRow != old.cursorRow || next.cursorColumn != old.cursorColumn ||
            !Arrays.equals(next.lines, old.lines) || !Arrays.deepEquals(next.panes, old.panes))
            invalidate();
    }

    @Override protected void onSizeChanged(int width, int height, int oldWidth, int oldHeight) {
        geometry(width, height);
    }

    void expand(boolean value) {
        expanded = value;
        geometry(getWidth(), getHeight());
    }

    private void geometry(int width, int height) {
        if (width <= 0 || height <= 0) return;
        int cols = Math.max(1, Math.min(1024, (int)((width - 2 * margin) / cell)));
        int count = Math.max(1, Math.min(512, (int)((height - 2 * margin) / line)));
        boolean split = !expanded && width >= activity.dp(600) && count >= 12;
        if (columns == cols && rows == count && wide == split) return;
        columns = cols;
        rows = count;
        wide = split;
        resize();
    }

    private void resize() {
        if (rows > 0) activity.send("resize", rows, columns, wide);
    }

    private static int color(int value, int fallback) {
        if (value == 0) return fallback;
        if (value >= 0x1000000) return 0xff000000 | value;
        int n = value - 1;
        if (n < 16) return ANSI[n];
        if (n >= 232) return 0xff000000 | (8 + 10 * (n - 232)) * 0x010101;
        n -= 16;
        return 0xff000000 | (LEVEL[n / 36] << 16) | (LEVEL[n / 6 % 6] << 8) | LEVEL[n % 6];
    }

    private void rectangle(Canvas canvas, int x, int y, int w, int h, int color) {
        fill.setColor(color);
        canvas.drawRect(x * cell, y * line, (x + w) * cell, (y + h) * line, fill);
    }

    @Override protected void onDraw(Canvas canvas) {
        if (frame == null) return;
        canvas.translate(margin, margin);
        for (int y = 0; y < frame.lines.length; ++y) {
            JSONArray runs = frame.lines[y];
            if (runs == null) continue;
            int x = 0;
            for (int i = 1; i < runs.length(); i += 5) {
                int width = runs.optInt(i), style = runs.optInt(i + 1);
                int fg = color(runs.optInt(i + 2), INK), bg = color(runs.optInt(i + 3), PAPER);
                int back = (style & 8) == 0 ? bg : fg;
                if (back != PAPER) rectangle(canvas, x, y, width, 1, back);
                if ((style & 65536) == 0) {
                    text.setColor((style & 8) == 0 ? fg : bg);
                    text.setAlpha((style & 2) != 0 ? 170 : 255);
                    text.setFakeBoldText((style & 1) != 0);
                    text.setUnderlineText((style & 4) != 0);
                    text.setTextSkewX((style & 256) != 0 ? -.2f : 0f);
                    text.setStrikeThruText((style & 131072) != 0);
                    canvas.drawText(runs.optString(i + 4), x * cell, y * line + baseline, text);
                }
                x += width;
            }
            if (anchor >= 0) {
                int start = Math.max(0, Math.min(anchor, end) - frame.columns * y);
                int last = Math.min(frame.columns, Math.max(anchor, end) - frame.columns * y + 1);
                if (last > start) rectangle(canvas, start, y, last - start, 1, 0x88547b96);
            }
        }
        if (frame.cursorRow >= 0) rectangle(canvas, frame.cursorColumn, frame.cursorRow, 1, 1,
            0x9974dacc);
        if (frame.panes.length > 1) {
            fill.setStyle(Paint.Style.STROKE);
            fill.setStrokeWidth(activity.dp(1));
            for (int[] pane : frame.panes) {
                if (pane[4] != 0) rectangle(canvas, pane[0], pane[1], pane[2], pane[3], ACCENT);
            }
            fill.setStyle(Paint.Style.FILL);
        }
    }

    private int index(MotionEvent e) {
        int col = Math.max(0, Math.min(frame.columns - 1, (int)((e.getX() - margin) / cell)));
        int row = Math.max(0, Math.min(frame.lines.length - 1, (int)((e.getY() - margin) / line)));
        return row * frame.columns + col;
    }

    private void mouse(MotionEvent e, int button, boolean up) {
        if (e == null || frame == null || !frame.mouse) return;
        int at = index(e);
        activity.send("key", ESC + "[<" + button + ";" + (at % frame.columns + 1) + ";" +
            (at / frame.columns + 1) + (up ? "m" : "M"));
    }

    @Override public boolean onGenericMotionEvent(MotionEvent e) {
        if (e.getAction() != MotionEvent.ACTION_SCROLL) return super.onGenericMotionEvent(e);
        mouse(e, e.getAxisValue(MotionEvent.AXIS_VSCROLL) > 0 ? 64 : 65, false);
        return true;
    }

    @Override public boolean onTouchEvent(MotionEvent e) {
        if (frame == null) return false;
        if (anchor < 0) return gestures.onTouchEvent(e);
        end = index(e);
        if (e.getAction() == MotionEvent.ACTION_UP) {
            copy(Math.min(anchor, end), Math.max(anchor, end));
            anchor = -1;
        } else if (e.getAction() == MotionEvent.ACTION_CANCEL) anchor = -1;
        invalidate();
        return true;
    }

    @Override public void onInitializeAccessibilityNodeInfo(android.view.accessibility.AccessibilityNodeInfo info) {
        super.onInitializeAccessibilityNodeInfo(info);
        if (frame != null && frame.copy)
            info.setText(visibleText(0, frame.columns * frame.lines.length - 1));
    }

    private void copy(int start, int last) {
        String selected = visibleText(start, last);
        if (!selected.isEmpty()) getContext().getSystemService(ClipboardManager.class)
            .setPrimaryClip(ClipData.newPlainText("Terminal", selected));
    }

    private String visibleText(int start, int last) {
        StringBuilder selected = new StringBuilder();
        for (int y = start / frame.columns; y <= last / frame.columns; ++y) {
            JSONArray runs = frame.lines[y];
            if (runs == null) continue;
            int x = y * frame.columns;
            for (int i = 1; i < runs.length(); i += 5) {
                int w = runs.optInt(i);
                if (x + w > start && x <= last && (runs.optInt(i + 1) & 65536) == 0) {
                    String run = runs.optString(i + 4);
                    if (run.length() == w && run.chars().allMatch(c -> c < 128))
                        selected.append(run, Math.max(0, start - x), Math.min(w, last - x + 1));
                    else selected.append(run);
                }
                x += w;
            }
            if (y < last / frame.columns) selected.append('\n');
        }
        return selected.toString();
    }

    void paste() {
        ClipData data = getContext().getSystemService(ClipboardManager.class).getPrimaryClip();
        if (data == null || data.getItemCount() == 0) return;
        CharSequence value = data.getItemAt(0).getText();
        if (value == null || value.length() == 0) return;
        String plain = value.toString().replaceAll("\\r\\n?", "\n")
            .replaceAll("[\\x00-\\x08\\x0b-\\x1f\\x7f]", "");
        if (plain.isEmpty()) return;
        clearControl();
        activity.send("key", ESC + "[200~");
        type(plain);
        activity.send("key", ESC + "[201~");
    }

    void clearControl() {
        if (!ctrl) return;
        ctrl = false;
        activity.releaseControl();
    }

    boolean toggleControl() { ctrl = !ctrl; return ctrl; }

    void type(String keys) {
        if (ctrl) {
            clearControl();
            if (keys.length() == 1) {
                char c = Character.toUpperCase(keys.charAt(0));
                if (c >= '@' && c <= '_') keys = Character.toString((char)(c & 31));
            }
        }
        // Bound each UTF-8/JSON record even if every input character needs a six-byte escape.
        for (int i = 0; i < keys.length();) {
            int limit = Math.min(i + 8192, keys.length());
            if (limit < keys.length() && Character.isHighSurrogate(keys.charAt(limit - 1))) --limit;
            activity.send("key", keys.substring(i, limit));
            i = limit;
        }
    }

    @Override public boolean performClick() {
        super.performClick();
        requestFocus();
        getContext().getSystemService(InputMethodManager.class).showSoftInput(this, 0);
        return true;
    }

    @Override public boolean onCheckIsTextEditor() { return true; }

    @Override public InputConnection onCreateInputConnection(EditorInfo info) {
        info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD |
            InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
        info.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_FULLSCREEN |
            EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING | EditorInfo.IME_ACTION_NONE;
        return new BaseInputConnection(this, true) {
            @Override public boolean finishComposingText() {
                if (getEditable().length() > 0) commitText(getEditable().toString(), 1);
                return super.finishComposingText();
            }
            @Override public boolean commitText(CharSequence value, int pos) {
                String committed = value.toString();
                getEditable().clear();
                getEditable().clearSpans();
                android.text.Selection.setSelection(getEditable(), 0);
                type(committed.replace('\n', '\r'));
                return true;
            }
            @Override public boolean deleteSurroundingText(int before, int after) {
                if (getEditable().length() > 0) return super.deleteSurroundingText(before, after);
                for (int i = 0; i < before; i++) type("\177");
                for (int i = 0; i < after; i++) type(ESC + "[3~");
                return true;
            }
            @Override public boolean performEditorAction(int action) { type("\r"); return true; }
        };
    }

    @Override public boolean onKeyPreIme(int code, KeyEvent event) {
        // Android can reorder raw virtual keyboard events on the round trip
        // through a waking IME. Leave composition and physical keys to it.
        if (event.getDeviceId() == KeyCharacterMap.VIRTUAL_KEYBOARD &&
            (event.getFlags() & KeyEvent.FLAG_SOFT_KEYBOARD) == 0 && !event.isSystem() &&
            event.getAction() == KeyEvent.ACTION_DOWN && !KeyEvent.isModifierKey(code))
            return onKeyDown(code, event);
        return super.onKeyPreIme(code, event);
    }

    @Override public boolean onKeyDown(int code, KeyEvent event) {
        String key;
        switch (code) {
        case KeyEvent.KEYCODE_ESCAPE: key = ESC; break;
        case KeyEvent.KEYCODE_ENTER:
        case KeyEvent.KEYCODE_NUMPAD_ENTER: key = event.isCtrlPressed() ? "\n" : "\r"; break;
        case KeyEvent.KEYCODE_TAB: key = event.isShiftPressed() ? ESC + "[Z" : "\t"; break;
        case KeyEvent.KEYCODE_DEL: key = "\177"; break;
        case KeyEvent.KEYCODE_FORWARD_DEL: key = ESC + "[3~"; break;
        case KeyEvent.KEYCODE_DPAD_LEFT: key = ESC + "[D"; break;
        case KeyEvent.KEYCODE_DPAD_RIGHT: key = ESC + "[C"; break;
        case KeyEvent.KEYCODE_DPAD_UP: key = ESC + "[A"; break;
        case KeyEvent.KEYCODE_DPAD_DOWN: key = ESC + "[B"; break;
        case KeyEvent.KEYCODE_MOVE_HOME: key = ESC + "[H"; break;
        case KeyEvent.KEYCODE_MOVE_END: key = ESC + "[F"; break;
        case KeyEvent.KEYCODE_PAGE_UP: key = ESC + "[5~"; break;
        case KeyEvent.KEYCODE_PAGE_DOWN: key = ESC + "[6~"; break;
        default:
            if (event.isCtrlPressed() && event.isShiftPressed() && code == KeyEvent.KEYCODE_V) {
                paste();
                return true;
            }
            int ch = event.getUnicodeChar(event.isShiftPressed() ? KeyEvent.META_SHIFT_ON : 0);
            if (ch <= 0) return super.onKeyDown(code, event);
            key = new String(Character.toChars(event.isCtrlPressed() ? ch & 31 : ch));
            if (event.isAltPressed()) key = ESC + key;
        }
        type(key);
        return true;
    }
}
