import AppKit
import SwiftUI

/// The notes of the newest release, and the button that gets it
struct ReleaseSheet: View {
    @ObservedObject var model: ReleaseModel
    let isBusy: Bool

    private var title: String {
        if let newer = model.newer { return "32Silicon \(newer) is out" }
        if model.release != nil { return "32Silicon is up to date" }
        return model.step == .asking ? "Looking for a new version…" : "New versions of 32Silicon"
    }

    private var line: String {
        let current = Version.current?.description ?? ""
        if model.newer != nil { return "You have version \(current). Your games and apps stay as they are until you press Update All in the new one." }
        return model.release != nil ? "Version \(current) is the newest one." : "You have version \(current)."
    }

    private var failure: String? {
        if case .failed(let reason) = model.step { return reason }
        return nil
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 14) {
                Image(nsImage: NSApp.applicationIconImage).resizable().frame(width: 56, height: 56)
                VStack(alignment: .leading, spacing: 4) {
                    Text(title).font(.system(size: 19, weight: .bold))
                    Text(line).foregroundColor(.secondary).fixedSize(horizontal: false, vertical: true)
                }
                Spacer(minLength: 0)
            }
            if let release = model.release {
                NotesView(notes: release.notes)
                    .background(RoundedRectangle(cornerRadius: 10).fill(Color.gray.opacity(0.12)))
            } else {
                HStack { if model.step == .asking { CompatSpinner() } }
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
            if let failure = failure {
                CompatLabel(failure, systemImage: "exclamationmark.triangle.fill")
                    .foregroundColor(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
            buttons
        }
        .padding(20)
        .frame(width: 620, height: 520)
    }

    private var buttons: some View {
        HStack(spacing: 10) {
            switch model.step {
            case .loading(let got):
                progress(got)
                Button("Cancel") { model.cancel() }
            case .installing, .installed:
                CompatSpinner()
                Text("Replacing 32Silicon…").foregroundColor(.secondary)
                Spacer()
            default:
                Button("Show on GitHub") { model.open() }
                Spacer()
                if isBusy, model.newer != nil { Text("32Silicon is still working.").foregroundColor(.secondary) }
                if model.release == nil, failure != nil { Button("Try Again") { model.check() } }
                Button(model.newer == nil ? "Done" : "Not Now") { model.isShown = false }
                if model.newer != nil {
                    Button("Update and Reopen") { model.update() }
                        .disabled(isBusy || model.isWorking)
                        .compatProminent()
                }
            }
        }
        .frame(height: 30)
    }

    private func progress(_ got: Int64) -> some View {
        let size = model.release?.archive?.size ?? 1, part = CGFloat(got) / CGFloat(size)
        let megabytes = { (bytes: Int64) in String(format: "%.1f", Double(bytes) / 1e6) }
        return HStack(spacing: 12) {
            GeometryReader { room in
                Capsule().fill(Color.gray.opacity(0.3))
                Capsule().fill(Color.accentColor).frame(width: max(6, room.size.width * part))
            }
            .frame(height: 6)
            Text("\(megabytes(got)) of \(megabytes(size)) MB").foregroundColor(.secondary).fixedSize()
        }
        .accessibilityElement(children: .ignore)
        .compatAccessibilityLabel("Downloading, \(Int(part * 100)) percent")
    }
}

struct NotesView: NSViewRepresentable {
    let notes: String

    func makeNSView(context: Context) -> NSScrollView {
        let scroll = NSTextView.scrollableTextView()
        scroll.drawsBackground = false
        let text = scroll.documentView as? NSTextView
        text?.isEditable = false
        text?.drawsBackground = false
        text?.textContainerInset = NSSize(width: 10, height: 12)
        text?.linkTextAttributes = [.foregroundColor: NSColor.controlAccentColor, .cursor: NSCursor.pointingHand]
        return scroll
    }

    func updateNSView(_ scroll: NSScrollView, context: Context) {
        guard let text = scroll.documentView as? NSTextView, context.coordinator.shown != notes else { return }
        context.coordinator.shown = notes
        text.textStorage?.setAttributedString(Notes.text(notes))
        text.scroll(.zero)
    }

