import AppKit
import SwiftUI

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuItemValidation {
    static let title = "32Silicon"
    private let apps = AppsModel()
    private let steam = SteamModel()
    private let installers = InstallersModel()
    private let settings = SettingsModel()
    private lazy var made = SteamModel.ofMadeApps(shelf: apps.shelf)
    private let releases = ReleaseModel()
    private var window: NSWindow?

    func applicationDidFinishLaunching(_ notification: Notification) {
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 900, height: 680),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
                              backing: .buffered, defer: false)
        window.title = Self.title
        window.titleVisibility = .hidden
        window.titlebarAppearsTransparent = true
        window.appearance = NSAppearance(named: .darkAqua)
        window.backgroundColor = .black
        window.contentMinSize = NSSize(width: 820, height: 600)
        window.contentView = NSHostingView(rootView: RootView(apps: apps, steam: steam, installers: installers, settings: settings,
                                                                 made: made, releases: releases))
        window.center()
        window.setFrameAutosaveName("Stage")
        window.makeKeyAndOrderFront(nil)
        self.window = window
        NSApp.activate(ignoringOtherApps: true)
        steam.lookForOutdated { SteamLibrary.scan(disks: false) }
        made.rescan()
        releases.look()
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    func applicationWillTerminate(_ notification: Notification) {
        apps.clear()
        installers.clear()
    }

    @objc func checkForUpdates(_ sender: Any?) {
        window?.makeKeyAndOrderFront(nil)
        releases.show(askingAgain: true)
    }

    @objc func find(_ sender: Any?) { SearchField.shown?.begin() }

    func validateMenuItem(_ item: NSMenuItem) -> Bool {
        item.action != #selector(find(_:)) || SearchField.shown?.window != nil && window?.attachedSheet == nil
    }

    @objc func saveDiagnostics(_ sender: Any?) {
        Diagnostics.saveInteractively()
    }

    func application(_ sender: NSApplication, openFile filename: String) -> Bool {
        apps.load(URL(fileURLWithPath: filename))
        return true
    }

    static func mainMenu() -> NSMenu {
        let main = NSMenu()
        let app = NSMenu(title: title)
        app.addItem(withTitle: "About \(title)", action: #selector(NSApplication.orderFrontStandardAboutPanel(_:)), keyEquivalent: "")
        app.addItem(withTitle: "Check for Updates…", action: #selector(AppDelegate.checkForUpdates(_:)), keyEquivalent: "")
        app.addItem(withTitle: "Save Diagnostics…", action: #selector(AppDelegate.saveDiagnostics(_:)), keyEquivalent: "")
        app.addItem(.separator())
        app.addItem(withTitle: "Hide \(title)", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        app.addItem(withTitle: "Hide Others", action: #selector(NSApplication.hideOtherApplications(_:)), keyEquivalent: "h")
            .keyEquivalentModifierMask = [.command, .option]
        app.addItem(withTitle: "Show All", action: #selector(NSApplication.unhideAllApplications(_:)), keyEquivalent: "")
        app.addItem(.separator())
        app.addItem(withTitle: "Quit \(title)", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        main.addItem(submenu(app))

        let edit = NSMenu(title: "Edit")
        edit.addItem(withTitle: "Cut", action: #selector(NSText.cut(_:)), keyEquivalent: "x")
        edit.addItem(withTitle: "Copy", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
        edit.addItem(withTitle: "Paste", action: #selector(NSText.paste(_:)), keyEquivalent: "v")
        edit.addItem(withTitle: "Select All", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
        edit.addItem(.separator())
        edit.addItem(withTitle: "Find…", action: #selector(AppDelegate.find(_:)), keyEquivalent: "f")
        main.addItem(submenu(edit))

        let windows = NSMenu(title: "Window")
        windows.addItem(withTitle: "Minimize", action: #selector(NSWindow.performMiniaturize(_:)), keyEquivalent: "m")
        windows.addItem(withTitle: "Zoom", action: #selector(NSWindow.performZoom(_:)), keyEquivalent: "")
        windows.addItem(withTitle: "Close", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")
        main.addItem(submenu(windows))
        NSApp.windowsMenu = windows
        return main
    }

    private static func submenu(_ menu: NSMenu) -> NSMenuItem {
        let item = NSMenuItem(title: menu.title, action: nil, keyEquivalent: "")
        item.submenu = menu
        return item
    }
}

if let status = CommandLineTool.run(Array(CommandLine.arguments.dropFirst())) {
    exit(status)
}

let application = NSApplication.shared
let delegate = AppDelegate()
application.delegate = delegate
application.setActivationPolicy(.regular)
application.mainMenu = AppDelegate.mainMenu()
application.run()
