import Foundation
import IOKit

// MARK: - Sidebar Navigation

enum LauncherSection: String, CaseIterable, Identifiable {
    case play = "Play"
    case online = "Online (RyuNET)"
    case graphics = "Display & Graphics"
    case patches = "Effects & Patches"
    case controls = "Controls"
    case saves = "Save Data"
    case dlc = "DLC & Add-Ons"
    case engine = "Mac Port & Build"
    case logs = "Console Log"

    var id: String { rawValue }

    var symbolName: String {
        switch self {
        case .play: return "flag.checkered.2.crossed"
        case .online: return "globe"
        case .graphics: return "sparkles.tv"
        case .patches: return "slider.horizontal.3"
        case .controls: return "gamecontroller.fill"
        case .saves: return "externaldrive.fill.badge.timemachine"
        case .dlc: return "shippingbox.fill"
        case .engine: return "cpu.fill"
        case .logs: return "terminal.fill"
        }
    }
}

// MARK: - RyuNET Online Multiplayer

enum OnlineInventoryMode: String, CaseIterable, Identifiable, Sendable {
    case server = "server"
    case save = "save"

    var id: String { rawValue }

    var title: String {
        switch self {
        case .server: return "Server (RyuNET Pit Stop & Wumpa Coins)"
        case .save: return "Local Save (Offline Unlocks)"
        }
    }
}

nonisolated enum OnlineNicknameValidator {
    static let defaultServer = "octr.ryu7w7.xyz"
    static let defaultHTTPPort = "8080"
    static let reservedNames: Set<String> = ["ryupc", "ryunet", "player", "jugador", "guest"]

    struct ValidationResult: Sendable {
        let isValid: Bool
        let message: String
    }

    static func validate(_ raw: String) -> ValidationResult {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.isEmpty {
            return ValidationResult(isValid: false, message: "Choose a unique nickname (3–16 characters) before playing online.")
        }
        if trimmed.count < 3 || trimmed.count > 16 {
            return ValidationResult(isValid: false, message: "Nickname must be between 3 and 16 characters.")
        }
        let allowed = trimmed.unicodeScalars.allSatisfy { scalar in
            (scalar.value >= 0x30 && scalar.value <= 0x39)
                || (scalar.value >= 0x41 && scalar.value <= 0x5A)
                || (scalar.value >= 0x61 && scalar.value <= 0x7A)
                || scalar == "_" || scalar == "-"
        }
        if !allowed {
            return ValidationResult(isValid: false, message: "Use only ASCII letters, digits, '_' or '-'.")
        }
        if reservedNames.contains(trimmed.lowercased()) {
            return ValidationResult(isValid: false, message: "'\(trimmed)' is a reserved placeholder name — pick your own unique nickname.")
        }
        return ValidationResult(isValid: true, message: "Valid RyuNET nickname.")
    }
}

enum OnlineNicknameAvailability: Equatable, Sendable {
    case unchecked
    case checking
    case free(host: String)
    case yours(host: String, linked: Bool, discord: String, keySwitched: Bool)
    case taken(host: String, linked: Bool, discordAvailable: Bool, steamAvailable: Bool)
    case reserved(host: String)
    case invalid(host: String)
    case banned(host: String, reason: String)
    case unreachable(host: String, error: String)

    var blocksOnlineLaunch: Bool {
        switch self {
        case .taken, .reserved, .invalid, .banned:
            return true
        default:
            return false
        }
    }

    var isHealthy: Bool {
        switch self {
        case .free, .yours:
            return true
        default:
            return false
        }
    }

    var isSignedInAccount: Bool {
        if case .yours(_, let linked, _, _) = self {
            return linked
        }
        return false
    }

    var linkedDiscordName: String {
        if case .yours(_, _, let discord, _) = self {
            return discord
        }
        return ""
    }
}

enum RyuNetPortalPage: String, CaseIterable, Identifiable, Sendable {
    case home
    case account
    case publicProfile
    case records
    case ranked
    case clans
    case status

    var id: String { rawValue }
}

