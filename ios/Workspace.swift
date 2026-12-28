// SPDX-License-Identifier: GPL-2.0-only
import Foundation
import CoreGraphics

struct Tab: Equatable {
    let id: Int
    let title: String
    let focused: Bool
    let session: String
    let attached: Bool
    let busy: Bool
}

// A complete frame is immutable once published. The engine only sends rows
// that have changed, so the reader must consume every delta in order.
struct Screen {
    struct Run {
        let width, style, fg, bg: Int
        let text: String
        var visible: String { style & 65536 == 0 ? text : String(repeating: " ", count: width) }
    }
    // Reference identity survives skipped presentations and full-width erases.
    final class Row {
        let runs: [Run]
        init(_ runs: [Run]) { self.runs = runs }
    }
    enum Invalid: Error { case frame }
    let workspace: String
    let tabs: [Tab]
    let columns, cursorRow, cursorColumn: Int
    let mouse, copy: Bool
    let rows: [Row]
    let focus: CGRect?
    var active: Tab? { tabs.first(where: { $0.focused }) }

    init(_ data: Data, previous: Screen?) throws {
        guard let frame = try JSONSerialization.jsonObject(with: data) as? [Any], frame.count == 3,
              let name = frame[0] as? String, let panes = frame[1] as? [[Any]],
              let grid = frame[2] as? [Any], grid.count >= 6,
              let height = grid[0] as? Int, let width = grid[1] as? Int,
              (1...512).contains(height), (1...1024).contains(width),
              let y = grid[2] as? Int, let x = grid[3] as? Int,
              let pointer = grid[4] as? Int, let geometry = grid[5] as? String
        else { throw Invalid.frame }
        workspace = name
        tabs = try panes.map { p in
            guard p.count >= 6, let id = p[0] as? Int, let title = p[1] as? String,
                  let focus = p[2] as? Int, let session = p[3] as? String,
                  let attached = p[4] as? Bool, let busy = p[5] as? Bool else { throw Invalid.frame }
            return Tab(id: id, title: title, focused: focus != 0, session: session,
                       attached: attached, busy: busy)
        }
        columns = width
        cursorRow = y
        cursorColumn = x
        mouse = pointer != 0
        let layout = geometry.split(separator: ";")
        copy = layout.first == "1"
        var outline: CGRect?
        if layout.count > 2 {
            for pane in layout.dropFirst() {
                let box = pane.split(separator: ",").compactMap { Int($0) }
                guard box.count == 5 else { throw Invalid.frame }
                if box[4] != 0 {
                    outline = CGRect(x: box[0], y: box[1], width: box[2], height: box[3])
                }
            }
        }
        focus = outline
        var lines: [Row]
        if let old = previous, old.rows.count == height, old.columns == width, old.workspace == name {
            lines = old.rows
        } else { lines = Array(repeating: Row([]), count: height) }
        for case let row as [Any] in grid.dropFirst(6) {
            guard let index = row.first as? Int, lines.indices.contains(index), row.count % 5 == 1
            else { throw Invalid.frame }
            let runs = try stride(from: 1, to: row.count, by: 5).map { i in
                guard let n = row[i] as? Int, n > 0, n <= width,
                      let style = row[i+1] as? Int, let fg = row[i+2] as? Int,
                      let bg = row[i+3] as? Int, let text = row[i+4] as? String else { throw Invalid.frame }
                return Run(width: n, style: style, fg: fg, bg: bg, text: text)
            }
            lines[index] = Row(runs)
        }
        rows = lines
    }

    func text(_ selection: ClosedRange<Int>? = nil) -> String {
        var result: [String] = []
        for (index, row) in rows.enumerated() {
            var start = index * columns
            if let range = selection, !range.overlaps(start...(start + columns - 1)) { continue }
            var line = ""
            for run in row.runs {
                defer { start += run.width }
                let text = run.visible
                guard let range = selection else { line += text; continue }
                let cells = start...(start + run.width - 1)
                if !range.overlaps(cells) { continue }
                if text.count == run.width {
                    let part = range.clamped(to: cells)
                    line += text.dropFirst(part.lowerBound - start).prefix(part.count)
                } else { line += text }
            }
            while line.last == " " { line.removeLast() }
            result.append(line)
        }
        return result.joined(separator: "\n")
    }
}

// UIKit never waits for a pipe. Serialize writes per run, including shutdown;
// a new workspace gets a different pair and cannot inherit old keystrokes.
final class Workspace {
    private let requests = Pipe(), frames = Pipe()
    private let input = DispatchQueue(label: "org.snajpagent.input")
    private let group = DispatchGroup()
    private var result: Int32 = -1
    var display: ((Screen) -> Void)?
    var stopped: ((Int32) -> Void)?

    // The engine must never wait for UIKit to finish a layout or a gesture.
    // Decode every delta on the reader, but queue at most one complete image.
    private let lock = NSLock()
    private var latest: Screen?

    private func publish(_ frame: Screen) {
        lock.lock()
        let schedule = latest == nil
        latest = frame
        lock.unlock()
        if schedule {
            DispatchQueue.main.async { [self] in
                lock.lock()
                let next = latest
                latest = nil
                lock.unlock()
                if let next { display?(next) }
            }
        }
    }

    func start(root: URL, resume: String?) {
        let options = ["--internal-app", "--dotdir", root.path] +
            (resume.map { ["--resume", $0] } ?? ["-N", "Mobile"])
        let program = Bundle.main.executablePath!
        group.enter()
        let worker = Thread { [self] in
            let args = options.map { strdup($0) } + [nil]
            defer { args.forEach { free($0) } }
            result = args.withUnsafeBufferPointer { ptr in
                snag_vm_run(Int32(options.count), UnsafeMutablePointer(mutating: ptr.baseAddress),
                            program, requests.fileHandleForReading.fileDescriptor,
                            frames.fileHandleForWriting.fileDescriptor)
            }
            try? requests.fileHandleForReading.close()
            try? frames.fileHandleForWriting.close()
            group.leave()
        }
        worker.stackSize = 8 * 1024 * 1024
        worker.name = "snajpagent workspace"
        worker.start()
        group.enter()
        DispatchQueue.global(qos: .userInitiated).async { [self] in
            defer {
                try? frames.fileHandleForReading.close()
                input.async { [self] in try? requests.fileHandleForWriting.close() }
                group.leave()
            }
            var pending = Data()
            var previous: Screen?
            do {
                while true {
                    let data = frames.fileHandleForReading.availableData
                    if data.isEmpty { break }
                    pending.append(data)
                    while let newline = pending.firstIndex(of: 10) {
                        let frame = try Screen(pending[..<newline], previous: previous)
                        pending.removeSubrange(...newline)
                        previous = frame
                        publish(frame)
                    }
                }
            } catch { send(["stop"]) }
        }
        group.notify(queue: .main) { [self] in stopped?(result) }
    }

    func send(_ command: [Any]) {
        guard var data = try? JSONSerialization.data(withJSONObject: command), data.count <= 65536 else { return }
        data.append(10)
        let bytes = data
        input.async { [self] in try? requests.fileHandleForWriting.write(contentsOf: bytes) }
    }
}
