import CryptoKit
import Foundation

/// Adobe revoked a certificate in October 2012 for everything signed after 10 July 2012 (security advisory APSA12-01).
/// macOS does not look at that date and also blocks the older programs signed with it, as malware. The files listed here
/// were signed by Adobe between September 2011 and March 2012 and are known by their contents. No other file is touched.
enum Revoked {
    private static let installer = [
        "payloads/AdobeHelp/InstallAdobeHelp": "7526241761f952e1d744c6d0783af6c6cc45eb3eba74bd64bb2271012af2a8ba",
    ]

    /// Flash makes Windows projectors from these. Only Windows could take their signature off.
    private static let windows = [
        "Players/FlashPlayer.exe": "367f4eb201408cdd8cdbad7a3cf78423fd5db85ebb7257334c36779fad0c2fa4",
        "Players/Release/FlashPlayer.exe": "367f4eb201408cdd8cdbad7a3cf78423fd5db85ebb7257334c36779fad0c2fa4",
        "Players/Debug/FlashPlayerDebugger.exe": "9cdd2f9f880641ced00c2ade8156e1a5476db258d6b5d2a4a411e6aaddd3139d",
    ]

    /// Setups ask for their disc when a program is missing, so an empty script takes its place.
    static func leaveOut(in folder: URL) throws -> [String] {
        try (installer.keys.sorted() + windows.keys.sorted()).filter { path in
            let file = folder.appendingPathComponent(path)
            guard let found = hash(of: file), found == installer[path] ?? windows[path] else { return false }
            try FileManager.default.removeItem(at: file)
            if windows[path] != nil { return true }
            try Data("#!/bin/sh\nexit 0\n".utf8).write(to: file)
            try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: file.path)
            return true
        }.map { ($0 as NSString).lastPathComponent }
    }

    /// 32Silicon loads the libraries itself, and macOS needs no signature on programs for Intel, so all work without one. codesign would clear a whole framework in
    /// place, so it gets a copy of the library alone.
    static func removeSignatures(in bundle: URL) throws -> Int {
        let fileManager = FileManager.default
        let copy = fileManager.temporaryDirectory.appendingPathComponent("32silicon-unsigned-\(UUID().uuidString)")
        defer { try? fileManager.removeItem(at: copy) }
        return try flash.split(separator: "\n").filter { line in
            let entry = line.trimmingCharacters(in: .whitespaces).split(separator: " ", maxSplits: 1).map(String.init)
            let file = bundle.appendingPathComponent(entry[1])
            guard hash(of: file) == entry[0] else { return false }
            try fileManager.copyItem(at: file, to: copy)
            let result = Shell.run("/usr/bin/codesign", ["--remove-signature", copy.path])
            guard result.succeeded else { throw ToolError("Could not remove the signature of \(file.lastPathComponent): \(result.output)") }
            try fileManager.removeItem(at: file)
            try fileManager.moveItem(at: copy, to: file)
            return true
        }.count
    }

    private static func hash(of file: URL) -> String? {
        guard let data = try? Data(contentsOf: file, options: .mappedIfSafe) else { return nil }
        return SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    /// Adobe Flash Professional CS6, 12.0.0.481
    private static let flash = """
        1af17add3fcaa9ed4b17a0ff472314c6b294a1b45b9db1f376171a42b75a0027 Contents/Frameworks/adbeape.framework/Versions/A/adbeape
        392fd511f81c373dea597faf5e6a1cf1f3c8d3977f5d84895962020ae82dbde3 Contents/Frameworks/adobe_caps.framework/Versions/A/adobe_caps
        8ffb3c6217932aa6d7ee6c4b32e36cc8289d7609e0602d969830e17e26017697 Contents/Frameworks/AdobeACE.framework/Versions/A/AdobeACE
        72cf7ac1a6abfb74ae21b1e1dcc89e657ecd731ae9224f044444c7f0d3005015 Contents/Frameworks/AdobeAGM.framework/Versions/A/AdobeAGM
        318d7ed6858a0c03be0ef28e7880bdffd10c78b631e84b0951d364d77db471af Contents/Frameworks/AdobeARE.framework/Versions/A/AdobeARE
        3e3c5d560ff8d2b74c67b502c27e29158d1f44c294968d8fcbae3609a43c3726 Contents/Frameworks/AdobeAXE16SharedExpat.framework/Versions/A/AdobeAXE16SharedExpat
        fdc97e2f239298a5ad12d40e920f91d8a3e2bd16cd16519abd5c04e64f1b5ec8 Contents/Frameworks/AdobeAXE8SharedExpat.framework/Versions/A/AdobeAXE8SharedExpat
        8a556079f64583a588ad243dffa36aa34a5a753de649693c91a4c730f640af16 Contents/Frameworks/AdobeAXEDOMCore.framework/Versions/A/AdobeAXEDOMCore
        ab6180a174abecf5613d3aaa81efe0b78593b1ebb7c8d90075e82af911c5f66e Contents/Frameworks/AdobeBIB.framework/Versions/A/AdobeBIB
        3b69975649f718f74befd82d77c5777c32aa635ea21e11f429f26ae5e93ec518 Contents/Frameworks/AdobeBIBUtils.framework/Versions/A/AdobeBIBUtils
        d3ff900eda68eb2cbba636b5c0430e5f89d95c3022ca5ce07dd265eeef165bb3 Contents/Frameworks/AdobeCoolType.framework/Versions/A/AdobeCoolType
        b61779051a5b12fbbc061a986dabb40bf1930c03a8d0f96e0155284e361004d1 Contents/Frameworks/AdobeExtendScript.framework/Versions/A/AdobeExtendScript
        86d68a055ac260ccbfb54fa74942cce35db4ea018cdb1ae39ab0282c9e28b10f Contents/Frameworks/AdobeJP2K.framework/Versions/A/AdobeJP2K
        1f4e4a8007458dd50fc1c16ccaf7826103a39f624dbc16c0086cc24759f17328 Contents/Frameworks/AdobeLinguistic.framework/Versions/3/AdobeLinguistic
        0e039336d9b1b34bba7d1cfe8a0540e5d14d212486826febd269c37b1f3511e0 Contents/Frameworks/AdobeMPS.framework/Versions/A/AdobeMPS
        e797a3bd3ffa2ae958993f84cec961ba98c1d0a0f466dfea0d1141d6844e7ff6 Contents/Frameworks/AdobePDFL.framework/Versions/A/AdobePDFL
        35bf31059227f9a01a7a0c8ce2a3178d1c30624d6ced28d24442971b7093db6c Contents/Frameworks/AdobePDFPort.framework/Versions/A/AdobePDFPort
        600aa1dc534e29f7ff871e4e9e3f0883ada237f5710c12334a54a787955f5fbd Contents/Frameworks/AdobePSL.framework/Versions/A/AdobePSL
        dfd45de1cd9c84e99171f58b9de59c7269e8688decf98d744ad7453d70d8ef7b Contents/Frameworks/AdobeScCore.framework/Versions/A/AdobeScCore
        5fd8dfc5f7feb932bfbbd5c99fbfd141ed4c6ef57c44e7754399f6e9cdb3c91d Contents/Frameworks/AdobeSFL.framework/Versions/A/AdobeSFL
        e55f440d8fc1283dc46207f4a70c95e4f84a5eab3533dad5de9e5ee5b6c8772c Contents/Frameworks/AdobeXMP.framework/Versions/A/AdobeXMP
        45a4b60caa17c77faab7fd4be1ef1b2f255b0f7ea4cf7ac1766b47fe4ec8f420 Contents/Frameworks/AdobeXMPFiles.framework/Versions/A/AdobeXMPFiles
        64a490eb9c23b8ed598208c7722cf78b26c5a620df781c73ca8eca67ae6dd009 Contents/Frameworks/aflame.framework/Versions/A/aflame
        a828e2fd0349582a5c7886c6d61c67e38c3b2dde20dd200ee3335ce3da08129a Contents/Frameworks/aflamingo.framework/Versions/A/aflamingo
        a09aa28b81f84d8dcaa602091e1ddb58651207faacac2a798bfe3f581ecfd019 Contents/Frameworks/ahclient.framework/Versions/A/ahclient
        a991f8b4d3b059f29ebea512541a7b8a84a175f3e1cca9fb7233290f6a6fab78 Contents/Frameworks/AILib.framework/Illustrator/Additional/Plug-ins/Illustrator Filters/mmxcore.plugin/Contents/MacOS/MMXCore
        2fa0a3409445b0edd312e33776d24294bd2f3e2fb451e25bec3548fb3482ff7b Contents/Frameworks/AILib.framework/Illustrator/Additional/Plug-ins/Illustrator Filters/multiprocessor support.plugin/Contents/MacOS/MultiProcessor Support
        7fab6fea35e8fe5469c8415eb0122435f31387389cdcf34d513b8b98c7044da1 Contents/Frameworks/amtlib.framework/Versions/A/amtlib
        9b8e88861ae7774e5e0ea014e39c76ca781a4578a24331609d0ba5c5574a8670 Contents/Frameworks/FileInfo.framework/Versions/A/FileInfo
        f827d29eb8af74cccea3b17d67009f7abfc7a9b2df1c55f19e17080574905d49 Contents/Frameworks/ICUConverter.framework/Versions/4.0/libicucnv.40.0.dylib
        51483eba86a6803fb1633975e850974661e9af5103af841daca4c590cb5fdabf Contents/Frameworks/ICUData.framework/Versions/4.0/libicudata.40.0.dylib
        10449b282bba27d2f55de20789d44cb2ee17df696c0bc0bdad113cec859678fd Contents/Frameworks/ICUInternationalization.framework/Versions/4.0/libicui18n.40.0.dylib
        5bdf6e576cd1232bb8db98f2344bee41b67e58737f7da1039e3a302141a16e0a Contents/Frameworks/ICUUnicode.framework/Versions/4.0/libicuuc.40.0.dylib
        7ad0543087504f5d1d413b72d2e42785209fa785a3529bbc4cab24ae1d1c670c Contents/Frameworks/PlugPlug.framework/Versions/A/PlugPlug
        eab1329f2a69a3bb96e15d124af89a3e5da17ba4e5a3bb2336c2915fce7deee4 Contents/Frameworks/UpdaterNotifications.framework/Versions/A/UpdaterNotifications
        2ce7ff92936dbbbb7f9bd4c5b8547f947f7901cdb93c9525c8d58d35515c6e54 Contents/Frameworks/WRServices.framework/Versions/A/WRServices
        e472ffb6fb34a6085ae0d0e16ea82c0da3660738ebc4fec4770521d1e1f7fcc9 ../Players/Flash Player.app/Contents/MacOS/Flash Player
        e472ffb6fb34a6085ae0d0e16ea82c0da3660738ebc4fec4770521d1e1f7fcc9 ../Players/Release/Flash Player.app/Contents/MacOS/Flash Player
        cc46c769bb5fe97099a5159f6afa44e35941994171e0d1acc6e765b1579c5e80 ../Players/Debug/Flash Player Debugger.app/Contents/MacOS/Flash Player Debugger
        """
}