nonisolated enum RyuNetPortal {
    static func cleanHost(_ rawHost: String) -> String {
        var host = rawHost.trimmingCharacters(in: .whitespacesAndNewlines)
        if let schemeRange = host.range(of: "://") {
            host = String(host[schemeRange.upperBound...])
        }
        if let slash = host.firstIndex(of: "/") {
            host = String(host[..<slash])
        }
        if !host.hasPrefix("["), let colon = host.firstIndex(of: ":") {
            let portPart = String(host[host.index(after: colon)...])
            if !portPart.isEmpty && portPart.allSatisfy(\.isNumber) {
                host = String(host[..<colon])
            }
        }
        return host.isEmpty ? OnlineNicknameValidator.defaultServer : host
    }

    static func isBareIPAddress(_ host: String) -> Bool {
        !host.isEmpty && host.allSatisfy { $0.isNumber || $0 == "." || $0 == ":" }
    }

    static func baseWebURLString(for rawHost: String) -> String {
        let host = cleanHost(rawHost)
        if isBareIPAddress(host) {
            return "http://\(host):8094"
        }
        return "https://\(host)"
    }

    static func url(for page: RyuNetPortalPage, rawHost: String, nickname: String = "") -> URL? {
        let base = baseWebURLString(for: rawHost)
        let suffix: String
        switch page {
        case .home:
            suffix = "/"
        case .account:
            suffix = "/cuenta/"
        case .publicProfile:
            let cleaned = nickname.trimmingCharacters(in: .whitespacesAndNewlines)
            if cleaned.isEmpty {
                suffix = "/cuenta/"
            } else {
                let encoded = cleaned.addingPercentEncoding(withAllowedCharacters: .urlPathAllowed) ?? cleaned
                suffix = "/perfil/\(encoded)"
            }
        case .records:
            suffix = "/records/"
        case .ranked:
            suffix = "/ranked/"
        case .clans:
            suffix = "/clanes/"
        case .status:
            suffix = "/estado/"
        }
        return URL(string: base + suffix)
    }
}

nonisolated struct OnlineServerAnnouncement: Equatable, Sendable {
    let id: String
    let text: String
    let level: String
    let expiresIn: Int
}

nonisolated struct CloudSaveVersion: Identifiable, Equatable, Sendable {
    let id: Int
    let title: String
    let size: Int64
    let created: Int64
    let source: String

    var formattedSize: String {
        size.formatted(.byteCount(style: .file))
    }

    var regionLabel: String {
        switch title {
        case CTRConstants.europeTitleID: return "EU (\(title))"
        case CTRConstants.americasTitleID: return "USA (\(title))"
        default: return title
        }
    }

    var formattedDate: String {
        guard created > 0 else { return "Unknown date" }
        let date = Date(timeIntervalSince1970: TimeInterval(created))
        return date.formatted(date: .abbreviated, time: .shortened)
    }
}

// MARK: - OCTR Online Events, Built-in Content Pack & Custom Tracks

enum SeasonThemeChoice: String, CaseIterable, Identifiable, Sendable {
    case `default` = "default"
    case halloween = "halloween"
    case golden = "golden"
    case christmas = "christmas"

    var id: String { rawValue }

    var title: String {
        switch self {
        case .default: return "Default (Standard)"
        case .halloween: return "Halloween (Spooky Ghosts)"
        case .golden: return "Golden Wumpa"
        case .christmas: return "Christmas (Winter Event + Golden Wumpa)"
        }
    }

    static func displayName(for raw: String) -> String {
        switch raw.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() {
        case "halloween": return "Halloween (Spooky Ghosts)"
        case "golden": return "Golden Wumpa"
        case "christmas": return "Christmas (Winter Event)"
        case "default", "": return "Default (Standard)"
        default: return raw.capitalized
        }
    }
}

enum TitleThemeChoice: String, CaseIterable, Identifiable, Sendable {
    case auto = ""
    case christmas = "christmas"
    case off = "off"

    var id: String { rawValue.isEmpty ? "auto" : rawValue }

    var title: String {
        switch self {
        case .auto: return "Automatic (Follow Server Event)"
        case .christmas: return "Christmas (Reindeer Crash + Snow)"
        case .off: return "Off (Classic Title Screen)"
        }
    }
}

nonisolated struct LiveServerEventStatus: Equatable, Sendable {
    let reachable: Bool
    let server: String
    let error: String?
    let theme: String
    let hiddenObjects: Int?
    let goldenOdds: Int?
    let endRaceTimeout: Int?
    let itemsID: String
    let itemsName: String
    let itemlessMatchmaking: Bool

    var formattedTheme: String {
        switch theme.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() {
        case "halloween": return "Halloween (Spooky Ghosts)"
        case "golden": return "Golden Wumpa"
        case "christmas": return "Christmas (Winter Event)"
        case "default", "": return "Default"
        default: return theme.capitalized
        }
    }
}

nonisolated struct BuiltinContentPackStatus: Equatable, Sendable {
    let component: String
    let filename: String
    let version: String
    let titleID: String
    let expectedSize: Int64
    let installed: Bool
    let enabled: Bool
    let path: String

    var formattedExpectedSize: String {
        guard expectedSize > 0 else { return "" }
        return expectedSize.formatted(.byteCount(style: .file))
    }

    var editionArg: String {
        component == "content-eu" || titleID == CTRConstants.europeTitleID ? "eu" : "usa"
    }

    var regionBadge: String {
        component == "content-eu" || titleID == CTRConstants.europeTitleID ? "EU (CUSA14876)" : "USA (CUSA13795)"
    }
}

nonisolated struct OnlineTrackEntry: Identifiable, Equatable, Sendable {
    let id: String
    let name: String
    let version: String
    let level: String
    let source: String       // "server" or "local"
    let installed: Bool
    let encrypted: Bool
    let readable: Bool
    let enabled: Bool
    let state: String        // "ready", "disabled", "available", "requires_key"
    let size: Int64

    var formattedSize: String {
        guard size > 0 else { return "" }
        return size.formatted(.byteCount(style: .file))
    }
}

