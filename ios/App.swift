// SPDX-License-Identifier: GPL-2.0-only
import UIKit
import UniformTypeIdentifiers

@main
final class App: UIResponder, UIApplicationDelegate {
    var window: UIWindow?
    private var cover: UIView?

    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions options: [UIApplication.LaunchOptionsKey: Any]?) -> Bool {
        signal(SIGPIPE, SIG_IGN)
        umask(0o077)
        let window = UIWindow(frame: UIScreen.main.bounds)
        self.window = window
        window.overrideUserInterfaceStyle = .dark
        window.tintColor = .mint
        window.rootViewController = Controller()
        window.makeKeyAndVisible()
        return true
    }

    func applicationWillResignActive(_ application: UIApplication) {
        guard let window, cover == nil else { return }
        let view = UIView(frame: window.bounds)
        view.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.backgroundColor = .paper
        window.addSubview(view)
        cover = view
    }
    func applicationDidBecomeActive(_ application: UIApplication) {
        cover?.removeFromSuperview()
        cover = nil
    }
}

final class Controller: UIViewController, UIDocumentPickerDelegate {
    private let terminal = Terminal()
    private let tabs = UIStackView(), shortcuts = UIStackView(), welcome = UIStackView()
    private let explanation = UILabel(), heading = UILabel()
    private let status = UILabel(), primary = UIButton(type: .system)
    private let more = UIButton(type: .system), create = UIButton(type: .system)
    private var files: Files!
    private var workspace: Workspace?
    private var settingsImport = false
    private var exportDirectory: URL?
    private var stopAction: (() -> Void)?
    private var saved: String? {
        get { UserDefaults.standard.string(forKey: "workspace") }
        set { UserDefaults.standard.set(newValue, forKey: "workspace") }
    }
    private func button(_ title: String, icon: String? = nil, action: @escaping () -> Void) -> UIButton {
        let b = UIButton(type: .system)
        setup(b, title, icon: icon, action: action)
        return b
    }
    private func setup(_ b: UIButton, _ title: String, icon: String? = nil, action: @escaping () -> Void) {
        var c = UIButton.Configuration.tinted()
        if let icon { c.image = UIImage(systemName: icon) } else { c.title = title }
        c.cornerStyle = .medium
        c.contentInsets = .init(top: 7, leading: 10, bottom: 7, trailing: 10)
        b.configuration = c
        b.accessibilityLabel = title
        b.addAction(UIAction { _ in action() }, for: .touchUpInside)
    }
    private func strip(_ stack: UIStackView) -> UIScrollView {
        stack.spacing = 5
        let view = UIScrollView()
        view.showsHorizontalScrollIndicator = false
        view.addSubview(stack)
        stack.translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: view.contentLayoutGuide.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: view.contentLayoutGuide.trailingAnchor),
            stack.topAnchor.constraint(equalTo: view.contentLayoutGuide.topAnchor),
            stack.bottomAnchor.constraint(equalTo: view.contentLayoutGuide.bottomAnchor),
            stack.heightAnchor.constraint(equalTo: view.frameLayoutGuide.heightAnchor),
            view.heightAnchor.constraint(equalToConstant: 40)
        ])
        return view
    }
    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = UIColor(rgb: 0x101419)
        setup(create, "New session", icon: "plus") { [weak self] in self?.newSession() }
        setup(more, "Menu", icon: "ellipsis") {}
        more.showsMenuAsPrimaryAction = true
        let head = UIStackView(arrangedSubviews: [strip(tabs), create, more])
        head.spacing = 6
        for b in [create, more] { b.widthAnchor.constraint(equalToConstant: 44).isActive = true }
        status.font = .monospacedSystemFont(ofSize: 12, weight: .medium)
        status.textColor = .secondaryLabel
        status.adjustsFontSizeToFitWidth = true
        terminal.layer.cornerRadius = 9
        terminal.clipsToBounds = true
        terminal.send = { [weak self] in self?.workspace?.send($0) }
        terminal.feedback = { [weak self] in self?.status.text = $0 }
        let size = UserDefaults.standard.integer(forKey: "font")
        if size > 0 { terminal.pointSize = CGFloat(size) }
        let body = UIStackView(arrangedSubviews: [head, terminal, status, strip(shortcuts)])
        body.axis = .vertical
        body.spacing = 6
        view.addSubview(body)
        body.translatesAutoresizingMaskIntoConstraints = false
        let safe = view.safeAreaLayoutGuide
        NSLayoutConstraint.activate([
            body.leadingAnchor.constraint(equalTo: safe.leadingAnchor, constant: 7),
            body.trailingAnchor.constraint(equalTo: safe.trailingAnchor, constant: -7),
            body.topAnchor.constraint(equalTo: safe.topAnchor, constant: 5),
            body.bottomAnchor.constraint(equalTo: view.keyboardLayoutGuide.topAnchor, constant: -5)
        ])
        addKeys()
        welcome.axis = .vertical
        welcome.alignment = .center
        welcome.spacing = 18
        heading.font = .monospacedSystemFont(ofSize: 23, weight: .bold)
        heading.textColor = .mint
        explanation.textColor = .secondaryLabel
        explanation.font = .preferredFont(forTextStyle: .body)
        explanation.textAlignment = .center
        explanation.numberOfLines = 0
        primary.configuration = .filled()
        primary.addAction(UIAction { [weak self] _ in
            guard let self else { return }
            if files.configured { start() } else { provider() }
        }, for: .touchUpInside)
        for item in [heading, explanation, primary] { welcome.addArrangedSubview(item) }
        view.addSubview(welcome)
        welcome.translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            welcome.centerXAnchor.constraint(equalTo: terminal.centerXAnchor),
            welcome.centerYAnchor.constraint(equalTo: terminal.centerYAnchor),
            welcome.widthAnchor.constraint(lessThanOrEqualTo: terminal.widthAnchor, constant: -44),
            welcome.widthAnchor.constraint(lessThanOrEqualToConstant: 400)
        ])
        do { files = try Files(home: URL(fileURLWithPath: NSHomeDirectory(), isDirectory: true)) }
        catch {
            explanation.text = "Cannot open the private workspace. Check available storage and reopen the app."
            for b in [create, more, primary] { b.isEnabled = false }
            return
        }
        if files.configured { start() } else { idle() }
    }

    private func addKeys() {
        let ctrl = button("Ctrl") { [weak self] in self?.terminal.control.toggle() }
        terminal.controlChanged = { [weak ctrl] in ctrl?.isSelected = $0 }
        shortcuts.addArrangedSubview(button("Keyboard", icon: "keyboard") { [weak self] in
            guard let self else { return }
            if terminal.isFirstResponder { terminal.resignFirstResponder() }
            else { terminal.becomeFirstResponder() }
        })
        shortcuts.addArrangedSubview(button("Esc") { [weak self] in self?.workspace?.send(["key", "\u{1b}"]) })
        shortcuts.addArrangedSubview(ctrl)
        for (text, key) in [("i", "i"), ("Enter", "\r"), ("↑", "\u{1b}[A"), ("↓", "\u{1b}[B"),
                            ("←", "\u{1b}[D"), ("→", "\u{1b}[C"), ("Tab", "\t"), (":", ":")] {
            shortcuts.addArrangedSubview(button(text) { [weak self] in
                self?.workspace?.send(["key", key])
                if text == "i" || text == ":" { self?.terminal.becomeFirstResponder() }
            })
        }
    }

    private func idle(failed: Bool = false) {
        terminal.resignFirstResponder()
        terminal.screen = nil
        terminal.isUserInteractionEnabled = false
        for b in tabs.arrangedSubviews { b.removeFromSuperview() }
        create.isEnabled = false
        shortcuts.isUserInteractionEnabled = false
        shortcuts.alpha = 0.25
        heading.text = ">_ snajpagent"
        explanation.text = failed ? "Couldn’t open this workspace. Check provider settings or start a fresh workspace from the menu." :
            files.configured ? "Your saved workspace is on this device." :
            "Set up a Responses provider or import a trusted config.ini from the menu."
        primary.configuration?.title = files.configured ? "Start terminal" : "Set up a provider"
        welcome.isHidden = false
        status.text = "On this device  ·  \(Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "")"
        updateMenu()
    }
    private func start() {
        guard workspace == nil else { return }
        welcome.isHidden = true
        status.text = "Opening workspace…"
        let w = Workspace()
        workspace = w
        updateMenu()
        w.display = { [weak self] in self?.render($0) }
        w.stopped = { [weak self] code in
            guard let self else { return }
            workspace = nil
            let after = stopAction
            stopAction = nil
            idle(failed: code != 0)
            if code == 0 { after?() }
        }
        w.start(root: files.state, resume: saved)
    }
    private func render(_ screen: Screen) {
        let old = terminal.screen
        terminal.screen = screen
        if old == nil {
            terminal.isUserInteractionEnabled = true
            terminal.control = false
            shortcuts.isUserInteractionEnabled = true
            shortcuts.alpha = 1
            terminal.resize(force: true)
        }
        if !screen.workspace.isEmpty && saved != screen.workspace { saved = screen.workspace }
        guard old?.tabs != screen.tabs || old?.workspace != screen.workspace else { return }
        for b in tabs.arrangedSubviews { b.removeFromSuperview() }
        for tab in screen.tabs {
            let name = tab.title == "transcript" ? String(tab.session.prefix(8)) : tab.title
            let b = button((tab.busy ? "● " : "") + name) { [weak self] in self?.workspace?.send(["focus", tab.id]) }
            b.configuration?.baseForegroundColor = tab.focused ? .mint : .secondaryLabel
            b.accessibilityIdentifier = "tab-\(tab.id)"
            tabs.addArrangedSubview(b)
            if tab.focused {
                DispatchQueue.main.async { [weak b] in
                    guard let b, let scroll = b.superview?.superview as? UIScrollView else { return }
                    scroll.scrollRectToVisible(b.convert(b.bounds, to: scroll), animated: false)
                }
            }
        }
        create.isEnabled = stopAction == nil && !screen.tabs.contains(where: { $0.attached })
        let active = screen.active
        status.text = active?.attached == true ? (active?.busy == true ? "● Working  ·  Ctrl-C to interrupt" :
            "● Connected  ·  i to edit  ·  Enter to send") :
            (active?.session.isEmpty == false ? "Saved session  ·  Menu → Resume session" : "↑ ↓ select  ·  Enter to open  ·  + to start")
        updateMenu()
    }

    private func updateMenu() {
        var items: [UIAction] = []
        func add(_ title: String, _ symbol: String, _ body: @escaping (Controller) -> Void) {
            items.append(UIAction(title: title, image: UIImage(systemName: symbol)) { [weak self] _ in
                if let self { body(self) }
            })
        }
        if workspace != nil {
            add("All sessions", "list.bullet") { $0.workspace?.send(["tab"]) }
            if let active = terminal.screen?.active, !active.session.isEmpty && !active.attached {
                add("Resume session", "play") { $0.resume(active) }
            }
            add("Close tab", "xmark") { $0.workspace?.send(["close"]) }
            add("Paste", "doc.on.clipboard") { $0.terminal.paste(nil) }
            add("Help", "questionmark.circle") { $0.workspace?.send(["help"]) }
            add("Save & stop", "stop.circle") { $0.stop {} }
        } else {
            if saved != nil { add("Fresh workspace", "plus.square") { $0.saved = nil; $0.start() } }
            add("Import config.ini…", "gearshape") { $0.pick(settings: true) }
            if files.configured { add("Remove config.ini", "trash") { $0.removeSettings() } }
        }
        add("Provider…", "key") { owner in owner.stop { [weak owner] in owner?.provider() } }
        add("Import file…", "square.and.arrow.down") { $0.pick(settings: false) }
        add("Export file…", "square.and.arrow.up") { $0.export() }
        add("Larger text", "textformat.size.larger") { $0.size(1) }
        add("Smaller text", "textformat.size.smaller") { $0.size(-1) }
        more.menu = UIMenu(children: items)
    }
    private func size(_ step: CGFloat) {
        terminal.pointSize = min(24, max(9, terminal.pointSize + step))
        UserDefaults.standard.set(Int(terminal.pointSize), forKey: "font")
    }
    private func stop(_ after: @escaping () -> Void) {
        guard let workspace else { after(); return }
        let perform = { [weak self] in
            self?.stopAction = after
            self?.status.text = "Saving…"
            workspace.send(["stop"])
        }
        confirm("Save & stop?", "This interrupts active work, including a session in a hidden tab.",
                "Save & stop", perform)
    }
    private func resume(_ tab: Tab) {
        workspace?.send(["resume", tab.session])
    }
    private func newSession() {
        terminal.resignFirstResponder()
        let alert = UIAlertController(title: "New session", message: "One session runs at a time on iOS.", preferredStyle: .alert)
        alert.addTextField { $0.placeholder = "Optional name"; $0.accessibilityIdentifier = "name" }
        alert.addAction(UIAlertAction(title: "Cancel", style: .cancel))
        alert.addAction(UIAlertAction(title: "Create", style: .default) { [weak self, weak alert] _ in
            self?.workspace?.send(["new", alert?.textFields?.first?.text ?? ""])
        })
        present(alert, animated: true)
    }
    private func provider() {
        let alert = UIAlertController(title: "Responses provider",
            message: "Save a model and API key on this device. This replaces config.ini. Only use a trusted base URL.",
            preferredStyle: .alert)
        for (index, label) in ["Base URL", "Model ID", "API key"].enumerated() {
            alert.addTextField { field in
                field.placeholder = label
                field.accessibilityIdentifier = label
                field.autocapitalizationType = .none
                field.autocorrectionType = .no
                field.smartDashesType = .no
                field.smartQuotesType = .no
                field.isSecureTextEntry = index == 2
                if index == 0 {
                    field.keyboardType = .URL
                    field.placeholder = "https://api.example.com/v1"
                }
            }
        }
        alert.addAction(UIAlertAction(title: "Cancel", style: .cancel))
        alert.addAction(UIAlertAction(title: "Save", style: .default) { [weak self, weak alert] _ in
            guard let self, let fields = alert?.textFields else { return }
            let values = fields.map { $0.text ?? "" }
            fields[2].text = nil
            do {
                try files.configure(endpoint: values[0], model: values[1], key: values[2])
                start()
            } catch { status.text = error.localizedDescription }
        })
        present(alert, animated: true)
    }
    private func confirm(_ title: String, _ message: String, _ action: String, _ run: @escaping () -> Void) {
        let alert = UIAlertController(title: title, message: message, preferredStyle: .alert)
        alert.addAction(UIAlertAction(title: "Cancel", style: .cancel))
        alert.addAction(UIAlertAction(title: action, style: .destructive) { _ in run() })
        present(alert, animated: true)
    }
    private func removeSettings() {
        confirm("Remove config.ini?", "Saved conversations and work files stay on this device.", "Remove") { [weak self] in
            guard let self else { return }
            do { try FileManager.default.removeItem(at: files.config); idle() }
            catch { status.text = error.localizedDescription }
        }
    }
    private func pick(settings: Bool) {
        settingsImport = settings
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: [.data], asCopy: true)
        picker.delegate = self
        present(picker, animated: true)
    }
    private func clearExport() {
        guard let directory = exportDirectory else { return }
        exportDirectory = nil
        try? FileManager.default.removeItem(at: directory)
    }
    func documentPickerWasCancelled(_ controller: UIDocumentPickerViewController) {
        clearExport()
    }
    func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
        if exportDirectory != nil { clearExport(); return }
        guard let file = urls.first else { return }
        let settings = settingsImport
        let receive = { [weak self] in
            guard let self else { return }
            do {
                status.text = try files.receive(file, settings: settings)
                if settings { start() }
            } catch { status.text = error.localizedDescription }
        }
        if settings {
            confirm("Replace config.ini?", "Import only trusted settings. The selected provider receives your data.", "Import", receive)
        } else { receive() }
    }
    private func export() {
        do {
            let list = try files.exports()
            guard !list.isEmpty else { status.text = "Save a regular file in ~/work first"; return }
            let alert = UIAlertController(title: "Export from ~/work", message: nil, preferredStyle: .actionSheet)
            for file in list {
                alert.addAction(UIAlertAction(title: file.lastPathComponent, style: .default) { [weak self] _ in
                    guard let self else { return }
                    do {
                        let copy = try files.snapshot(file)
                        exportDirectory = copy.deletingLastPathComponent()
                        let picker = UIDocumentPickerViewController(forExporting: [copy], asCopy: true)
                        picker.delegate = self
                        present(picker, animated: true)
                    } catch { status.text = error.localizedDescription }
                })
            }
            alert.addAction(UIAlertAction(title: "Cancel", style: .cancel))
            alert.popoverPresentationController?.sourceView = more
            present(alert, animated: true)
        } catch { status.text = error.localizedDescription }
    }
}
