// SPDX-License-Identifier: GPL-2.0-only
import UIKit

extension UIColor {
    convenience init(rgb: Int) {
        self.init(red: CGFloat(rgb >> 16 & 255) / 255, green: CGFloat(rgb >> 8 & 255) / 255,
                  blue: CGFloat(rgb & 255) / 255, alpha: 1)
    }
    static let paper = UIColor(rgb: 0x171b22)
    static let mint = UIColor(rgb: 0x78dfc3)
}

final class Terminal: UIView, UIKeyInput {
    var send: ([Any]) -> Void = { _ in }
    var control = false { didSet { controlChanged(control) } }
    var controlChanged: (Bool) -> Void = { _ in }
    var feedback: (String) -> Void = { _ in }
    var screen: Screen? {
        didSet {
            if oldValue?.active?.id != screen?.active?.id || screen?.copy != true ||
                oldValue?.columns != screen?.columns { selection = nil }
            accessibilityValue = screen?.copy == true ? screen?.text() : nil
            setNeedsDisplay()
        }
    }
    var pointSize: CGFloat = 13 {
        didSet { setNeedsLayout(); setNeedsDisplay() }
    }
    private var font: UIFont { .monospacedSystemFont(ofSize: pointSize, weight: .regular) }
    private var cell: CGFloat { ("M" as NSString).size(withAttributes: [.font: font]).width }
    private var line: CGFloat { ceil(font.lineHeight) + 2 }
    private let margin: CGFloat = 6
    private var geometry = CGSize.zero
    private var selection: ClosedRange<Int>? { didSet { setNeedsDisplay() } }
    private var anchor = 0
    override var canBecomeFirstResponder: Bool { true }
    var hasText: Bool { true }
    var autocorrectionType: UITextAutocorrectionType = .no
    var autocapitalizationType: UITextAutocapitalizationType = .none
    var smartQuotesType: UITextSmartQuotesType = .no
    var smartDashesType: UITextSmartDashesType = .no
    var smartInsertDeleteType: UITextSmartInsertDeleteType = .no
    var keyboardAppearance: UIKeyboardAppearance = .dark
    var returnKeyType: UIReturnKeyType = .send

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .paper
        isAccessibilityElement = true
        accessibilityLabel = "Workspace terminal"
        accessibilityIdentifier = "terminal"
        addGestureRecognizer(UITapGestureRecognizer(target: self, action: #selector(tap)))
        let drag = UIPanGestureRecognizer(target: self, action: #selector(scroll))
        let hold = UILongPressGestureRecognizer(target: self, action: #selector(selectText))
        drag.require(toFail: hold)
        addGestureRecognizer(drag)
        addGestureRecognizer(hold)
    }
    required init?(coder: NSCoder) { fatalError() }

    override func layoutSubviews() {
        super.layoutSubviews()
        resize()
    }

    func resize(force: Bool = false) {
        guard bounds.width > 2 * margin, bounds.height > 2 * margin else { return }
        let columns = min(1024, max(1, Int((bounds.width - 2 * margin) / cell)))
        let rows = min(512, max(1, Int((bounds.height - 2 * margin) / line)))
        let size = CGSize(width: columns, height: rows)
        if force || size != geometry {
            geometry = size
            send(["resize", rows, columns, bounds.width >= 600 && rows >= 12])
        }
    }

    private static let ansi = [0x191c22, 0xff7275, 0x8ad69c, 0xf7cb76, 0x7baaff, 0xc693ec,
                               0x65cbd2, 0xd5d9de, 0x858e99, 0xff9391, 0xa8eeb0, 0xffe49a,
                               0xa7c8ff, 0xe3b2fb, 0x9de3eb, 0xffffff]
    private func color(_ value: Int, _ fallback: UIColor) -> UIColor {
        if value == 0 { return fallback }
        if value >= 0x1000000 { return UIColor(rgb: value) }
        let n = value - 1
        if Self.ansi.indices.contains(n) { return UIColor(rgb: Self.ansi[n]) }
        if n >= 232 { return UIColor(rgb: (8 + 10 * (n - 232)) * 0x010101) }
        let levels = [0, 95, 135, 175, 215, 255], i = n - 16
        return UIColor(rgb: levels[i / 36] << 16 | levels[i / 6 % 6] << 8 | levels[i % 6])
    }

    override func draw(_ rect: CGRect) {
        guard let screen else { return }
        let regular = font, bold = UIFont.monospacedSystemFont(ofSize: pointSize, weight: .bold)
        let dx = cell, dy = line
        for (index, runs) in screen.rows.enumerated() {
            var col = 0
            let y = margin + CGFloat(index) * dy
            for run in runs {
                let fg = color(run.fg, UIColor(rgb: 0xdde4eb)), bg = color(run.bg, .paper)
                let inverse = run.style & 8 != 0
                let box = CGRect(x: margin + CGFloat(col) * dx, y: y,
                                 width: CGFloat(run.width) * dx, height: dy)
                (inverse ? fg : bg).setFill()
                UIRectFill(box)
                let ink = (inverse ? bg : fg).withAlphaComponent(run.style & 2 == 0 ? 1 : 0.65)
                if run.style & 65536 == 0 {
                    var attrs: [NSAttributedString.Key: Any] = [
                        .font: run.style & 1 == 0 ? regular : bold, .foregroundColor: ink,
                        .ligature: 0
                    ]
                    if run.style & 4 != 0 { attrs[.underlineStyle] = NSUnderlineStyle.single.rawValue }
                    if run.style & 131072 != 0 { attrs[.strikethroughStyle] = 1 }
                    if run.style & 256 != 0 { attrs[.obliqueness] = 0.2 }
                    (run.text as NSString).draw(at: CGPoint(x: box.minX, y: y + 1), withAttributes: attrs)
                }
                col += run.width
            }
            if let range = selection {
                let offset = index * screen.columns
                let a = max(0, range.lowerBound - offset), b = min(screen.columns, range.upperBound + 1 - offset)
                if a < b {
                    UIColor.systemBlue.withAlphaComponent(0.35).setFill()
                    UIRectFillUsingBlendMode(CGRect(x: margin + CGFloat(a) * dx, y: y,
                        width: CGFloat(b - a) * dx, height: dy), .normal)
                }
            }
        }
        if screen.cursorRow >= 0 {
            UIColor.mint.withAlphaComponent(0.6).setFill()
            UIRectFillUsingBlendMode(CGRect(x: margin + CGFloat(screen.cursorColumn) * dx,
                y: margin + CGFloat(screen.cursorRow) * dy, width: dx, height: dy), .normal)
        }
    }

    func insertText(_ text: String) {
        if control {
            control = false
            if let n = text.uppercased().utf8.first, (64...95).contains(n) {
                send(["key", String(UnicodeScalar(n - 64))]); return
            }
        }
        if text.count > 1 { pasteText(text) }
        else { send(["key", text == "\n" ? "\r" : text]) }
    }
    func deleteBackward() { send(["key", "\u{7f}"]) }
    override func paste(_ sender: Any?) {
        if let text = UIPasteboard.general.string { pasteText(text) }
    }
    private func pasteText(_ text: String) {
        guard !text.contains("\u{1b}"), !text.contains("\0") else {
            feedback("Paste contains terminal controls"); return
        }
        let message = ["key", "\u{1b}[200~" + text + "\u{1b}[201~"]
        guard let data = try? JSONSerialization.data(withJSONObject: message), data.count <= 65536 else {
            feedback("Use Import file for long text"); return
        }
        send(message)
    }
    private let keys = [UIKeyCommand.inputUpArrow: "A", UIKeyCommand.inputDownArrow: "B",
                        UIKeyCommand.inputRightArrow: "C", UIKeyCommand.inputLeftArrow: "D",
                        UIKeyCommand.inputEscape: "", "\t": "\t"]
    override var keyCommands: [UIKeyCommand]? {
        keys.keys.map { UIKeyCommand(input: $0, modifierFlags: [], action: #selector(special)) }
    }
    @objc private func special(_ command: UIKeyCommand) {
        guard let key = keys[command.input ?? ""] else { return }
        send(["key", key == "\t" ? key : key.isEmpty ? "\u{1b}" : "\u{1b}[" + key])
    }
    private func index(_ g: UIGestureRecognizer, _ s: Screen) -> Int {
        let point = g.location(in: self)
        let col = min(s.columns - 1, max(0, Int((point.x - margin) / cell)))
        let row = min(s.rows.count - 1, max(0, Int((point.y - margin) / line)))
        return row * s.columns + col
    }
    private func mouse(_ g: UIGestureRecognizer, _ button: Int, up: Bool = false) {
        guard let s = screen, s.mouse else { return }
        let n = index(g, s)
        send(["key", "\u{1b}[<\(button);\(n % s.columns + 1);\(n / s.columns + 1)" + (up ? "m" : "M")])
    }
    @objc private func tap(_ g: UITapGestureRecognizer) {
        mouse(g, 0); mouse(g, 0, up: true)
        becomeFirstResponder()
    }
    @objc private func scroll(_ g: UIPanGestureRecognizer) {
        let delta = g.translation(in: self).y, steps = Int(delta / line)
        if steps == 0 { return }
        for _ in 0..<abs(steps) { mouse(g, steps > 0 ? 64 : 65) }
        g.setTranslation(CGPoint(x: 0, y: delta - CGFloat(steps) * line), in: self)
    }
    @objc private func selectText(_ g: UILongPressGestureRecognizer) {
        guard let screen, screen.copy else { return }
        let n = index(g, screen)
        if g.state == .began { anchor = n }
        selection = min(anchor, n)...max(anchor, n)
        if g.state == .ended {
            UIPasteboard.general.string = screen.text(selection)
            feedback("Selection copied")
        }
        if g.state != .began && g.state != .changed { selection = nil }
    }
}