nonisolated struct OnlineContentStatusSnapshot: Equatable, Sendable {
    let contentKeyReady: Bool
    let titleID: String
    let contentDir: String
    let tracksDir: String
    let manifestReachable: Bool
    let liveEvent: LiveServerEventStatus
    let builtinPack: BuiltinContentPackStatus
    let tracks: [OnlineTrackEntry]
}

// MARK: - Supported CTR Title IDs & Choices

nonisolated enum CTRConstants {
    static let americasTitleID = "CUSA13795"
    static let europeTitleID = "CUSA14876"
    static let supportedTitleIDs: Set<String> = [americasTitleID, europeTitleID]
    static let requiredUpdateVersion = "01.21"
    static let completeGameMinBytes: UInt64 = 10 * 1024 * 1024 * 1024 // 10 GiB
}

/// Single source of truth for first-run defaults and child-process environment shared by the
/// SwiftUI launcher (`LauncherStore`) and the headless CLI (`RecompLauncherCLI`), so both
/// launch paths behave identically.
nonisolated enum LauncherDefaults {
    static let fpsLimit = "60"
    static let temporalUpscaler = "metalfx"
    static let presentMode = "Fifo"
    static let renderResolution = "1080"
    /// arm64-only search path for child processes (no x86_64 `/usr/local` Homebrew prefix).
    static let childProcessPATH = "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
}

nonisolated struct SettingChoice: Identifiable, Hashable, Sendable {
    let label: String
    let value: String
    var id: String { value }
}

enum GraphicsDriverChoice: String, CaseIterable, Identifiable, Sendable {
    case automatic = "auto"
    case kosmicKrisp = "kosmickrisp"
    case moltenVK = "moltenvk"

    var id: String { rawValue }

    var title: String {
        switch self {
        case .automatic: return "Automatic (KosmicKrisp on macOS 26+)"
        case .kosmicKrisp: return "Mesa KosmicKrisp (Vulkan 1.4 on Metal 4)"
        case .moltenVK: return "MoltenVK (Compatibility Fallback)"
        }
    }
}

enum MemoryProfileChoice: String, CaseIterable, Identifiable, Sendable {
    case auto = "auto"
    case lowMemory8GB = "low"
    case standard = "standard"

    var id: String { rawValue }

    var title: String {
        switch self {
        case .auto: return "Automatic (Low-Memory on ≤ 8 GB Macs)"
        case .lowMemory8GB: return "Low Memory (8 GB M1 / M2 / M3 Air)"
        case .standard: return "Standard (16 GB+ Unified Memory)"
        }
    }
}

// MARK: - Graphics Mode (Performance / Best Looking, chosen from the detected hardware)

