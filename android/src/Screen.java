// SPDX-License-Identifier: GPL-2.0-only
package org.snajpagent.terminal;

import org.json.JSONArray;
import org.json.JSONException;

/** An immutable display snapshot. Share unchanged rows with the previous frame. */
final class Screen {
    final String workspace;
    final String[] titles, sessions;
    final boolean[] attached, busy;
    final int[] voice;
    final int owner;
    final long[] ids;
    final int active, columns, cursorRow, cursorColumn;
    final boolean mouse, copy;
    final int[][] panes;
    final JSONArray[] lines;

    String name(int i) {
        if (sessions[i].isEmpty()) return titles[i];
        return titles[i].equals("transcript") ? sessions[i].substring(0, 8) : titles[i];
    }

    String mic() {
        if (owner < 0) return "Voice";
        return voice[owner] == 3 ? "Muted" : voice[owner] == 2 ? "Live" : "Starting…";
    }

    Screen(String line, Screen old) throws JSONException {
        JSONArray data = new JSONArray(line);
        workspace = data.getString(0);
        JSONArray tabs = data.getJSONArray(1);
        ids = new long[tabs.length()];
        titles = new String[ids.length];
        sessions = new String[ids.length];
        attached = new boolean[ids.length];
        busy = new boolean[ids.length];
        voice = new int[ids.length];
        int focus = 0, mic = -1;
        for (int i = 0; i < ids.length; ++i) {
            JSONArray tab = tabs.getJSONArray(i);
            ids[i] = tab.getLong(0);
            titles[i] = tab.getString(1);
            if (tab.getInt(2) != 0) focus = i;
            sessions[i] = tab.getString(3);
            attached[i] = tab.getBoolean(4);
            busy[i] = tab.getBoolean(5);
            voice[i] = tab.getInt(6);
            if (voice[i] != 0 && (mic < 0 || i == focus)) mic = i;
        }
        active = focus;
        owner = mic;
        JSONArray grid = data.getJSONArray(2);
        int rows = grid.getInt(0);
        columns = grid.getInt(1);
        cursorRow = grid.getInt(2);
        cursorColumn = grid.getInt(3);
        mouse = grid.getInt(4) != 0;
        String[] rects = grid.getString(5).split(";");
        copy = "1".equals(rects[0]);
        panes = new int[rects.length - 1][5];
        for (int i = 0; i < panes.length; ++i) {
            String[] rect = rects[i + 1].split(",");
            for (int j = 0; j < 5; j++) panes[i][j] = Integer.parseInt(rect[j]);
        }
        lines = old != null && workspace.equals(old.workspace) && old.lines.length == rows && old.columns == columns
            ? old.lines.clone() : new JSONArray[rows];
        for (int i = 6; i < grid.length(); ++i) {
            JSONArray cells = grid.getJSONArray(i);
            lines[cells.getInt(0)] = cells;
        }
    }
}