    final class Coordinator { var shown: String? }
    func makeCoordinator() -> Coordinator { Coordinator() }
}

/// Shows the Markdown that release notes use: headings, lists, code, bold text and links. The part about installing by hand is left out.
enum Notes {
    static func text(_ markdown: String) -> NSAttributedString {
        let whole = NSMutableAttributedString()
        var isCode = false, isLeftOut = false
        for line in markdown.replacingOccurrences(of: "\r\n", with: "\n").components(separatedBy: "\n") {
            let plain = line.trimmingCharacters(in: .whitespaces)
            if plain.hasPrefix("```") {
                isCode.toggle()
                continue
            }
            let heading = isCode ? nil : heading(plain)
            if let heading = heading { isLeftOut = heading.lowercased() == "install" }
            if isLeftOut || plain.isEmpty && !isCode || plain.hasPrefix("<") && plain.hasSuffix(">") { continue }
            let style = NSMutableParagraphStyle()
            style.paragraphSpacing = 6
            style.lineSpacing = 1.5
            if isCode {
                add(line, .monospacedSystemFont(ofSize: 11.5, weight: .regular), style, to: whole)
            } else if let heading = heading {
                style.paragraphSpacingBefore = whole.length == 0 ? 0 : 10
                add(heading, .systemFont(ofSize: 15, weight: .bold), style, to: whole)
            } else if let mark = ["- ", "* "].first(where: plain.hasPrefix) {
                let depth = CGFloat(line.prefix { $0 == " " }.count / 2) * 16
                style.firstLineHeadIndent = depth
                style.headIndent = depth + 14
                style.tabStops = [NSTextTab(textAlignment: .left, location: depth + 14)]
                add("•\t" + plain.dropFirst(mark.count), .systemFont(ofSize: 13), style, to: whole)
            } else {
                add(plain, .systemFont(ofSize: 13), style, to: whole)
            }
        }
        return whole
    }

    private static func heading(_ line: String) -> String? {
        if line.hasPrefix("#") { return line.drop { $0 == "#" }.trimmingCharacters(in: .whitespaces) }
        guard line.count > 4, line.hasPrefix("**"), line.hasSuffix("**"), case let inside = line.dropFirst(2).dropLast(2), !inside.contains("**") else { return nil }
        return String(inside)
    }

    private static let marks = try! NSRegularExpression(pattern: #"\*\*(.+?)\*\*|`([^`]+)`|\[([^\]]+)\]\((https://[^)\s]+)\)|(https://[^\s)>\]]+[^\s)>\].,;:!?])"#)

    private static func add(_ line: String, _ font: NSFont, _ style: NSParagraphStyle, to whole: NSMutableAttributedString) {
        if whole.length > 0 { whole.append(NSAttributedString(string: "\n")) }
        let start = whole.length
        inline(line, font, to: whole)
        whole.addAttribute(.paragraphStyle, value: style, range: NSRange(location: start, length: whole.length - start))
    }

    private static func inline(_ line: String, _ font: NSFont, to whole: NSMutableAttributedString) {
        let text = line as NSString
        let write = { (text: String, font: NSFont, link: String?) in
            var attributes: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: NSColor.labelColor]
            if let link = link.flatMap({ URL(string: $0) }) { attributes[.link] = link }
            whole.append(NSAttributedString(string: text, attributes: attributes))
        }
        let isCode = font.isFixedPitch
        var end = 0
        for found in isCode ? [] : marks.matches(in: line, range: NSRange(location: 0, length: text.length)) {
            let part = { (index: Int) in found.range(at: index).location == NSNotFound ? nil : text.substring(with: found.range(at: index)) }
            write(text.substring(with: NSRange(location: end, length: found.range.location - end)), font, nil)
            if let bold = part(1) {
                inline(bold, .systemFont(ofSize: font.pointSize, weight: .bold), to: whole)
            } else if let code = part(2) {
                write(code, .monospacedSystemFont(ofSize: font.pointSize - 1, weight: .regular), nil)
            } else if let name = part(3) {
                write(name, font, part(4))
            } else {
                write(part(5) ?? "", font, part(5))
            }
            end = NSMaxRange(found.range)
        }
        write(text.substring(from: end), font, nil)
    }
}