/// What this Mac has, read once from sysctl and the GPU's IORegistry entry.
nonisolated struct MacHardwareProfile: Sendable {
    var chipName: String = ""         ///< e.g. "Apple M5 Pro"
    var performanceCores: Int = 0     ///< hw.perflevel0.physicalcpu
    var gpuCores: Int = 0             ///< AGXAccelerator "gpu-core-count" (0 if unknown)
    var memoryGB: Int = 0

    static func detect() -> MacHardwareProfile {
        var profile = MacHardwareProfile()
        profile.chipName = sysctlString("machdep.cpu.brand_string")
        profile.performanceCores = sysctlInt("hw.perflevel0.physicalcpu")
        profile.gpuCores = agxGPUCoreCount()
        let bytes = ProcessInfo.processInfo.physicalMemory
        profile.memoryGB = Int((Double(bytes) / Double(1024 * 1024 * 1024)).rounded())
        return profile
    }

    /// Pro, Max and Ultra chips: by GPU core count when the IORegistry gives it, else by name.
    var isProClassChip: Bool {
        if gpuCores > 0 {
            return gpuCores >= 14
        }
        let name = chipName.lowercased()
        return name.contains(" pro") || name.contains(" max") || name.contains(" ultra")
    }

    /// Max and Ultra chips (30+ GPU cores): enough GPU for the PS4 Pro path's 1440p render.
    var isMaxClassChip: Bool {
        if gpuCores > 0 {
            return gpuCores >= 30
        }
        let name = chipName.lowercased()
        return name.contains(" max") || name.contains(" ultra")
    }

    /// Best Looking needs a Pro-class GPU and 16 GB of unified memory; everything else gets
    /// Performance (base M-series chips, 8 GB Macs).
    var recommendedMode: GraphicsMode {
        (isProClassChip && memoryGB >= 16) ? .quality : .performance
    }

    var summary: String {
        var parts: [String] = []
        parts.append(chipName.isEmpty ? "Apple Silicon" : chipName)
        if gpuCores > 0 { parts.append("\(gpuCores)-core GPU") }
        if performanceCores > 0 { parts.append("\(performanceCores) performance cores") }
        if memoryGB > 0 { parts.append("\(memoryGB) GB") }
        return parts.joined(separator: " · ")
    }

    private static func sysctlString(_ name: String) -> String {
        var size = 0
        guard sysctlbyname(name, nil, &size, nil, 0) == 0, size > 0 else { return "" }
        var buffer = [CChar](repeating: 0, count: size)
        guard sysctlbyname(name, &buffer, &size, nil, 0) == 0 else { return "" }
        return String(cString: buffer).trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private static func sysctlInt(_ name: String) -> Int {
        var value: Int32 = 0
        var size = MemoryLayout<Int32>.size
        guard sysctlbyname(name, &value, &size, nil, 0) == 0 else { return 0 }
        return Int(value)
    }

    private static func agxGPUCoreCount() -> Int {
        let service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AGXAccelerator"))
        guard service != 0 else { return 0 }
        defer { IOObjectRelease(service) }
        guard let value = IORegistryEntryCreateCFProperty(service, "gpu-core-count" as CFString,
                                                          kCFAllocatorDefault, 0)?.takeRetainedValue()
        else { return 0 }
        return (value as? NSNumber)?.intValue ?? 0
    }
}

/// bbport.ini `graphics_mode`. Performance and Best Looking are presets: choosing one (or
/// Automatic, at every launch) writes their resolution, upscaler and memory settings into
/// bbport.ini and passes their engine tuning as environment variables. Changing one of those
/// settings by hand switches to Custom, which leaves everything as set.
nonisolated enum GraphicsMode: String, CaseIterable, Identifiable, Sendable {
    case auto = "auto"
    case performance = "performance"
    case quality = "quality"
    case custom = "custom"

    var id: String { rawValue }

    var title: String {
        switch self {
        case .auto: return "Automatic (best for this Mac)"
        case .performance: return "Performance"
        case .quality: return "Best Looking"
        case .custom: return "Custom (my own settings)"
        }
    }

    var detail: String {
        switch self {
        case .auto:
            return "Picks Best Looking on Pro, Max and Ultra chips with 16 GB or more, Performance otherwise, and applies it at every launch."
        case .performance:
            return "1080p internal (720p with MetalFX upscaling on 8 GB Macs), 4 MB GPU buffer arenas and frame generation at the game's resolution: lower memory use and steadier frame rates."
        case .quality:
            return "Apple MetalFX Temporal anti-aliasing at 1080p (1440p rendered and upscaled to 4K on Max and Ultra chips), frame generation at full window resolution and standard memory budgets: a cleaner, sharper image at a lower frame rate."
        case .custom:
            return "Your own resolution, upscaler and memory settings are used as they are."
        }
    }

    /// The preset a mode stands for on `hardware` (nil for Custom).
    func effectivePreset(on hardware: MacHardwareProfile) -> GraphicsMode? {
        switch self {
        case .auto: return hardware.recommendedMode
        case .performance, .quality: return self
        case .custom: return nil
        }
    }

    /// Writes the preset's settings into bbport.ini. Returns true if anything changed.
    @discardableResult
    static func applyPreset(_ preset: GraphicsMode, hardware: MacHardwareProfile,
                            to ini: inout IniDocument) -> Bool {
        var values: [(String, String)] = []
        switch preset {
        case .performance:
            if hardware.memoryGB > 0 && hardware.memoryGB <= 10 {
                values = [("render_res", "720"), ("temporal", "metalfx"), ("memory_profile", "low")]
            } else {
                values = [("render_res", "1080"), ("temporal", "off"), ("memory_profile", "auto")]
            }
        case .quality:
            // The game outputs 1080p, or 2160p on its PS4 Pro path (render_res above 1080). On
            // an M5 Pro the Pro path at 1440p ran 29-45 FPS; 1080p with MetalFX Temporal as
            // anti-aliasing ran 37-49. Only Max and Ultra GPUs take the Pro path.
            values = [("render_res", hardware.isMaxClassChip ? "1440" : "1080"), ("temporal", "metalfx"),
                      ("memory_profile", hardware.memoryGB >= 16 ? "standard" : "auto")]
        case .auto, .custom:
            return false
        }
        var changed = false
        for (key, value) in values where ini.string(key) != value {
            ini.set(key, value)
            changed = true
        }
        return changed
    }

    /// Engine tuning for the preset, passed to the game as environment variables.
    static func engineEnvironment(for preset: GraphicsMode?) -> [String: String] {
        switch preset {
        case .performance:
            return ["BB_ARENA_PAGE_MB": "4", "BB_FRAMEGEN_SIZE": "game"]
        case .quality:
            // 4 MiB arenas change memory use only, not the picture or the frame rate.
            return ["BB_ARENA_PAGE_MB": "4", "BB_FRAMEGEN_SIZE": "window"]
        default:
            return [:]
        }
    }
}

// MARK: - Lossless INI Document (bbport.ini & launcher.ini)

nonisolated struct IniDocument: Sendable {
    private(set) var lines: [String] = []
    private(set) var values: [String: String] = [:]
    private var erasedKeys: Set<String> = []

    init() {}

    init(contentsOf url: URL) {
        load(from: url)
    }

    mutating func load(from url: URL) {
        lines.removeAll()
        values.removeAll()
        erasedKeys.removeAll()
        guard let raw = try? String(contentsOf: url, encoding: .utf8) else { return }
        for rawLine in raw.components(separatedBy: .newlines) {
            let line = rawLine.hasSuffix("\r") ? String(rawLine.dropLast()) : rawLine
            lines.append(line)
            let trimmed = line.trimmingCharacters(in: .whitespaces)
            guard !trimmed.isEmpty, !trimmed.hasPrefix("#"), !trimmed.hasPrefix(";"),
                  let eqIndex = trimmed.firstIndex(of: "=") else {
                continue
            }
            let key = trimmed[..<eqIndex].trimmingCharacters(in: .whitespaces)
            let val = trimmed[trimmed.index(after: eqIndex)...].trimmingCharacters(in: .whitespaces)
            values[key] = val
        }
    }

    func string(_ key: String, default fallback: String = "") -> String {
        values[key] ?? fallback
    }

    func bool(_ key: String, default fallback: Bool) -> Bool {
        guard let v = values[key], !v.isEmpty else { return fallback }
        return v != "0" && v.lowercased() != "false" && v.lowercased() != "off"
    }

    func int(_ key: String, default fallback: Int) -> Int {
        guard let v = values[key], let parsed = Int(v) else { return fallback }
        return parsed
    }

    func double(_ key: String, default fallback: Double) -> Double {
        guard let v = values[key], let parsed = Double(v) else { return fallback }
        return parsed
    }

    mutating func set(_ key: String, _ value: String) {
        values[key] = value
        erasedKeys.remove(key)
    }

    mutating func setBool(_ key: String, _ enabled: Bool) {
        set(key, enabled ? "1" : "0")
    }

    mutating func erase(_ key: String) {
        values.removeValue(forKey: key)
        erasedKeys.insert(key)
    }

    @discardableResult
    mutating func save(to url: URL, headerComment: String? = nil) -> Bool {
        var output: [String] = []
        var written: Set<String> = []

        for line in lines {
            let trimmed = line.trimmingCharacters(in: .whitespaces)
            if !trimmed.isEmpty, !trimmed.hasPrefix("#"), !trimmed.hasPrefix(";"),
               let eqIndex = trimmed.firstIndex(of: "=") {
                let key = trimmed[..<eqIndex].trimmingCharacters(in: .whitespaces)
                if erasedKeys.contains(key) {
                    continue
                }
                if let updated = values[key] {
                    if !written.contains(key) {
                        output.append("\(key)=\(updated)")
                        written.insert(key)
                    }
                    continue
                }
            }
            output.append(line)
        }

        if lines.isEmpty, let headerComment {
            output.append(headerComment)
        }

        for key in values.keys.sorted() where !written.contains(key) {
            if let val = values[key] {
                output.append("\(key)=\(val)")
            }
        }

        let text = output.joined(separator: "\n") + "\n"
        do {
            try FileManager.default.createDirectory(
                at: url.deletingLastPathComponent(),
                withIntermediateDirectories: true
            )
            try text.write(to: url, atomically: true, encoding: .utf8)
            lines = output
            erasedKeys.removeAll()
            return true
        } catch {
            return false
        }
    }
}

// MARK: - PS4 param.sfo Binary Parser

nonisolated enum SfoParser {
    static func parse(url: URL) -> [String: String] {
        guard let data = try? Data(contentsOf: url) else { return [:] }
        return parse(data: data)
    }

    static func parse(data: Data) -> [String: String] {
        guard data.count >= 20,
              data[0] == 0x00, data[1] == 0x50, data[2] == 0x53, data[3] == 0x46 else { // "\0PSF"
            return [:]
        }

        func u16(_ offset: Int) -> Int {
            guard offset + 2 <= data.count else { return 0 }
            return Int(data[offset]) | (Int(data[offset + 1]) << 8)
        }

        func u32(_ offset: Int) -> UInt32 {
            guard offset + 4 <= data.count else { return 0 }
            return UInt32(data[offset])
                | (UInt32(data[offset + 1]) << 8)
                | (UInt32(data[offset + 2]) << 16)
                | (UInt32(data[offset + 3]) << 24)
        }

        let keysOffset = Int(u32(8))
        let valuesOffset = Int(u32(12))
        let count = Int(u32(16))
        var result: [String: String] = [:]

        for index in 0..<count {
            let entry = 20 + index * 16
            guard entry + 16 <= data.count else { break }
            let keyOff = u16(entry)
            let fmt = u16(entry + 2)
            let len = Int(u32(entry + 4))
            let valOff = Int(u32(entry + 12))

            let keyStart = keysOffset + keyOff
            guard keyStart < data.count,
                  let keyEnd = data[keyStart...].firstIndex(of: 0) else {
                continue
            }
            let key = String(decoding: data[keyStart..<keyEnd], as: UTF8.self)

            let valStart = valuesOffset + valOff
            guard valStart >= 0, len >= 0, valStart + len <= data.count else { continue }

            if fmt == 0x0404 {
                result[key] = String(u32(valStart))
            } else {
                var slice = data[valStart..<(valStart + len)]
                while slice.last == 0 {
                    slice = slice.dropLast()
                }
                result[key] = String(decoding: slice, as: UTF8.self)
            }
        }
        return result
    }
}

// MARK: - Game Folder Inspection

nonisolated enum DumpKind: String, Sendable {
    case empty
    case missing
    case notGame
    case encryptedSelf
    case otherTitle
    case otherVersion
    case base
    case update
    case complete
}

nonisolated struct GameFolderInfo: Sendable, Equatable {
    var kind: DumpKind = .empty
    var path: String = ""
    var titleID: String = ""
    var titleName: String = ""
    var version: String = ""
    var category: String = ""
    var bytes: UInt64 = 0
    var isSplitPkgLayout: Bool = false

    var formattedSize: String {
        Int64(bytes).formatted(.byteCount(style: .file))
    }

    var regionBadge: String {
        switch titleID {
        case CTRConstants.americasTitleID: return "Americas (CUSA13795)"
        case CTRConstants.europeTitleID: return "Europe / PAL (CUSA14876)"
        default: return titleID
        }
    }

    var statusSummary: String {
        switch kind {
        case .empty:
            return "No folder selected."
        case .missing:
            return "Folder does not exist on disk."
        case .notGame:
            return "Not recognized (missing eboot.bin or sce_sys/param.sfo)."
        case .encryptedSelf:
            return "Encrypted PS4 FSELF detected — eboot.bin must be a decrypted ELF or plaintext PS4 SELF dump."
        case .otherTitle:
            return "Different PS4 title (\(titleID)). Expected CUSA13795 or CUSA14876."
        case .otherVersion:
            return "Update \(version) found — CTR Nitro-Fueled requires update 01.21."
        case .base:
            return "Base game (\(regionBadge), v\(version)) — select Update 01.21 to merge."
        case .update:
            return "Update 01.21 (\(regionBadge), \(formattedSize)) — select Base game to merge."
        case .complete:
            if isSplitPkgLayout {
                return "Complete v01.21 in Image0/Sc0 PKG layout (\(formattedSize)) — ready to flatten."
            }
            return "Ready to play: \(regionBadge) v\(version.isEmpty ? "01.21" : version) (\(formattedSize))."
        }
    }
}

// MARK: - Host / Apple Silicon Readiness

nonisolated struct MacEnvironmentStatus: Sendable {
    var isAppleSilicon: Bool = true
    var isRunningUnderRosetta: Bool = false
    var macOSVersionString: String = ""
    var macOSMajorVersion: Int = 27
    var physicalMemoryBytes: UInt64 = ProcessInfo.processInfo.physicalMemory
    var isBundledRuntime: Bool = false
    var isBundledPython: Bool = false
    var isBundledKosmicKrisp: Bool = false
    var hasBundledAerolib: Bool = false
    var hasBuildSources: Bool = false
    var arm64SacredfireBinaryPath: String?
    var arm64CpuFeaturesReport: String = ""
    var arm64KosmicKrispICDPath: String?
    var moltenVKICDPath: String?
    var pythonPath: String?
    var pythonVersionString: String = ""
    var cmakePath: String?
    var ninjaPath: String?

    var physicalMemoryGB: Int {
        guard physicalMemoryBytes > 0 else { return 0 }
        return Int((Double(physicalMemoryBytes) / Double(1024 * 1024 * 1024)).rounded())
    }

    var isLowMemoryMac: Bool {
        physicalMemoryGB > 0 && physicalMemoryGB <= 10
    }

    var hasNativeArm64Runtime: Bool {
        arm64SacredfireBinaryPath != nil
    }

    var isSupportedNativeHost: Bool {
        isAppleSilicon && !isRunningUnderRosetta
    }

    var supportsMetal4KosmicKrisp: Bool {
        isSupportedNativeHost && macOSMajorVersion >= 26
    }

    var isFullySelfContained: Bool {
        isBundledRuntime
            && isBundledPython
            && isBundledKosmicKrisp
            && hasBundledAerolib
            && arm64SacredfireBinaryPath != nil
    }
}

// MARK: - Patches, Effects, Saves & DLC Models

struct EffectToggleDefinition: Identifiable, Sendable {
    let key: String
    let title: String
    let subtitle: String
    let defaultOn: Bool
    var id: String { key }

    static let builtInEffects: [EffectToggleDefinition] = [
        .init(key: "effect_chromatic_aberration", title: "Chromatic Aberration", subtitle: "Lens color fringe post-processing", defaultOn: true),
        .init(key: "effect_dof", title: "Depth of Field (DoF)", subtitle: "Background blur in cutscenes and podiums", defaultOn: true),
        .init(key: "effect_motion_blur", title: "Motion Blur", subtitle: "Camera & per-object speed blur", defaultOn: true),
        .init(key: "effect_ssao", title: "Ambient Occlusion (SSAO)", subtitle: "Contact shading in crevices", defaultOn: true),
        .init(key: "effect_game_aa", title: "Built-in Anti-Aliasing", subtitle: "CTR's own post-process AA pass", defaultOn: true),
        .init(key: "effect_dynamic_shadows", title: "Dynamic Light Shadows", subtitle: "Shadows cast by dynamic track lights", defaultOn: true),
        .init(key: "effect_ssr", title: "Screen-Space Reflections (Experimental)", subtitle: "Extra reflections not enabled on console", defaultOn: false),
        .init(key: "skip_intro", title: "Skip Startup Intros", subtitle: "Boot straight to the title screen", defaultOn: false),
        .init(key: "debug_camera", title: "Free Camera (Cross + L3)", subtitle: "Developer fly-around camera toggle", defaultOn: false),
    ]
}

struct PatchEntry: Identifiable, Sendable {
    let key: String
    let name: String
    let author: String
    let note: String
    let version: String
    let defaultOn: Bool
    let iniKey: String?
    var isEnabled: Bool

    var id: String { key }
}

struct SaveSlotEntry: Identifiable, Sendable {
    let directoryName: String
    let title: String
    let subtitle: String
    let detail: String
    let modifiedDate: String
    let bytes: UInt64
    let path: URL

    var id: String { directoryName }

    var formattedSize: String {
        Int64(bytes).formatted(.byteCount(style: .file))
    }
}

struct SaveBackupEntry: Identifiable, Sendable {
    let name: String
    let modifiedDate: String
    let bytes: UInt64
    let path: URL

    var id: String { path.path }

    var formattedSize: String {
        Int64(bytes).formatted(.byteCount(style: .file))
    }
}

struct DlcPackageEntry: Identifiable, Sendable {
    let fileName: String
    let contentLabel: String
    let statusNote: String
    let isValid: Bool
    let path: URL
    var isEnabled: Bool

    var id: String { fileName }
}

/// Stable-identity console line so trimming old lines off the front of the ring buffer
/// doesn't shift SwiftUI row IDs and force every visible row to rebuild.
nonisolated struct ConsoleLogLine: Identifiable, Sendable, Equatable {
    let id: Int
    let text: String
}

// MARK: - Display & Aspect Ratio Catalog

/// Shared catalog for 16:9 and UltraWide display pairings.
nonisolated enum DisplayResolutionCatalog {
    static let outputChoices: [SettingChoice] = [
        .init(label: "1280×720 (16:9)", value: "1280x720"),
        .init(label: "1920×1080 (16:9)", value: "1920x1080"),
        .init(label: "2560×1440 (16:9)", value: "2560x1440"),
        .init(label: "3840×2160 (16:9 4K)", value: "3840x2160"),
        .init(label: "2560×1080 (21:9 UltraWide)", value: "2560x1080"),
        .init(label: "3440×1440 (21:9 UltraWide)", value: "3440x1440"),
        .init(label: "5120×1440 (32:9 Super UltraWide)", value: "5120x1440"),
    ]

    static let aspectChoices: [SettingChoice] = [
        .init(label: "16:9 (Standard Widescreen)", value: "16:9"),
        .init(label: "21:9 (UltraWide)", value: "21:9"),
        .init(label: "32:9 (Super UltraWide)", value: "32:9"),
    ]

    static let renderChoices: [SettingChoice] = [
        .init(label: "480p (854×480 — Performance)", value: "480"),
        .init(label: "720p (1280×720 — HD)", value: "720"),
        .init(label: "1080p (1920×1080 — Base PS4 Native)", value: "1080"),
        .init(label: "1440p (2560×1440 — PS4 Pro Path)", value: "1440"),
        .init(label: "1620p (2880×1620 — PS4 Pro High)", value: "1620"),
        .init(label: "2160p (3840×2160 — 4K UHD, 7 GiB Heap)", value: "2160"),
    ]

    static func normalizedAspect(_ raw: String) -> String {
        switch raw.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() {
        case "21:9", "21x9": return "21:9"
        case "32:9", "32x9": return "32:9"
        default: return "16:9"
        }
    }

    static func normalizedOutputRes(_ raw: String) -> String {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if outputChoices.contains(where: { $0.value == trimmed }) {
            return trimmed
        }
        return "1920x1080"
    }

    static func aspectRatio(forOutputRes outputRes: String) -> String {
        switch outputRes {
        case "2560x1080", "3440x1440":
            return "21:9"
        case "5120x1440":
            return "32:9"
        default:
            return "16:9"
        }
    }

    static func defaultOutputRes(forAspect aspect: String) -> String {
        switch normalizedAspect(aspect) {
        case "21:9": return "3440x1440"
        case "32:9": return "5120x1440"
        default: return "1920x1080"
        }
    }
}

// MARK: - Supported Controllers & Hardware Identification

nonisolated enum SupportedControllerKind: String, CaseIterable, Identifiable, Sendable, Equatable {
    case dualSense
    case dualShock4
    case switchPro
    case switch2Pro
    case joyCon
    case joyCon2
    case gameCube
    case nsoGameCube
    case xbox
    case generic

    var id: String { rawValue }

    var title: String {
        switch self {
        case .dualSense: return "DualSense (PS5)"
        case .dualShock4: return "DualShock 4 (PS4)"
        case .switchPro: return "Switch Pro Controller"
        case .switch2Pro: return "Switch 2 Pro Controller"
        case .joyCon: return "Joy-Con (L / R)"
        case .joyCon2: return "Joy-Con 2 (L / R)"
        case .gameCube: return "GameCube Controller"
        case .nsoGameCube: return "Switch 2 GameCube"
        case .xbox: return "Xbox Controller"
        case .generic: return "MFi / 8BitDo / USB"
        }
    }

    var connectionSummary: String {
        switch self {
        case .dualSense: return "USB / Bluetooth"
        case .dualShock4: return "USB / Bluetooth"
        case .switchPro: return "USB / Bluetooth"
        case .switch2Pro: return "USB Native / BT"
        case .joyCon: return "Bluetooth (Single / Pair)"
        case .joyCon2: return "USB Auto-Pair / BT"
        case .gameCube: return "WUP-028 / Mayflash USB"
        case .nsoGameCube: return "Switch 2 USB / BT"
        case .xbox: return "USB / Bluetooth"
        case .generic: return "USB / Bluetooth"
        }
    }

    var usesGameCubeDriftLayout: Bool {
        self == .gameCube || self == .nsoGameCube
    }

    var hasAnalogTriggers: Bool {
        switch self {
        case .dualSense, .dualShock4, .gameCube, .nsoGameCube, .xbox, .generic:
            return true
        case .switchPro, .switch2Pro, .joyCon, .joyCon2:
            return false
        }
    }

    /// Extracts little-endian 16-bit USB/BT Vendor ID and Product ID from an SDL3 32-char hex GUID.
    static func extractVidPid(fromGUID guid: String) -> (vid: UInt16, pid: UInt16)? {
        let hex = guid.trimmingCharacters(in: .whitespacesAndNewlines)
        guard hex.count >= 20 else { return nil }
        func readLE16(byteOffset: Int) -> UInt16? {
            let start = hex.index(hex.startIndex, offsetBy: byteOffset * 2)
            let mid = hex.index(start, offsetBy: 2)
            let end = hex.index(mid, offsetBy: 2)
            guard let lo = UInt8(hex[start..<mid], radix: 16),
                  let hi = UInt8(hex[mid..<end], radix: 16) else { return nil }
            return UInt16(lo) | (UInt16(hi) << 8)
        }
        guard let vid = readLE16(byteOffset: 4),
              let pid = readLE16(byteOffset: 8),
              vid != 0 else { return nil }
        return (vid, pid)
    }

    static func detect(name: String, guid: String) -> SupportedControllerKind {
        let lower = name.lowercased()

        if let (vid, pid) = extractVidPid(fromGUID: guid) {
            if vid == 0x057E {
                switch pid {
                case 0x2073: return .nsoGameCube
                case 0x0337: return .gameCube
                case 0x2069: return .switch2Pro
                case 0x2066, 0x2067, 0x2068: return .joyCon2
                case 0x2009: return .switchPro
                case 0x2006, 0x2007, 0x200E: return .joyCon
                default: break
                }
            }
            if vid == 0x0079 {
                switch pid {
                case 0x1843, 0x1844, 0x1846: return .gameCube
                default: break
                }
            }
            if vid == 0x054C {
                if pid == 0x0CE6 || pid == 0x0DF2 { return .dualSense }
                if pid == 0x05C4 || pid == 0x09CC || pid == 0x0BA0 { return .dualShock4 }
            }
            if vid == 0x045E {
                return .xbox
            }
        }

        if lower.contains("switch 2") && (lower.contains("gamecube") || lower.contains("game cube")) {
            return .nsoGameCube
        }
        if lower.contains("gamecube") || lower.contains("game cube") || lower.contains("wup-028") || lower.contains("gc/n64") {
            return .gameCube
        }
        if lower.contains("switch 2") && lower.contains("pro") {
            return .switch2Pro
        }
        if lower.contains("joy-con 2") || lower.contains("joycon 2") {
            return .joyCon2
        }
        if lower.contains("switch pro") || lower.contains("pro controller") {
            return .switchPro
        }
        if lower.contains("joy-con") || lower.contains("joycon") {
            return .joyCon
        }
        if lower.contains("dualsense") || lower.contains("ps5") {
            return .dualSense
        }
        if lower.contains("dualshock") || lower.contains("ps4") || lower.contains("wireless controller") {
            return .dualShock4
        }
        if lower.contains("xbox") || lower.contains("xinput") {
            return .xbox
        }
        return .generic
    }
}



