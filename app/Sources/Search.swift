import AppKit
import SwiftUI

/// Names as the search compares them: case, accents, width and punctuation don't count.
struct SearchText: Equatable {
    private let spaced: [UInt8], joined: [UInt8], starts: [Int] // the same words, and where each one starts without the spaces

    init(_ names: [String]) {
        var spaced: [UInt8] = [], joined: [UInt8] = [], starts: [Int] = []
        var seen = Set<[[UInt8]]>()
        for words in names.map(SearchText.words) where seen.insert(words).inserted {
            for word in words {
                starts.append(joined.count)
                joined += word
                spaced += word + [32]
            }
            joined.append(0)
        }
        (self.spaced, self.joined, self.starts) = (spaced, joined, starts)
    }

    fileprivate static func words(_ text: String) -> [[UInt8]] {
        var plain = String.UnicodeScalarView()
        for letter in text.replacingOccurrences(of: "&", with: " and ").unicodeScalars {
            if CharacterSet.alphanumerics.contains(letter) { plain.append(letter) } else if !"'’‘ʼ`´".unicodeScalars.contains(letter) { plain.append(" ") }
        }
        var folded = String(plain).precomposedStringWithCompatibilityMapping
            .folding(options: [.caseInsensitive, .diacriticInsensitive, .widthInsensitive], locale: nil)
        for transform in [StringTransform("Latin-ASCII"), .hiraganaToKatakana] { folded = folded.applyingTransform(transform, reverse: false) ?? folded }
        return folded.split(separator: " ").map { Array($0.utf8) }
    }

    /// A word is found inside another, and also over the end of one: "halflife" finds Half-Life.
    fileprivate func has(_ word: [UInt8]) -> Bool {
        if memmem(spaced, spaced.count, word, word.count) != nil { return true }
        return joined.withUnsafeBufferPointer { all in
            starts.contains { $0 + word.count <= all.count && memcmp(all.baseAddress! + $0, word, word.count) == 0 }
        }
    }
}

struct SearchQuery: Equatable {
    let text: String
    private let words: [[UInt8]]

    init(_ text: String = "") {
        self.text = text.trimmingCharacters(in: .whitespacesAndNewlines)
        words = SearchText.words(text)
    }

    var isEmpty: Bool { words.isEmpty }
    func finds(_ names: SearchText) -> Bool { words.allSatisfy(names.has) }
}

/// The search of one page. The carousel hears of each letter at once; only the list goes through SwiftUI.
final class ShelfSearch: ObservableObject {
    let kind: String // "games" or "apps"
    @Published private(set) var query = SearchQuery()
    var before: String? // the box in the middle when the search began
    weak var stage: FlowStage?
    fileprivate weak var field: SearchField?
    private var known: [SearchText] = [], found = 0
    private var announcement: DispatchWorkItem?
    static var announce: (String) -> Void = { text in
        NSAccessibility.post(element: NSApp.mainWindow.map { $0 as Any } ?? NSApp as Any, notification: .announcementRequested,
                             userInfo: [.announcement: text, .priority: NSAccessibilityPriorityLevel.high.rawValue])
    }

    init(_ kind: String) { self.kind = kind }

    var nothing: String { "No \(kind) match “\(query.text.count > 40 ? query.text.prefix(40) + "…" : query.text[...])”." }

    func filter<Item>(_ all: [Item], by names: (Item) -> SearchText) -> [Item] {
        known = all.map(names)
        let left = query.isEmpty ? all : zip(all, known).compactMap { query.finds($1) ? $0 : nil }
        found = left.count
        return left
    }

    var isInVain: Bool { !query.isEmpty && found == 0 }

    fileprivate func finds(_ text: String) -> Bool { known.contains(where: SearchQuery(text).finds) }

    func look(for text: String) {
        let new = SearchQuery(text)
        guard new != query else { return }
        query = new
        stage?.searchChanged()
        announcement?.cancel()
        guard !new.isEmpty else { return }
        let next = DispatchWorkItem { [weak self] in
            guard let self = self else { return }
            Self.announce(self.found == 0 ? self.nothing : self.found == 1 ? "1 \(self.kind.dropLast()) matches." : "\(self.found) \(self.kind) match.")
        }
        announcement = next
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.6, execute: next)
    }

    func clear() {
        field?.stringValue = ""
        look(for: "")
    }
}

final class SearchField: NSSearchField, NSSearchFieldDelegate {
    private(set) static weak var shown: SearchField?
    private let search: ShelfSearch

    init(_ search: ShelfSearch) {
        self.search = search
        super.init(frame: .zero)
        stringValue = search.query.text
        placeholderString = "Search \(search.kind)"
        setAccessibilityLabel("Search \(search.kind)")
        sendsSearchStringImmediately = true
        delegate = self
        target = self
        action = #selector(typed)
        search.field = self
    }

    required init?(coder: NSCoder) { nil }

    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        if window != nil { Self.shown = self }
    }

    func begin() {
        window?.makeFirstResponder(self)
        currentEditor()?.selectAll(nil)
    }

    func controlTextDidChange(_ notification: Notification) { typed() }

    @objc func typed() {
        guard let editor = currentEditor() as? NSTextView, editor.hasMarkedText() else { return search.look(for: stringValue) }
        // While a word is being composed, as in Japanese, it only counts if something has it.
        let done = (stringValue as NSString).replacingCharacters(in: editor.markedRange(), with: "")
        search.look(for: search.finds(stringValue) ? stringValue : done)
    }

    func control(_ control: NSControl, textView: NSTextView, doCommandBy command: Selector) -> Bool {
        switch command {
        case #selector(NSResponder.cancelOperation(_:)) where !stringValue.isEmpty: search.clear()
        case #selector(NSResponder.cancelOperation(_:)), #selector(NSResponder.insertNewline(_:)), #selector(NSResponder.moveDown(_:)):
            window?.makeFirstResponder(search.stage)
        default: return false
        }
        return true
    }
}

struct SearchBar: NSViewRepresentable {
    let search: ShelfSearch

    func makeNSView(context: Context) -> SearchField { SearchField(search) }
    func updateNSView(_ field: SearchField, context: Context) {}
}
