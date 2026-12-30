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
    private let sessions = UIButton(type: .system), edit = UIButton(type: .system)
    private let sidebar = UIStackView(), windows = UIStackView()
    private let toggle = UIButton(type: .system), expand = UIButton(type: .system)
    private let current = UILabel()
    private var sideWidth: NSLayoutConstraint!
    private var collapsed = false
    private var revealTab = false
    private let keyBar = UIStackView()
    private var scrollKeys: UIScrollView!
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
        var c = icon == nil ? UIButton.Configuration.gray() : .plain()
        if let icon { c.image = UIImage(systemName: icon) } else { c.title = title }
        c.cornerStyle = .medium
        c.contentInsets = .init(top: 0, leading: 7, bottom: 0, trailing: 7)
        c.titleLineBreakMode = .byTruncatingTail
        b.configuration = c
        let minimum = b.widthAnchor.constraint(greaterThanOrEqualToConstant: 44)
        minimum.priority = .defaultHigh
        minimum.isActive = true
        b.accessibilityLabel = title
        b.addAction(UIAction { _ in action() }, for: .touchUpInside)
    }
    private func strip(_ stack: UIStackView) -> UIScrollView {
        stack.spacing = 4
        let view = UIScrollView()
        view.delaysContentTouches = false
        view.showsHorizontalScrollIndicator = false
        view.addSubview(stack)
        let height = view.heightAnchor.constraint(equalToConstant: 44)
        height.priority = UILayoutPriority(999)
        stack.translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: view.contentLayoutGuide.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: view.contentLayoutGuide.trailingAnchor),
            stack.topAnchor.constraint(equalTo: view.contentLayoutGuide.topAnchor),
            stack.bottomAnchor.constraint(equalTo: view.contentLayoutGuide.bottomAnchor),
            stack.heightAnchor.constraint(equalTo: view.frameLayoutGuide.heightAnchor),
            height
        ])
        return view
    }
    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .secondarySystemGroupedBackground
        setup(sessions, "Switch session", icon: "list.bullet") {}
        sessions.showsMenuAsPrimaryAction = true
        setup(create, "New session", icon: "plus") { [weak self] in self?.newSession() }
        setup(more, "Menu", icon: "ellipsis") {}
        more.showsMenuAsPrimaryAction = true
        setup(toggle, "Hide sidebar", icon: "sidebar.left") { [weak self] in
            self?.collapsed.toggle()
            self?.arrangeWindows()
        }
        setup(expand, "Expand pane", icon: "arrow.up.left.and.arrow.down.right") { [weak self] in
            self?.terminal.expanded.toggle()
            self?.updateExpand()
        }
        current.font = .preferredFont(forTextStyle: .headline)
        current.adjustsFontForContentSizeCategory = true
        current.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        current.textAlignment = .center
        let head = UIStackView(arrangedSubviews: [toggle, sessions, strip(tabs), current, expand, create, more])
        head.spacing = 3
        for b in [toggle, sessions, expand, create, more] {
            let width = b.widthAnchor.constraint(equalToConstant: 44)
            width.priority = UILayoutPriority(999)
            width.isActive = true
            b.isPointerInteractionEnabled = true
        }
        head.heightAnchor.constraint(equalToConstant: 44).isActive = true
        status.font = .preferredFont(forTextStyle: .footnote)
        status.adjustsFontForContentSizeCategory = true
        status.minimumScaleFactor = 0.8
        status.textAlignment = .center
        status.textColor = .secondaryLabel
        status.adjustsFontSizeToFitWidth = true
        terminal.layer.cornerRadius = 9
        terminal.clipsToBounds = true
        terminal.send = { [weak self] in self?.workspace?.send($0) }
        terminal.feedback = { [weak self] in self?.status.text = $0 }
        let size = UserDefaults.standard.integer(forKey: "font")
        if size > 0 { terminal.pointSize = CGFloat(size) }
        keyBar.spacing = 4
        scrollKeys = strip(shortcuts)
        scrollKeys.accessibilityIdentifier = "shortcut-scroll"
        let body = UIStackView(arrangedSubviews: [head, terminal, status, keyBar])
        body.axis = .vertical
        body.spacing = 4
        buildSidebar()
        let columns = UIStackView(arrangedSubviews: [sidebar, body])
        columns.spacing = 8
        view.addSubview(columns)
        columns.translatesAutoresizingMaskIntoConstraints = false
        let safe = view.safeAreaLayoutGuide
        NSLayoutConstraint.activate([
            columns.leadingAnchor.constraint(equalTo: safe.leadingAnchor, constant: 7),
            columns.trailingAnchor.constraint(equalTo: safe.trailingAnchor, constant: -7),
            columns.topAnchor.constraint(equalTo: safe.topAnchor, constant: 5),
            columns.bottomAnchor.constraint(equalTo: view.keyboardLayoutGuide.topAnchor, constant: -5)
        ])
        addKeys()
        welcome.axis = .vertical
        welcome.alignment = .center
        welcome.spacing = 14
        heading.font = .preferredFont(forTextStyle: .title1)
        heading.adjustsFontForContentSizeCategory = true
        heading.adjustsFontSizeToFitWidth = true
        heading.textColor = .label
        explanation.textColor = .secondaryLabel
        explanation.font = .preferredFont(forTextStyle: .body)
        explanation.adjustsFontForContentSizeCategory = true
        explanation.textAlignment = .center
        explanation.numberOfLines = 0
        primary.configuration = .filled()
        primary.configuration?.baseForegroundColor = .black
        primary.configuration?.buttonSize = .large
        primary.configuration?.cornerStyle = .capsule
        primary.heightAnchor.constraint(greaterThanOrEqualToConstant: 44).isActive = true
        primary.addAction(UIAction { [weak self] _ in
            guard let self else { return }
            if files.configured { start() } else { provider() }
        }, for: .touchUpInside)
        let mark = UIImageView(image: UIImage(systemName: "terminal.fill"))
        mark.preferredSymbolConfiguration = .init(pointSize: 42)
        for item in [mark, heading, explanation, primary] { welcome.addArrangedSubview(item) }
        let intro = UIScrollView()
        view.addSubview(intro)
        intro.addSubview(welcome)
        intro.translatesAutoresizingMaskIntoConstraints = false
        welcome.translatesAutoresizingMaskIntoConstraints = false
        let center = welcome.centerYAnchor.constraint(equalTo: intro.frameLayoutGuide.centerYAnchor)
        center.priority = .defaultLow
        NSLayoutConstraint.activate([
            intro.leadingAnchor.constraint(equalTo: terminal.leadingAnchor),
            intro.trailingAnchor.constraint(equalTo: terminal.trailingAnchor),
            intro.topAnchor.constraint(equalTo: terminal.topAnchor),
            intro.bottomAnchor.constraint(equalTo: terminal.bottomAnchor),
            welcome.centerXAnchor.constraint(equalTo: intro.frameLayoutGuide.centerXAnchor),
            welcome.topAnchor.constraint(greaterThanOrEqualTo: intro.contentLayoutGuide.topAnchor, constant: 12),
            welcome.bottomAnchor.constraint(equalTo: intro.contentLayoutGuide.bottomAnchor, constant: -12),
            intro.contentLayoutGuide.widthAnchor.constraint(equalTo: intro.widthAnchor), center,
            welcome.widthAnchor.constraint(lessThanOrEqualTo: terminal.widthAnchor, constant: -44),
            welcome.widthAnchor.constraint(lessThanOrEqualToConstant: 400)
        ])
        do { files = try Files(home: URL(fileURLWithPath: NSHomeDirectory(), isDirectory: true)) }
        catch {
            explanation.text = "Cannot open the private workspace. Check available storage and reopen the app."
            for b in [sessions, create, more, primary] { b.isEnabled = false }
            return
        }
        if files.configured { start() } else { idle() }
    }

    private func buildSidebar() {
        sidebar.axis = .vertical
        sidebar.spacing = 4
        sidebar.backgroundColor = .systemGroupedBackground
        sidebar.layer.cornerRadius = 12
        let title = UILabel()
        title.text = "Workspace"
        title.textAlignment = .center
        title.font = .preferredFont(forTextStyle: .headline)
        title.adjustsFontForContentSizeCategory = true
        title.accessibilityTraits = .header
        title.heightAnchor.constraint(equalToConstant: 44).isActive = true
        sidebar.addArrangedSubview(title)
        let scroll = UIScrollView()
        scroll.delaysContentTouches = false
        windows.axis = .vertical
        windows.spacing = 4
        windows.translatesAutoresizingMaskIntoConstraints = false
        scroll.addSubview(windows)
        let content = scroll.contentLayoutGuide
        NSLayoutConstraint.activate([
            windows.leadingAnchor.constraint(equalTo: content.leadingAnchor),
            windows.trailingAnchor.constraint(equalTo: content.trailingAnchor),
            windows.topAnchor.constraint(equalTo: content.topAnchor),
            windows.bottomAnchor.constraint(equalTo: content.bottomAnchor),
            windows.widthAnchor.constraint(equalTo: scroll.frameLayoutGuide.widthAnchor)
        ])
        sidebar.addArrangedSubview(scroll)
        let all = button("All sessions") { [weak self] in self?.workspace?.send(["tab"]) }
        all.heightAnchor.constraint(equalToConstant: 44).isActive = true
        all.configuration?.image = UIImage(systemName: "tray.full")
        all.configuration?.imagePadding = 7
        sidebar.addArrangedSubview(all)
        sideWidth = sidebar.widthAnchor.constraint(equalToConstant: 220)
        sideWidth.priority = UILayoutPriority(999)
        sideWidth.isActive = true
        arrangeWindows()
    }

    override func viewWillLayoutSubviews() {
        super.viewWillLayoutSubviews()
        arrangeWindows()
    }

    private func arrangeWindows() {
        let size = view.safeAreaLayoutGuide.layoutFrame.size
        let live = terminal.screen != nil
        let roomy = live && size.width >= 800 && size.height >= 420
        let side = roomy && !collapsed
        // Keep 600 pt for the terminal, plus outer margins and the gap.
        let width = min(240, size.width - 622)
        if roomy && sideWidth.constant != width { sideWidth.constant = width }
        toggle.isHidden = !roomy
        toggle.accessibilityLabel = side ? "Hide sidebar" : "Show sidebar"
        sessions.isHidden = !live || side
        current.isHidden = !side
        expand.isHidden = size.width < 614 || size.height < 420 || (terminal.screen?.tabs.count ?? 0) < 2
        if sidebar.isHidden == side {
            sidebar.isHidden = !side
            tabs.superview?.isHidden = side
            revealTab = true
        }
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        guard revealTab, let screen = terminal.screen,
              let i = screen.tabs.firstIndex(where: { $0.focused }) else { return }
        let stack = sidebar.isHidden ? tabs : windows
        guard i < stack.arrangedSubviews.count, let scroll = stack.superview as? UIScrollView else { return }
        let item = stack.arrangedSubviews[i]
        scroll.scrollRectToVisible(item.convert(item.bounds, to: scroll), animated: false)
        revealTab = false
    }

    private func updateExpand() {
        let full = terminal.expanded
        expand.accessibilityLabel = full ? "Show splits" : "Expand pane"
        expand.configuration?.image = UIImage(systemName: full ? "rectangle.split.2x1" : "arrow.up.left.and.arrow.down.right")
    }

    private func addKeys() {
        let ctrl = button("Ctrl") { [weak self] in self?.terminal.control.toggle() }
        terminal.controlChanged = { [weak ctrl] in ctrl?.isSelected = $0 }
        let keyboard = button("Keyboard", icon: "keyboard") { [weak self] in
            guard let self else { return }
            if terminal.isFirstResponder { terminal.resignFirstResponder() }
            else { terminal.becomeFirstResponder() }
        }
        keyboard.widthAnchor.constraint(equalToConstant: 44).isActive = true
        keyBar.addArrangedSubview(keyboard)
        keyBar.addArrangedSubview(button("Esc") { [weak self] in
            self?.terminal.insertText("\u{1b}")
            self?.scrollKeys.setContentOffset(.zero, animated: false)
        })
        keyBar.addArrangedSubview(ctrl)
        keyBar.addArrangedSubview(scrollKeys)
        setup(edit, "Edit") { [weak self] in
            self?.terminal.control = false
            self?.workspace?.send(["edit"])
            self?.terminal.becomeFirstResponder()
        }
        shortcuts.addArrangedSubview(edit)
        let enter = button("Enter") { [weak self] in self?.terminal.insertText("\n") }
        enter.configuration = .filled()
        enter.configuration?.title = "Enter"
        enter.configuration?.baseForegroundColor = .black
        enter.configuration?.baseBackgroundColor = .mint
        shortcuts.addArrangedSubview(enter)
        let keys = [
            (":", ":", "Command"), ("Tab", "\t", "Tab"), ("←", "\u{1b}[D", "Left"),
            ("↑", "\u{1b}[A", "Up"), ("↓", "\u{1b}[B", "Down"), ("→", "\u{1b}[C", "Right"),
            ("Home", "\u{1b}[H", "Home"), ("End", "\u{1b}[F", "End"), ("Del", "\u{1b}[3~", "Delete"),
            ("PgUp", "\u{1b}[5~", "Page up"), ("PgDn", "\u{1b}[6~", "Page down"),
            ("⇧Tab", "\u{1b}[Z", "Shift Tab")
        ]
        for (text, key, name) in keys {
            let b = button(text) { [weak self] in
                self?.terminal.control = false
                self?.workspace?.send(["key", key])
                if text == ":" { self?.terminal.becomeFirstResponder() }
            }
            b.accessibilityLabel = name
            shortcuts.addArrangedSubview(b)
        }
    }

    private func idle(failed: Bool = false) {
        terminal.resignFirstResponder()
        terminal.screen = nil
        terminal.isUserInteractionEnabled = false
        for b in tabs.arrangedSubviews { b.removeFromSuperview() }
        for b in windows.arrangedSubviews { b.removeFromSuperview() }
        current.text = nil
        terminal.expanded = false
        updateExpand()
        arrangeWindows()
        create.isHidden = true
        sessions.isHidden = true
        keyBar.isHidden = true
        terminal.accessibilityElementsHidden = true
        heading.text = "snajpagent"
        explanation.text = failed ? "Couldn’t open this workspace. Check provider settings or start a fresh workspace from the menu." :
            files.configured ? "Your saved workspace is on this device." :
            "Connect a provider to start a conversation or import config.ini from the menu."
        primary.configuration?.title = files.configured ? "Start terminal" : "Set up a provider"
        welcome.superview?.isHidden = false
        status.text = "On this device  ·  \(Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "")"
        updateMenu()
    }
    private func start() {
        guard workspace == nil else { return }
        welcome.superview?.isHidden = true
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
        if old?.active?.id != screen.active?.id || old?.active?.session != screen.active?.session {
            terminal.control = false
            scrollKeys.setContentOffset(.zero, animated: false)
        }
        if old == nil {
            terminal.isUserInteractionEnabled = true
            terminal.accessibilityElementsHidden = false
            keyBar.isHidden = false
            create.isHidden = false
            arrangeWindows()
            view.layoutIfNeeded()
            terminal.resize(force: true)
        }
        guard old?.tabs != screen.tabs || old?.workspace != screen.workspace else { return }
        if !screen.workspace.isEmpty && saved != screen.workspace { saved = screen.workspace }
        let changed = old?.tabs.map(\.id) != screen.tabs.map(\.id)
        if changed {
            for b in tabs.arrangedSubviews { b.removeFromSuperview() }
            for b in windows.arrangedSubviews { b.removeFromSuperview() }
            if screen.tabs.count < 2 { terminal.expanded = false; updateExpand() }
            arrangeWindows()
        }
        var choices: [UIAction] = []
        for (i, tab) in screen.tabs.enumerated() {
            let name = tab.title == "transcript" ? String(tab.session.prefix(8)) : tab.title
            let id = tab.id
            let focus: () -> Void = { [weak self] in
                guard let self, self.terminal.screen?.active?.id != id else { return }
                self.workspace?.send(["focus", id])
            }
            choices.append(UIAction(title: name, state: tab.focused ? .on : .off) { _ in focus() })
            let item: UIButton, row: UIButton
            if changed {
                item = button(name, action: focus)
                item.widthAnchor.constraint(lessThanOrEqualToConstant: 180).isActive = true
                item.accessibilityIdentifier = "tab-\(id)"
                tabs.addArrangedSubview(item)
                row = button(name, action: focus)
                row.accessibilityIdentifier = "window-\(id)"
                row.contentHorizontalAlignment = .leading
                row.configuration?.imagePadding = 10
                row.configuration?.contentInsets = .init(top: 6, leading: 12, bottom: 6, trailing: 8)
                row.configuration?.titleAlignment = .leading
                row.configuration?.subtitleLineBreakMode = .byTruncatingTail
                row.isPointerInteractionEnabled = true
                row.heightAnchor.constraint(greaterThanOrEqualToConstant: 56).isActive = true
                windows.addArrangedSubview(row)
            } else {
                guard let existing = tabs.arrangedSubviews[i] as? UIButton,
                      let side = windows.arrangedSubviews[i] as? UIButton else { continue }
                item = existing
                row = side
            }
            if !changed && old?.tabs[i] == tab { continue }
            var config = item.configuration
            config?.title = name
            config?.baseForegroundColor = tab.focused || tab.busy ? .mint : .secondaryLabel
            config?.baseBackgroundColor = tab.focused ? UIColor.mint.withAlphaComponent(0.17) : .clear
            item.configuration = config
            item.accessibilityLabel = name
            item.accessibilityValue = tab.busy ? "Working" : nil
            item.accessibilityTraits = tab.focused ? [.button, .selected] : .button
            let detail = tab.session.isEmpty ? "Workspace" : tab.busy ? "Working" : tab.attached ? "Connected" : "Saved"
            var style = row.configuration
            style?.image = UIImage(systemName: tab.session.isEmpty ? "list.bullet.rectangle" : "terminal")
            style?.title = name
            style?.subtitle = detail
            style?.baseBackgroundColor = config?.baseBackgroundColor
            style?.baseForegroundColor = config?.baseForegroundColor
            row.configuration = style
            row.accessibilityLabel = name
            row.accessibilityValue = detail
            row.accessibilityTraits = item.accessibilityTraits
            if tab.focused {
                current.text = name
                if changed || old?.active?.id != id || old?.active?.title != tab.title {
                    revealTab = true
                    view.setNeedsLayout()
                }
            }
        }
        choices.append(UIAction(title: "All sessions", image: UIImage(systemName: "tray.full")) {
            [weak self] _ in self?.workspace?.send(["tab"])
        })
        sessions.menu = UIMenu(children: choices)
        create.isEnabled = stopAction == nil && !screen.tabs.contains(where: { $0.attached })
        let active = screen.active
        edit.isEnabled = active?.attached == true
        status.text = active?.attached == true ? (active?.busy == true ? "Working  ·  Ctrl-C to interrupt" :
            "Connected  ·  Edit to type  ·  Enter to send") :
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
            if (terminal.screen?.tabs.count ?? 0) > 1 {
                add("Close tab", "xmark") { $0.workspace?.send(["close"]) }
            }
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
        let sheet = ProviderForm()
        sheet.save = { [weak self] url, model, key in
            try self?.files.configure(endpoint: url, model: model, key: key)
        }
        sheet.saved = { [weak self] in self?.start() }
        present(UINavigationController(rootViewController: sheet), animated: true)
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

private final class ProviderForm: UIViewController, UITextFieldDelegate {
    var save: ((String, String, String) throws -> Void)!
    var saved: (() -> Void)!
    private let fields = [UITextField(), UITextField(), UITextField()]
    private let problem = UILabel()
    private let scroll = UIScrollView()

    override func viewDidLoad() {
        super.viewDidLoad()
        title = "Responses provider"
        navigationItem.leftBarButtonItem = UIBarButtonItem(barButtonSystemItem: .cancel,
            target: self, action: #selector(cancel))
        navigationItem.rightBarButtonItem = UIBarButtonItem(barButtonSystemItem: .save,
            target: self, action: #selector(commit))
        view.backgroundColor = .systemGroupedBackground
        scroll.keyboardDismissMode = .interactive
        view.addSubview(scroll)
        let form = UIStackView()
        form.axis = .vertical
        form.spacing = 8
        scroll.addSubview(form)
        scroll.translatesAutoresizingMaskIntoConstraints = false
        form.translatesAutoresizingMaskIntoConstraints = false
        let content = scroll.contentLayoutGuide
        NSLayoutConstraint.activate([
            scroll.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor),
            scroll.bottomAnchor.constraint(equalTo: view.keyboardLayoutGuide.topAnchor),
            scroll.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor),
            form.topAnchor.constraint(equalTo: content.topAnchor, constant: 20),
            form.bottomAnchor.constraint(equalTo: content.bottomAnchor, constant: -20),
            form.widthAnchor.constraint(equalTo: scroll.frameLayoutGuide.widthAnchor, constant: -40),
            form.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 20),
            form.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -20)
        ])
        let names = ["Base URL", "Model ID", "API key"]
        for (i, field) in fields.enumerated() {
            let label = UILabel()
            label.text = names[i]
            label.font = .preferredFont(forTextStyle: .headline)
            label.adjustsFontForContentSizeCategory = true
            form.addArrangedSubview(label)
            field.accessibilityIdentifier = names[i]
            field.accessibilityLabel = names[i]
            field.placeholder = ["https://api.example.com/v1", "Full model ID", "Provider key"][i]
            field.borderStyle = .roundedRect
            field.heightAnchor.constraint(greaterThanOrEqualToConstant: 44).isActive = true
            field.autocapitalizationType = .none
            field.autocorrectionType = .no
            field.smartDashesType = .no
            field.smartQuotesType = .no
            field.font = .preferredFont(forTextStyle: .body)
            field.adjustsFontForContentSizeCategory = true
            field.isSecureTextEntry = i == 2
            if i == 0 { field.keyboardType = .URL }
            field.returnKeyType = i == 2 ? .done : .next
            field.delegate = self
            form.addArrangedSubview(field)
            form.setCustomSpacing(20, after: field)
        }
        let note = UILabel()
        note.text = "Use a trusted URL. This provider receives prompts and tool results. " +
            "Saving replaces config.ini and stores the key on this device."
        note.textColor = .secondaryLabel
        problem.textColor = .systemRed
        problem.isHidden = true
        for label in [note, problem] {
            label.numberOfLines = 0
            label.font = .preferredFont(forTextStyle: .subheadline)
            label.adjustsFontForContentSizeCategory = true
            form.addArrangedSubview(label)
        }
    }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        if !fields.contains(where: { $0.isFirstResponder }) { fields[0].becomeFirstResponder() }
    }

    func textFieldShouldReturn(_ field: UITextField) -> Bool {
        if let i = fields.firstIndex(of: field), i < 2 { fields[i + 1].becomeFirstResponder() }
        else { field.resignFirstResponder() }
        return true
    }

    @objc private func cancel() {
        fields[2].text = nil
        dismiss(animated: true)
    }

    @objc private func commit() {
        do {
            try save(fields[0].text ?? "", fields[1].text ?? "", fields[2].text ?? "")
            fields[2].text = nil
            dismiss(animated: true, completion: saved)
        } catch {
            problem.text = error.localizedDescription
            problem.isHidden = false
            view.endEditing(true)
            view.layoutIfNeeded()
            scroll.scrollRectToVisible(problem.convert(problem.bounds, to: scroll), animated: true)
            UIAccessibility.post(notification: .layoutChanged, argument: problem)
        }
    }
}
