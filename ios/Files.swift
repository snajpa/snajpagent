// SPDX-License-Identifier: GPL-2.0-only
import Foundation

struct Files {
    enum Problem: LocalizedError {
        case settings, file
        var errorDescription: String? {
            switch self {
            case .settings: return "Check the HTTPS base URL, model ID and API key."
            case .file: return "Choose a regular file. Settings must be UTF-8 and at most 64 KiB."
            }
        }
    }
    let work: URL
    let state: URL
    var config: URL { state.appendingPathComponent("config.ini") }
    var configured: Bool { FileManager.default.fileExists(atPath: config.path) }

    init(home: URL) throws {
        let fm = FileManager.default
        // Foundation can shorten /private/var to /var, a symlink the engine
        // deliberately rejects when walking the private state directory.
        func canonical(_ path: URL) throws -> String {
            guard let real = realpath(path.path, nil) else { throw Problem.file }
            defer { free(real) }
            return String(cString: real)
        }
        var root = URL(fileURLWithPath: try canonical(home), isDirectory: true)
            .appendingPathComponent("Library/snajpagent", isDirectory: true)
        state = root.appendingPathComponent(".snajpagent", isDirectory: true)
        work = root.appendingPathComponent("work", isDirectory: true)
        for path in [root, state, work] {
            try fm.createDirectory(at: path, withIntermediateDirectories: true,
                                   attributes: [.posixPermissions: 0o700])
            guard try canonical(path) == path.path else { throw Problem.file }
            try fm.setAttributes([.posixPermissions: 0o700], ofItemAtPath: path.path)
        }
        var attrs = URLResourceValues()
        attrs.isExcludedFromBackup = true
        try root.setResourceValues(attrs)
        guard fm.changeCurrentDirectoryPath(work.path) else { throw Problem.file }
        setenv("HOME", root.path, 1)
        setenv("LANG", "en_US.UTF-8", 1)
        setenv("TERM", "xterm-256color", 1)
        if let pem = Bundle.main.path(forResource: "cacert", ofType: "pem") {
            setenv("SSL_CERT_FILE", pem, 1)
        }
    }

    func save(_ data: Data) throws {
        guard !data.isEmpty, data.count <= 65536, !data.contains(0),
              String(data: data, encoding: .utf8) != nil else { throw Problem.file }
        try data.write(to: config, options: [.atomic, .completeFileProtection])
        try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: config.path)
    }

    func configure(endpoint: String, model: String, key: String) throws {
        guard let url = URLComponents(string: endpoint), let host = url.host, !host.isEmpty,
              url.user == nil, url.password == nil, url.fragment == nil, url.query == nil,
              url.scheme == "https" || (url.scheme == "http" && host == "127.0.0.1"),
              endpoint.utf8.allSatisfy({ (33...126).contains($0) }),
              !model.isEmpty, model.utf8.allSatisfy({ (33...126).contains($0) }),
              !model.contains("#"), !model.contains(";"), !model.contains("\""),
              !key.isEmpty, key.utf8.count <= 16384, key.utf8.allSatisfy({ (33...126).contains($0) })
        else { throw Problem.settings }
        let literal = String(decoding: try JSONEncoder().encode(key), as: UTF8.self)
        try save(Data("""
        [agent]
        provider = mobile
        model = \(model)

        [provider mobile]
        base_url = \(endpoint)
        api_key = \(literal)

        """.utf8))
    }

    func receive(_ file: URL, settings: Bool) throws -> String {
        let scoped = file.startAccessingSecurityScopedResource()
        defer { if scoped { file.stopAccessingSecurityScopedResource() } }
        let values = try file.resourceValues(forKeys: [.isRegularFileKey, .isSymbolicLinkKey])
        guard values.isRegularFile == true, values.isSymbolicLink != true else { throw Problem.file }
        if settings {
            let handle = try FileHandle(forReadingFrom: file)
            defer { try? handle.close() }
            try save(try handle.read(upToCount: 65537) ?? Data())
            return "Settings imported"
        }
        let dest = work.appendingPathComponent("import-" + file.lastPathComponent)
        try FileManager.default.copyItem(at: file, to: dest)
        return dest.lastPathComponent
    }

    // The agent can change a file while the destination picker is open.
    // Hand the picker a copy of the regular file checked at selection time.
    func snapshot(_ file: URL) throws -> URL {
        guard file.deletingLastPathComponent().path == work.path,
              !file.lastPathComponent.hasPrefix(".") else { throw Problem.file }
        let fd = open(file.path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK)
        guard fd >= 0 else { throw Problem.file }
        defer { close(fd) }
        var info = stat()
        guard fstat(fd, &info) == 0, (info.st_mode & S_IFMT) == S_IFREG,
              info.st_nlink == 1 else { throw Problem.file }
        let fm = FileManager.default
        let tmp = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try fm.createDirectory(at: tmp, withIntermediateDirectories: false,
                               attributes: [.posixPermissions: 0o700])
        do {
            let dest = tmp.appendingPathComponent(file.lastPathComponent)
            let out = open(dest.path, O_WRONLY | O_CREAT | O_EXCL, 0o600)
            guard out >= 0 else { throw Problem.file }
            let rc = fcopyfile(fd, out, nil, copyfile_flags_t(COPYFILE_DATA))
            guard close(out) == 0, rc == 0 else { throw Problem.file }
            return dest
        } catch {
            try? fm.removeItem(at: tmp)
            throw error
        }
    }

    func exports() throws -> [URL] {
        let fm = FileManager.default
        let names = try fm.contentsOfDirectory(at: work, includingPropertiesForKeys: nil,
                                                options: [.skipsHiddenFiles])
        return try names.filter { url in
            let info = try fm.attributesOfItem(atPath: url.path)
            return info[.type] as? FileAttributeType == .typeRegular && (info[.referenceCount] as? Int) == 1
        }.sorted { $0.lastPathComponent < $1.lastPathComponent }
    }
}
