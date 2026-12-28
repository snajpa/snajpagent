// SPDX-License-Identifier: GPL-2.0-only
// Run in a separate process: the app intentionally owns HOME and the cwd.
import Foundation

@main
struct PrivateFiles {
    static func reject(_ action: () throws -> Void) {
        do { try action(); fatalError("unexpected success") } catch {}
    }

    static func main() throws {
        let fm = FileManager.default
        let tmp = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try fm.createDirectory(at: tmp, withIntermediateDirectories: false)
        defer { _ = fm.changeCurrentDirectoryPath("/"); try? fm.removeItem(at: tmp) }
        let home = tmp.appendingPathComponent("container")
        let link = tmp.appendingPathComponent("link")
        try fm.createDirectory(at: home, withIntermediateDirectories: false)
        try fm.createSymbolicLink(at: link, withDestinationURL: home)
        let files = try Files(home: link)
        precondition(!files.state.path.contains("/link/"))
        let endpoint = "https://example.invalid/v1"
        for url in ["http://example.invalid/v1", "https://user@example.invalid", "https://host\nuser=x"] {
            reject { try files.configure(endpoint: url, model: "test", key: "fake") }
        }
        reject { try files.configure(endpoint: endpoint, model: "a\n[provider other]", key: "fake") }
        precondition(!files.configured)
        try files.configure(endpoint: endpoint, model: "test", key: "fake")
        let attrs = try fm.attributesOfItem(atPath: files.config.path)
        precondition(attrs[.posixPermissions] as? Int == 0o600)
        let saved = try Data(contentsOf: files.config)
        for data in [Data(), Data([0, 1]), Data([255]), Data(repeating: 65, count: 65537)] {
            reject { try files.save(data) }
        }
        let unchanged = try Data(contentsOf: files.config)
        precondition(saved == unchanged)
        let source = tmp.appendingPathComponent("notes.txt")
        try Data("test".utf8).write(to: source)
        let name = try files.receive(source, settings: false)
        precondition(name == "import-notes.txt")
        reject { _ = try files.receive(source, settings: false) }
        let alias = files.work.appendingPathComponent("alias")
        try fm.createSymbolicLink(at: alias, withDestinationURL: files.config)
        try fm.linkItem(at: files.config, to: files.work.appendingPathComponent("hardlink"))
        reject { _ = try files.receive(alias, settings: true) }
        let allowed = try files.exports()
        precondition(allowed.map(\.lastPathComponent) == [name])
        let snapshot = try files.snapshot(allowed[0])
        defer { try? fm.removeItem(at: snapshot.deletingLastPathComponent()) }
        try fm.removeItem(at: allowed[0])
        try fm.createSymbolicLink(at: allowed[0], withDestinationURL: files.config)
        reject { _ = try files.snapshot(allowed[0]) }
        reject { _ = try files.snapshot(files.config) }
        let copy = try Data(contentsOf: snapshot)
        precondition(copy == Data("test".utf8))
        print("iOS private app files: ok")
    }
}
