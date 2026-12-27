import AppKit
import CryptoKit
import Darwin
import Foundation
import Observation
import os
import UniformTypeIdentifiers

@Observable
final class LauncherStore {
    // Navigation & Notices
    var selectedSection: LauncherSection = .play
    var bannerNotice: String?
    var bannerIsError: Bool = false

    // Paths
    var engineRootURL: URL
    var dataRootURL: URL

    // INI documents
    var gameIni = IniDocument()      // bbport.ini
    var launcherIni = IniDocument()  // launcher.ini

    // Game Folders
    var gameDirPath: String = ""
    var baseDirPath: String = ""
    var updateDirPath: String = ""
    var gameInfo = GameFolderInfo()
    var baseInfo = GameFolderInfo()
    var updateInfo = GameFolderInfo()
    var gameCheckPassed: Bool = false
    var gameCheckMessage: String = ""
    var isPreExtractedInstall: Bool = false

    // Environment & Toolchain Status
    var envStatus = MacEnvironmentStatus()
    var connectedGamepads: [SettingChoice] = []

    // Background Tasks & Console Stream
    var isGameRunning: Bool = false
    var isMerging: Bool = false
    var isBuildingEngine: Bool = false
    var isPrecompilingShaders: Bool = false
    var shaderCachePipelineCount: Int = 0
    var shaderCacheSizeBytes: Int64 = 0
    var mergeCompletedFiles: Int = 0
    var mergeTotalFiles: Int = 0
    private(set) var consoleLines: [ConsoleLogLine] = []
    @ObservationIgnored private var nextConsoleLineID: Int = 0
    private static let maxConsoleLines = 2000
    var lastStatusLine: String = "Ready"

    // Patches, Saves & DLC
    var patches: [PatchEntry] = []
    var saveSlots: [SaveSlotEntry] = []
    var saveBackups: [SaveBackupEntry] = []
    var dlcPackages: [DlcPackageEntry] = []

    // Online (RyuNET)
    var isTestingOnline: Bool = false
    var onlineTestOK: Bool?
    var onlineTestStatus: String = ""
    var onlineNickAvailability: OnlineNicknameAvailability = .unchecked
    var onlineAccountRequired: Bool = false
    var isCheckingOnlineNick: Bool = false
    var isDeviceLoginRunning: Bool = false
    var isPasswordLoginRunning: Bool = false
    var isUnlinkingDiscord: Bool = false
    var deviceLoginCode: String = ""
    var deviceLoginURL: String = ""
    var deviceLoginStatus: String = ""
    var deviceLoginError: Bool = false
    var onlineAvatarImage: NSImage?
    var onlineAnnouncement: OnlineServerAnnouncement?
    var cloudSaves: [CloudSaveVersion] = []
    var cloudSavesLoaded: Bool = false
    var isLoadingCloudSaves: Bool = false
    var isSyncingCloudSave: Bool = false
    var cloudSaveStatus: String = ""
    var cloudSaveError: Bool = false

    // Online Events, Built-in Content Pack & Custom Tracks
    var onlineContentStatus: OnlineContentStatusSnapshot?
    var isLoadingOnlineContent: Bool = false
    var isDownloadingBuiltinPack: Bool = false
    var builtinPackDownloadPercent: Int = 0
    var builtinPackDownloadStatus: String = ""
    var builtinPackDownloadError: Bool = false
    var isManagingCustomTracks: Bool = false
    var customTracksActionStatus: String = ""
    var customTracksActionError: Bool = false

    @ObservationIgnored private var activeProcess: Process?
    @ObservationIgnored private var activeProcessGroupID: pid_t = 0
    @ObservationIgnored private var nickCheckTask: Task<Void, Never>?
    @ObservationIgnored private var deviceLoginTask: Task<Void, Never>?
    @ObservationIgnored private var avatarFetchTask: Task<Void, Never>?
    @ObservationIgnored private var avatarCacheKey: String = ""
    @ObservationIgnored private var announcementTask: Task<Void, Never>?
    @ObservationIgnored private var cloudSavesTask: Task<Void, Never>?
    @ObservationIgnored private var onlineContentTask: Task<Void, Never>?
    @ObservationIgnored private var builtinPackDownloadTask: Task<Void, Never>?
    @ObservationIgnored private var refreshTask: Task<Void, Never>?
    @ObservationIgnored private var patchesReloadTask: Task<Void, Never>?
    @ObservationIgnored private var savesReloadTask: Task<Void, Never>?
    @ObservationIgnored private var dlcReloadTask: Task<Void, Never>?

    init(dataRootOverride: URL? = nil) {
        let resolvedDataRoot = Self.resolveDefaultDataRoot(override: dataRootOverride)
        self.dataRootURL = resolvedDataRoot
        self.engineRootURL = Self.discoverDefaultEngineRoot()

        Self.ensureDataDirectories(at: resolvedDataRoot)

        loadConfigurations()
    }

    // MARK: - Display & Aspect Ratio Helpers

    var activeAspectRatio: String {
        DisplayResolutionCatalog.normalizedAspect(gameIni.string("aspect_ratio", default: "16:9"))
    }

    var activeOutputResolution: String {
        DisplayResolutionCatalog.normalizedOutputRes(gameIni.string("output_res", default: "1920x1080"))
    }

    func setAspectRatio(_ rawAspect: String) {
        let normalized = DisplayResolutionCatalog.normalizedAspect(rawAspect)
        gameIni.set("aspect_ratio", normalized)
        let currentOut = activeOutputResolution
        if DisplayResolutionCatalog.aspectRatio(forOutputRes: currentOut) != normalized {
            gameIni.set("output_res", DisplayResolutionCatalog.defaultOutputRes(forAspect: normalized))
        }
        saveGameIni()
    }

    func setOutputResolution(_ outputRes: String) {
        let normalizedOut = DisplayResolutionCatalog.normalizedOutputRes(outputRes)
        gameIni.set("output_res", normalizedOut)
        let matchingAspect = DisplayResolutionCatalog.aspectRatio(forOutputRes: normalizedOut)
        gameIni.set("aspect_ratio", matchingAspect)
        saveGameIni()
    }

    // MARK: - Graphics Mode (Performance / Best Looking from the detected hardware)

    let hardwareProfile = MacHardwareProfile.detect()

    var graphicsMode: GraphicsMode {
        let raw = gameIni.string("graphics_mode").trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        return GraphicsMode(rawValue: raw) ?? .custom
    }

    /// The preset in effect (Automatic resolves to the hardware's recommendation), nil for Custom.
    var effectiveGraphicsPreset: GraphicsMode? {
        graphicsMode.effectivePreset(on: hardwareProfile)
    }

    func setGraphicsMode(_ mode: GraphicsMode) {
        gameIni.set("graphics_mode", mode.rawValue)
        if let preset = mode.effectivePreset(on: hardwareProfile) {
            GraphicsMode.applyPreset(preset, hardware: hardwareProfile, to: &gameIni)
            postNotice("\(mode == .auto ? "Automatic: " : "")\(preset.title) mode applied for \(hardwareProfile.summary).")
        }
        saveGameIni()
    }

    /// A setting a preset controls was changed by hand: keep it, and stop applying presets.
    func markGraphicsCustom() {
        if graphicsMode != .custom {
            gameIni.set("graphics_mode", GraphicsMode.custom.rawValue)
            saveGameIni()
        }
    }

    // MARK: - Unified Memory Profile (8 GB Apple Silicon Optimization)

    var memoryProfileChoice: MemoryProfileChoice {
        let raw = gameIni.string("memory_profile", default: "auto")
            .trimmingCharacters(in: .whitespacesAndNewlines)
            .lowercased()
        return MemoryProfileChoice(rawValue: raw) ?? .auto
    }

    var isEffectiveLowMemoryMode: Bool {
        switch memoryProfileChoice {
        case .lowMemory8GB:
            return true
        case .standard:
            return false
        case .auto:
            return envStatus.isLowMemoryMac
        }
    }

    func setMemoryProfile(_ choice: MemoryProfileChoice) {
        markGraphicsCustom()
        if choice == .auto {
            gameIni.erase("memory_profile")
        } else {
            gameIni.set("memory_profile", choice.rawValue)
        }
        saveGameIni()
    }

    func applyM1Air8GBPreset() {
        gameIni.set("graphics_mode", GraphicsMode.custom.rawValue)
        gameIni.set("memory_profile", MemoryProfileChoice.lowMemory8GB.rawValue)
        gameIni.set("render_res", "720")
        gameIni.set("temporal", "metalfx")
        gameIni.set("framegen", "off")
        gameIni.set("fps_limit", "60")
        gameIni.setBool("unlocked_fps", false)
        gameIni.setBool("effect_ssr", false)
        gameIni.setBool("effect_motion_blur", false)
        gameIni.setBool("async_pipelines", true)
        saveGameIni()
        postNotice("Applied M1 MacBook Air (8 GB) preset: Low-Memory Mode, 720p internal + Apple MetalFX Temporal upscaling, 60 FPS cap, and reduced GPU/JIT memory budgets.")
    }

    // MARK: - Path Discovery & Configuration Persistence

    nonisolated static func resolveDefaultDataRoot(override: URL? = nil) -> URL {
        if let override {
            return override
        }
        if let envData = ProcessInfo.processInfo.environment["RECOMPLAUNCHER_DATA"],
           !envData.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            return URL(fileURLWithPath: envData, isDirectory: true)
        }
        let appSupport = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Library/Application Support")
        return appSupport.appendingPathComponent("CTR-NitroFueled-Mac", isDirectory: true)
    }

    nonisolated static func ensureDataDirectories(at root: URL) {
        let fm = FileManager.default
        for subdir in ["", "dlc", "mods", "backups", "user", "user/savedata", "out", "content", "content/tracks", "content/packs"] {
            let target = subdir.isEmpty ? root : root.appendingPathComponent(subdir, isDirectory: true)
            try? fm.createDirectory(at: target, withIntermediateDirectories: true)
        }
    }

    nonisolated static func discoverDefaultEngineRoot() -> URL {
        let fm = FileManager.default
        if let bundled = Bundle.main.resourceURL?.appendingPathComponent("CTR-NitroFueled-PC"),
           fm.fileExists(atPath: bundled.appendingPathComponent("run.py").path) {
            return bundled
        }

        // Walk up from compile-time source path (#filePath -> MyApp/Services/LauncherStore.swift -> workspace root)
        var sourceCursor = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
        for _ in 0..<5 {
            let candidate = sourceCursor.appendingPathComponent("CTR-NitroFueled-PC", isDirectory: true)
            if fm.fileExists(atPath: candidate.appendingPathComponent("run.py").path) {
                return candidate
            }
            sourceCursor.deleteLastPathComponent()
        }

        return URL(fileURLWithPath: fm.currentDirectoryPath).appendingPathComponent("CTR-NitroFueled-PC")
    }

    var gameIniURL: URL { dataRootURL.appendingPathComponent("bbport.ini") }
    var launcherIniURL: URL { dataRootURL.appendingPathComponent("launcher.ini") }
    var patchesJsonURL: URL { dataRootURL.appendingPathComponent("patches.json") }

    /// Returns true if the Mach-O binary at `path` can run natively on Apple Silicon: either a thin
    /// 64-bit arm64 image, or a universal (fat) binary that contains an arm64 slice.
    nonisolated static func isArm64MachO(atPath path: String) -> Bool {
        let cpuTypeARM64: UInt32 = 0x0100_000C   // CPU_TYPE_ARM | CPU_ARCH_ABI64
        let machOMagic64: UInt32 = 0xFEED_FACF   // MH_MAGIC_64 (little-endian on disk)
        let fatMagic: UInt32 = 0xCAFE_BABE       // FAT_MAGIC (big-endian on disk)
        let fatMagic64: UInt32 = 0xCAFE_BABF     // FAT_MAGIC_64 (big-endian on disk)

        guard let handle = FileHandle(forReadingAtPath: path) else { return false }
        defer { try? handle.close() }
        guard let header = try? handle.read(upToCount: 8), header.count == 8 else { return false }

        func readUInt32(_ data: Data, at offset: Int, bigEndian: Bool) -> UInt32 {
            let bytes = data.subdata(in: offset..<(offset + 4))
            let value = bytes.withUnsafeBytes { $0.loadUnaligned(as: UInt32.self) }
            return bigEndian ? UInt32(bigEndian: value) : UInt32(littleEndian: value)
        }

        // Thin Mach-O: magic and cputype are stored in the host (little-endian) byte order.
        if readUInt32(header, at: 0, bigEndian: false) == machOMagic64 {
            return readUInt32(header, at: 4, bigEndian: false) == cpuTypeARM64
        }

        // Universal binary: big-endian header followed by `nfat_arch` architecture records.
        let fatHeaderMagic = readUInt32(header, at: 0, bigEndian: true)
        guard fatHeaderMagic == fatMagic || fatHeaderMagic == fatMagic64 else { return false }
        let archCount = Int(readUInt32(header, at: 4, bigEndian: true))
        // Guard against Java .class files, which share the 0xCAFEBABE magic.
        guard archCount > 0, archCount < 32 else { return false }

        let archRecordSize = fatHeaderMagic == fatMagic64 ? 32 : 20
        guard let archTable = try? handle.read(upToCount: archCount * archRecordSize),
              archTable.count == archCount * archRecordSize else { return false }
        for index in 0..<archCount
        where readUInt32(archTable, at: index * archRecordSize, bigEndian: true) == cpuTypeARM64 {
            return true
        }
        return false
    }

    /// Returns true if the current process is executing under Rosetta 2 translation.
    nonisolated static func isProcessTranslatedUnderRosetta() -> Bool {
        var translated: Int32 = 0
        var size = MemoryLayout<Int32>.size
        if sysctlbyname("sysctl.proc_translated", &translated, &size, nil, 0) == 0 {
            return translated == 1
        }
        return false
    }

    func loadConfigurations() {
        launcherIni.load(from: launcherIniURL)

        let hasBundledEngine = Bundle.main.resourceURL
            .map { $0.appendingPathComponent("CTR-NitroFueled-PC/out/arm64/sacredfire").path }
            .map { FileManager.default.isExecutableFile(atPath: $0) && Self.isArm64MachO(atPath: $0) } ?? false

        let savedEngine = launcherIni.string("engine_root")
        if !hasBundledEngine,
           !savedEngine.isEmpty,
           FileManager.default.fileExists(atPath: URL(fileURLWithPath: savedEngine).appendingPathComponent("run.py").path) {
            engineRootURL = URL(fileURLWithPath: savedEngine)
        }

        let hadGameIni = FileManager.default.fileExists(atPath: gameIniURL.path)
        if !hadGameIni {
            let defaultTemplate = engineRootURL.appendingPathComponent("bbport.default.ini")
            if FileManager.default.fileExists(atPath: defaultTemplate.path) {
                try? FileManager.default.copyItem(at: defaultTemplate, to: gameIniURL)
            }
        }
        gameIni.load(from: gameIniURL)
        if gameIni.string("graphics_mode").isEmpty {
            // New installs start in Automatic; an existing bbport.ini keeps its own settings.
            gameIni.set("graphics_mode", hadGameIni ? GraphicsMode.custom.rawValue : GraphicsMode.auto.rawValue)
        }

        // Apply sensible Apple Silicon defaults on first run
        let physicalGB = Int((Double(ProcessInfo.processInfo.physicalMemory) / Double(1024 * 1024 * 1024)).rounded())
        if gameIni.string("render_res").isEmpty && physicalGB > 0 && physicalGB <= 10 {
            gameIni.set("render_res", "720")
        }
        if gameIni.string("fps_limit").isEmpty {
            gameIni.set("fps_limit", LauncherDefaults.fpsLimit)
        }
        if gameIni.string("temporal").isEmpty {
            gameIni.set("temporal", LauncherDefaults.temporalUpscaler)
        }
        if launcherIni.string("graphics_driver").isEmpty {
            launcherIni.set("graphics_driver", GraphicsDriverChoice.automatic.rawValue)
        }
        if launcherIni.string("present_mode").isEmpty {
            launcherIni.set("present_mode", LauncherDefaults.presentMode)
        }

        gameDirPath = launcherIni.string("game_dir")
        baseDirPath = launcherIni.string("base_dir")
        updateDirPath = launcherIni.string("update_dir")
        isPreExtractedInstall = launcherIni.bool("pre_extracted_install", default: false)

        refreshAllState()
        if isOnlineEnabled || onlineNicknameValidation.isValid {
            if onlineNicknameValidation.isValid {
                checkOnlineNicknameAvailability()
            }
            refreshOnlineAnnouncement()
        }
    }

    func saveGameIni() {
        if !gameIni.save(to: gameIniURL, headerComment: "# CTR Nitro-Fueled macOS settings (bbport.ini)") {
            postNotice("Could not save bbport.ini in \(dataRootURL.path).", isError: true)
        }
    }

    var isUnlockedFrameRateEnabled: Bool {
        gameIni.bool("unlocked_fps", default: false)
    }

    func setUnlockedFrameRateMode(_ enabled: Bool) {
        gameIni.setBool("unlocked_fps", enabled)
        if enabled {
            gameIni.setBool("patch_60fps", true)
            gameIni.set("fps_limit", "0")
            // Keep display-synced FIFO (tear-free up to 120 Hz+ ProMotion on macOS) unless
            // the user explicitly selects Immediate in Graphics settings.
            if launcherIni.string("present_mode").isEmpty {
                launcherIni.set("present_mode", LauncherDefaults.presentMode)
            }
        } else {
            if gameIni.string("fps_limit") == "0" {
                gameIni.set("fps_limit", LauncherDefaults.fpsLimit)
            }
        }
        saveGameIni()
        saveLauncherIni()
        reloadPatches()
    }

    func saveLauncherIni() {
        launcherIni.set("engine_root", engineRootURL.path)
        launcherIni.set("game_dir", gameDirPath)
        launcherIni.set("base_dir", baseDirPath)
        launcherIni.set("update_dir", updateDirPath)
        launcherIni.setBool("pre_extracted_install", isPreExtractedInstall)
        _ = launcherIni.save(to: launcherIniURL, headerComment: "# CTR Nitro-Fueled macOS Launcher configuration")
    }

    func postNotice(_ message: String, isError: Bool = false) {
        bannerNotice = message
        bannerIsError = isError
    }

    func clearNotice() {
        bannerNotice = nil
    }

    // MARK: - Refresh Everything

    func refreshAllState() {
        refreshTask?.cancel()
        refreshTask = Task {
            // Probe host tools and scan game folders concurrently — folder analysis does not depend
            // on the toolchain probe, and only the final python game_check needs `envStatus.pythonPath`.
            async let envWork: Void = probeEnvironment()
            async let folderWork: Void = inspectGameFolders(verifyAndReload: false)
            _ = await (envWork, folderWork)
            guard !Task.isCancelled else { return }

            if gameInfo.kind == .complete && !gameInfo.isSplitPkgLayout {
                await verifyCompleteGameFolder(reloadRelated: false)
            } else {
                gameCheckPassed = false
                gameCheckMessage = gameInfo.statusSummary
            }
            guard !Task.isCancelled else { return }

            // Load patches, saves, DLC, and shader cache stats concurrently off the main thread.
            async let patchesWork: Void = reloadPatchesAsync()
            async let savesWork: Void = reloadSavesAsync()
            async let dlcWork: Void = reloadDLCAsync()
            async let shaderWork: Void = refreshShaderCacheStatsAsync()
            _ = await (patchesWork, savesWork, dlcWork, shaderWork)
        }
    }

    var activeTitleID: String {
        for info in [gameInfo, updateInfo, baseInfo] where CTRConstants.supportedTitleIDs.contains(info.titleID) {
            return info.titleID
        }
        return CTRConstants.americasTitleID
    }

    var isEuropeanEdition: Bool {
        activeTitleID == CTRConstants.europeTitleID
    }

    // MARK: - Environment & Native Apple Silicon Probe

    func probeEnvironment() async {
        let engineRoot = engineRootURL
        let bundleRootPath = Bundle.main.bundleURL.standardizedFileURL.path
        let bundledResourceURL = Bundle.main.resourceURL
        let result = await Task.detached(priority: .utility) { () async -> (MacEnvironmentStatus, [SettingChoice]) in
            var status = MacEnvironmentStatus()
            let osVer = ProcessInfo.processInfo.operatingSystemVersion
            status.macOSMajorVersion = osVer.majorVersion
            status.macOSVersionString = "\(osVer.majorVersion).\(osVer.minorVersion).\(osVer.patchVersion)"
            status.physicalMemoryBytes = ProcessInfo.processInfo.physicalMemory

            #if arch(arm64)
            status.isAppleSilicon = true
            status.isRunningUnderRosetta = Self.isProcessTranslatedUnderRosetta()
            #else
            status.isAppleSilicon = false
            status.isRunningUnderRosetta = Self.isProcessTranslatedUnderRosetta()
            #endif

            let fm = FileManager.default
            let engineStdPath = engineRoot.standardizedFileURL.path
            status.isBundledRuntime = engineStdPath.hasPrefix(bundleRootPath + "/") || engineStdPath == bundleRootPath
            status.hasBuildSources = fm.fileExists(atPath: engineRoot.appendingPathComponent("build.sh").path)
            status.hasBundledAerolib = fm.fileExists(atPath: engineRoot.appendingPathComponent("out/arm64/aerolib.inl").path)
                || fm.fileExists(atPath: engineRoot.appendingPathComponent("out/aerolib.inl").path)

            // Locate native Apple Silicon (arm64-only, zero Rosetta 2) sacredfire binary
            let arm64BinaryCandidates = [
                engineRoot.appendingPathComponent("out/arm64/sacredfire"),
                engineRoot.appendingPathComponent("bin/arm64/sacredfire"),
                engineRoot.appendingPathComponent("bin/sacredfire-arm64"),
            ]
            for candidate in arm64BinaryCandidates
            where fm.isExecutableFile(atPath: candidate.path) && Self.isArm64MachO(atPath: candidate.path) {
                status.arm64SacredfireBinaryPath = candidate.path
                break
            }

            // Locate native arm64 KosmicKrisp & MoltenVK ICD manifests (zero x86_64 / /usr/local paths)
            let arm64ICDCandidates = [
                engineRoot.appendingPathComponent("out/arm64/icd/kosmickrisp_mesa_icd.aarch64.json").path,
                engineRoot.appendingPathComponent("out/arm64/icd/kosmickrisp_mesa_icd.json").path,
                engineRoot.appendingPathComponent("bin/kosmickrisp_mesa_icd.aarch64.json").path,
                "/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json",
                "/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.json",
                "/opt/homebrew/etc/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json",
            ]
            for icdPath in arm64ICDCandidates where fm.fileExists(atPath: icdPath) {
                status.arm64KosmicKrispICDPath = icdPath
                status.isBundledKosmicKrisp = URL(fileURLWithPath: icdPath).standardizedFileURL.path.hasPrefix(bundleRootPath + "/")
                break
            }

            let arm64MoltenVKCandidates = [
                engineRoot.appendingPathComponent("out/arm64/icd/MoltenVK_icd.json").path,
                "/opt/homebrew/share/vulkan/icd.d/MoltenVK_icd.json",
                "/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json",
            ]
            for icdPath in arm64MoltenVKCandidates where fm.fileExists(atPath: icdPath) {
                status.moltenVKICDPath = icdPath
                break
            }

            // Locate bundled Python 3 path before spawning subprocess probes
            var bundledPythonCandidates = [
                engineRoot.appendingPathComponent("python/bin/python3"),
                engineRoot.appendingPathComponent("out/python/bin/python3"),
            ]
            if let bundledRes = bundledResourceURL {
                bundledPythonCandidates.append(
                    bundledRes.appendingPathComponent("CTR-NitroFueled-PC/python/bin/python3")
                )
            }
            for pyCandidate in bundledPythonCandidates where fm.isExecutableFile(atPath: pyCandidate.path) {
                let stdPath = pyCandidate.standardizedFileURL.path
                status.pythonPath = stdPath
                status.isBundledPython = stdPath.hasPrefix(bundleRootPath + "/")
                break
            }

            // Locate optional developer build tools (arm64 Homebrew CMake, Ninja)
            status.cmakePath = Self.findExecutable(
                named: "cmake",
                extraDirs: ["/opt/homebrew/bin", "/Applications/CMake.app/Contents/bin"]
            )
            status.ninjaPath = Self.findExecutable(
                named: "ninja",
                extraDirs: ["/opt/homebrew/bin"]
            )

            let arm64CapCandidates = [
                engineRoot.appendingPathComponent("out/arm64/bb-gpu-capabilities"),
                engineRoot.appendingPathComponent("bin/arm64/bb-gpu-capabilities"),
            ]
            let arm64CapBinPath: String? = status.isSupportedNativeHost
                ? arm64CapCandidates.first(where: { fm.isExecutableFile(atPath: $0.path) && Self.isArm64MachO(atPath: $0.path) })?.path
                : nil

            // Run the independent subprocess probes (CPU features, Python version, gamepads) concurrently
            // so startup latency is bounded by the slowest probe rather than their sum.
            let sacredfireBin = status.isSupportedNativeHost ? status.arm64SacredfireBinaryPath : nil
            let prelocatedPython = status.pythonPath
            let kkICD = status.arm64KosmicKrispICDPath

            async let cpuFeaturesProbe: String = Task.detached(priority: .utility) {
                guard let arm64BinPath = sacredfireBin else { return "" }
                let cpuRes = Self.runCommandSync(
                    executable: arm64BinPath,
                    arguments: ["--cpu-features"]
                )
                return cpuRes.output.trimmingCharacters(in: .whitespacesAndNewlines)
            }.value

            async let pythonProbe: (path: String?, version: String) = Task.detached(priority: .utility) {
                var resolvedPath = prelocatedPython
                if resolvedPath == nil {
                    // Only accept /usr/bin/python3 if Xcode / CLT is actually installed (otherwise it is an xcrun stub)
                    let cltInstalled = Self.runCommandSync(executable: "/usr/bin/xcode-select", arguments: ["-p"]).exitCode == 0
                    var pythonDirs = ["/opt/homebrew/bin", "/Applications/Xcode.app/Contents/Developer/usr/bin"]
                    if cltInstalled {
                        pythonDirs.append("/usr/bin")
                    }
                    resolvedPath = Self.findExecutable(named: "python3", extraDirs: pythonDirs)
                }
                guard let pyPath = resolvedPath else { return (nil, "") }
                let verRes = Self.runCommandSync(
                    executable: pyPath,
                    arguments: ["-B", "--version"],
                    environmentOverrides: ["PYTHONDONTWRITEBYTECODE": "1", "PYTHONNOUSERSITE": "1"]
                )
                let version = verRes.exitCode == 0 ? verRes.output.trimmingCharacters(in: .whitespacesAndNewlines) : ""
                return (pyPath, version)
            }.value

            async let gamepadsProbe: [SettingChoice] = Task.detached(priority: .utility) {
                guard let capPath = arm64CapBinPath else { return [] }
                var capEnv: [String: String] = [:]
                if let kkICD {
                    capEnv["VK_DRIVER_FILES"] = kkICD
                    capEnv["VK_ICD_FILENAMES"] = kkICD
                }
                let padOut = Self.runCommandSync(
                    executable: capPath,
                    arguments: ["--gamepads"],
                    environmentOverrides: capEnv
                )
                var pads: [SettingChoice] = []
                for line in padOut.output.components(separatedBy: .newlines) {
                    let parts = line.split(separator: "\t", maxSplits: 1).map(String.init)
                    if parts.count == 2 {
                        pads.append(SettingChoice(label: parts[1], value: parts[0]))
                    }
                }
                return pads
            }.value

            let (cpuReport, pyResult, pads) = await (cpuFeaturesProbe, pythonProbe, gamepadsProbe)
            status.arm64CpuFeaturesReport = cpuReport
            status.pythonPath = pyResult.path
            status.pythonVersionString = pyResult.version

            return (status, pads)
        }.value

        guard !Task.isCancelled else { return }
        self.envStatus = result.0
        self.connectedGamepads = result.1
    }

    // MARK: - Folder Pickers & Inspection

    func chooseFolder(title: String, startingAt currentPath: String = "") -> URL? {
        let panel = NSOpenPanel()
        panel.title = title
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = false
        panel.canCreateDirectories = false
        if !currentPath.isEmpty {
            let url = URL(fileURLWithPath: currentPath)
            if FileManager.default.fileExists(atPath: url.path) {
                panel.directoryURL = url
            }
        }
        return panel.runModal() == .OK ? panel.url : nil
    }

    func chooseFiles(title: String, allowedExtensions: [String]) -> [URL] {
        let panel = NSOpenPanel()
        panel.title = title
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowsMultipleSelection = true
        // Restrict the panel itself so unsupported files are greyed out instead of silently dropped.
        let contentTypes = allowedExtensions.compactMap { UTType(filenameExtension: $0) }
        if !contentTypes.isEmpty {
            panel.allowedContentTypes = contentTypes
        }
        return panel.runModal() == .OK
            ? panel.urls.filter { allowedExtensions.isEmpty || allowedExtensions.contains($0.pathExtension.lowercased()) }
            : []
    }

    func selectEngineRoot() {
        guard let url = chooseFolder(title: "Select CTR-NitroFueled-PC Port Folder", startingAt: engineRootURL.path) else {
            return
        }
        guard FileManager.default.fileExists(atPath: url.appendingPathComponent("run.py").path) else {
            postNotice("Selected folder does not contain run.py.", isError: true)
            return
        }
        engineRootURL = url
        saveLauncherIni()
        refreshAllState()
    }

    func selectPreExtractedGameFolder() {
        selectedSection = .play
        guard let rawPicked = chooseFolder(
            title: "Select Pre-Extracted / Installed CTR Nitro-Fueled Folder from Another Device",
            startingAt: gameDirPath
        ) else { return }
        let normalized = Self.resolveGameRoot(rawPicked)
        clearNotice()
        isPreExtractedInstall = true

        Task {
            let analyzed = await Task.detached(priority: .userInitiated) {
                Self.analyzeDumpFolder(normalized, allowPreExtracted: true)
            }.value

            gameDirPath = normalized.path
            gameInfo = analyzed
            saveLauncherIni()

            if analyzed.kind == .complete {
                if analyzed.isSplitPkgLayout {
                    postNotice("Selected pre-extracted dump in Image0/Sc0 layout — flattening automatically…")
                    await mergeFolders(sources: [normalized])
                } else {
                    await verifyCompleteGameFolder()
                    if gameCheckPassed {
                        postNotice("Pre-extracted game folder ready: \(analyzed.regionBadge) v\(analyzed.version.isEmpty ? "01.21" : analyzed.version) (\(analyzed.formattedSize)).")
                    } else {
                        postNotice("Pre-extracted folder check failed: \(gameCheckMessage)", isError: true)
                    }
                }
            } else {
                gameCheckPassed = false
                gameCheckMessage = analyzed.statusSummary
                postNotice("Invalid pre-extracted folder '\(normalized.lastPathComponent)': \(analyzed.statusSummary)", isError: true)
            }
        }
    }

    func selectGameFolder(slot: GameSlotTarget) {
        let current: String
        let prompt: String
        switch slot {
        case .merged:
            current = gameDirPath
            prompt = "Select Merged CTR v1.21 Game Folder (or Base / Update Dump)"
        case .base:
            current = baseDirPath
            prompt = "Select CTR Base Game Dump (CUSA13795 or CUSA14876)"
        case .update:
            current = updateDirPath
            prompt = "Select CTR Update 1.21 Dump"
        }

        guard let rawPicked = chooseFolder(title: prompt, startingAt: current) else { return }
        let normalized = Self.resolveGameRoot(rawPicked)
        clearNotice()
        let allowPre = isPreExtractedInstall

        Task {
            let analyzed = await Task.detached(priority: .userInitiated) {
                Self.analyzeDumpFolder(normalized, allowPreExtracted: allowPre)
            }.value

            // Always assign to the slot the user clicked AND auto-populate Base/Update when appropriate
            switch analyzed.kind {
            case .complete:
                gameDirPath = normalized.path
                gameInfo = analyzed
                if slot == .base {
                    baseDirPath = normalized.path
                    baseInfo = analyzed
                } else if slot == .update {
                    updateDirPath = normalized.path
                    updateInfo = analyzed
                }
                saveLauncherIni()
                if analyzed.isSplitPkgLayout {
                    postNotice("Selected complete v01.21 dump in Image0/Sc0 PKG layout — flattening automatically…")
                    await mergeFolders(sources: [normalized])
                } else {
                    await verifyCompleteGameFolder()
                    if gameCheckPassed {
                        postNotice("Game folder verified and ready: \(analyzed.regionBadge) v\(analyzed.version) (\(analyzed.formattedSize)).")
                    } else {
                        postNotice("Game folder check failed: \(gameCheckMessage)", isError: true)
                    }
                }
            case .base:
                baseDirPath = normalized.path
                baseInfo = analyzed
                if slot == .merged {
                    gameDirPath = normalized.path
                    gameInfo = analyzed
                    gameCheckPassed = false
                    gameCheckMessage = analyzed.statusSummary
                    postNotice("Selected Base Game v\(analyzed.version) (\(analyzed.regionBadge)). You also need Update 01.21 — select Update 01.21 below to merge them.", isError: true)
                } else {
                    postNotice("Selected Base Game: \(analyzed.regionBadge) v\(analyzed.version) (\(analyzed.formattedSize)).")
                }
                saveLauncherIni()
            case .update:
                updateDirPath = normalized.path
                updateInfo = analyzed
                if slot == .merged {
                    gameDirPath = normalized.path
                    gameInfo = analyzed
                    gameCheckPassed = false
                    gameCheckMessage = analyzed.statusSummary
                    postNotice("Selected Update 01.21 patch folder (\(analyzed.formattedSize)). Select your Base Game folder below to merge them into a complete v01.21 folder.", isError: true)
                } else {
                    postNotice("Selected Update 01.21: \(analyzed.regionBadge) (\(analyzed.formattedSize)).")
                }
                saveLauncherIni()
            default:
                switch slot {
                case .merged:
                    gameDirPath = normalized.path
                    gameInfo = analyzed
                    gameCheckPassed = false
                    gameCheckMessage = analyzed.statusSummary
                case .base:
                    baseDirPath = normalized.path
                    baseInfo = analyzed
                case .update:
                    updateDirPath = normalized.path
                    updateInfo = analyzed
                }
                saveLauncherIni()
                postNotice("Invalid game folder '\(normalized.lastPathComponent)': \(analyzed.statusSummary)", isError: true)
            }
        }
    }

    enum GameSlotTarget {
        case merged
        case base
        case update
    }

    func inspectGameFolders(verifyAndReload: Bool = true) async {
        let gPath = gameDirPath
        let bPath = baseDirPath
        let uPath = updateDirPath
        let allowPre = isPreExtractedInstall

        let (gInfo, bInfo, uInfo) = await Task.detached(priority: .utility) { () async -> (GameFolderInfo, GameFolderInfo, GameFolderInfo) in
            struct FolderRequest: Hashable {
                let path: String
                let allowPreExtracted: Bool
            }

            let gKey = gPath.isEmpty ? nil : FolderRequest(path: gPath, allowPreExtracted: allowPre)
            let bKey = bPath.isEmpty ? nil : FolderRequest(path: bPath, allowPreExtracted: false)
            let uKey = uPath.isEmpty ? nil : FolderRequest(path: uPath, allowPreExtracted: false)

            // Deduplicate identical paths and walk distinct dump folders in parallel.
            let uniqueKeys = Set([gKey, bKey, uKey].compactMap { $0 })
            var results: [FolderRequest: GameFolderInfo] = [:]
            await withTaskGroup(of: (FolderRequest, GameFolderInfo).self) { group in
                for key in uniqueKeys {
                    group.addTask {
                        let info = Self.analyzeDumpFolder(
                            URL(fileURLWithPath: key.path),
                            allowPreExtracted: key.allowPreExtracted
                        )
                        return (key, info)
                    }
                }
                for await (key, info) in group {
                    results[key] = info
                }
            }

            return (
                gKey.flatMap { results[$0] } ?? GameFolderInfo(),
                bKey.flatMap { results[$0] } ?? GameFolderInfo(),
                uKey.flatMap { results[$0] } ?? GameFolderInfo()
            )
        }.value

        guard !Task.isCancelled else { return }
        gameInfo = gInfo
        baseInfo = bInfo
        updateInfo = uInfo

        guard verifyAndReload else { return }
        if gInfo.kind == .complete && !gInfo.isSplitPkgLayout {
            await verifyCompleteGameFolder()
        } else {
            gameCheckPassed = false
            gameCheckMessage = gInfo.statusSummary
        }
    }

    func verifyCompleteGameFolder(reloadRelated: Bool = true) async {
        guard !gameDirPath.isEmpty else {
            gameCheckPassed = false
            gameCheckMessage = "Select your CTR Nitro-Fueled v1.21 folder to begin."
            return
        }
        guard let python = envStatus.pythonPath else {
            gameCheckPassed = (gameInfo.kind == .complete)
            gameCheckMessage = gameInfo.statusSummary
            return
        }

        let checkScript = engineRootURL.appendingPathComponent("scripts/game_check.py").path
        let folder = gameDirPath
        let preExtracted = isPreExtractedInstall
        var checkEnv: [String: String] = [
            "PYTHONDONTWRITEBYTECODE": "1",
            "PYTHONNOUSERSITE": "1",
        ]
        if preExtracted {
            checkEnv["BB_SKIP_GAME_CHECK"] = "1"
        }
        let result = await Task.detached(priority: .utility) {
            Self.runCommandSync(
                executable: python,
                arguments: ["-B", "-X", "utf8", checkScript, folder],
                environmentOverrides: checkEnv
            )
        }.value

        guard !Task.isCancelled else { return }
        if result.exitCode == 0 || (preExtracted && gameInfo.kind == .complete) {
            gameCheckPassed = true
            let profile = result.output.trimmingCharacters(in: .whitespacesAndNewlines)
            let label = preExtracted ? "Pre-extracted installation ready" : "Verified"
            let ver = gameInfo.version.isEmpty ? "01.21" : gameInfo.version
            gameCheckMessage = "\(label): \(gameInfo.regionBadge) v\(ver) (\((profile.isEmpty || result.exitCode != 0) ? "ctr" : profile)) — \(gameInfo.formattedSize)"
        } else {
            gameCheckPassed = false
            gameCheckMessage = result.output.trimmingCharacters(in: .whitespacesAndNewlines)
        }
        if reloadRelated {
            reloadPatches()
            reloadSaves()
            if isOnlineEnabled {
                gameIni.load(from: gameIniURL)
                if onlineNicknameValidation.isValid {
                    checkOnlineNicknameAvailability()
                }
                if cloudSavesLoaded {
                    refreshCloudSaves()
                }
            }
        }
    }

    var canMergeBaseAndUpdate: Bool {
        baseInfo.kind == .base && updateInfo.kind == .update && baseInfo.titleID == updateInfo.titleID && !isMerging
    }

    func mergeBaseAndUpdate() {
        guard canMergeBaseAndUpdate else { return }
        let baseURL = URL(fileURLWithPath: baseDirPath)
        let updateURL = URL(fileURLWithPath: updateDirPath)
        Task {
            await mergeFolders(sources: [baseURL, updateURL])
        }
    }

    private func mergeFolders(sources: [URL]) async {
        guard let first = sources.first else { return }
        isMerging = true
        mergeCompletedFiles = 0
        mergeTotalFiles = 0
        clearNotice()

        let title = activeTitleID
        let parent = first.deletingLastPathComponent()
        var target = parent.appendingPathComponent("\(title)-1.21", isDirectory: true)
        if sources.contains(target) || target.path == gameDirPath {
            target = parent.appendingPathComponent("\(title)-1.21-merged", isDirectory: true)
        }

        appendLog("Merging \(sources.map(\.lastPathComponent).joined(separator: " + ")) -> \(target.path)...")

        let outcome = await Task.detached(priority: .userInitiated) { () -> Result<(URL, Int, Int), Error> in
            let fm = FileManager.default
            // Deduplicate overlapping base/update entries so replaced files aren't linked or copied twice.
            let allEntries = Self.deduplicatedLayoutEntries(for: sources)

            let total = allEntries.count
            await MainActor.run {
                self.mergeTotalFiles = total
            }

            var createdDirs: Set<String> = []
            var copiedCount = 0
            let clock = ContinuousClock()
            var lastProgressUpdate = clock.now
            do {
                for (index, item) in allEntries.enumerated() {
                    let dest = target.appendingPathComponent(item.relativePath)
                    let destDir = dest.deletingLastPathComponent()
                    if createdDirs.insert(destDir.path).inserted {
                        try fm.createDirectory(at: destDir, withIntermediateDirectories: true)
                    }
                    if fm.fileExists(atPath: dest.path) {
                        try fm.removeItem(at: dest)
                    }
                    do {
                        try fm.linkItem(at: item.source, to: dest)
                    } catch {
                        try fm.copyItem(at: item.source, to: dest)
                        copiedCount += 1
                    }
                    let done = index + 1
                    let now = clock.now
                    if done == total || now - lastProgressUpdate >= .milliseconds(50) {
                        lastProgressUpdate = now
                        await MainActor.run {
                            self.mergeCompletedFiles = done
                        }
                    }
                }
                return .success((target, total, copiedCount))
            } catch {
                return .failure(error)
            }
        }.value

        isMerging = false
        switch outcome {
        case .success(let (mergedURL, total, copied)):
            gameDirPath = mergedURL.path
            saveLauncherIni()
            appendLog("Merged \(total) files into \(mergedURL.path) (\(copied) copied across volumes).")
            postNotice("Successfully prepared \(mergedURL.lastPathComponent) (\(total) files).")
            await inspectGameFolders()
        case .failure(let error):
            postNotice("Merge failed: \(error.localizedDescription)", isError: true)
            appendLog("Merge error: \(error.localizedDescription)")
        }
    }

    // MARK: - Build Native Apple Silicon Runtime (arm64 JIT — No Rosetta 2)

    var contentKeyFilePath: String {
        launcherIni.string("content_key_file")
    }

    var hasConfiguredContentKeyFile: Bool {
        let path = contentKeyFilePath.trimmingCharacters(in: .whitespacesAndNewlines)
        return !path.isEmpty && FileManager.default.fileExists(atPath: path)
    }

    func chooseContentKeyFile() {
        let panel = NSOpenPanel()
        panel.title = "Select OCTR Content Key File (SACREDFIRE_CONTENT_KEY_FILE)"
        panel.message = "Optional: select an OCTRENC1 key file to embed when building the native arm64 runtime for official encrypted server tracks."
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let picked = panel.url else { return }
        launcherIni.set("content_key_file", picked.path)
        saveLauncherIni()
        postNotice("Configured OCTR content key file '\(picked.lastPathComponent)'. Click 'Build Native arm64 Runtime' to rebuild with key support.")
    }

    func clearContentKeyFile() {
        launcherIni.erase("content_key_file")
        saveLauncherIni()
        postNotice("Cleared configured OCTR content key file.")
    }

    func buildMacRuntime(installDepsFirst: Bool = false) {
        guard !isBuildingEngine, !isGameRunning else { return }
        guard envStatus.isSupportedNativeHost else {
            postNotice("Apple Silicon (native arm64 without Rosetta 2) is required to build and run.", isError: true)
            return
        }
        isBuildingEngine = true
        selectedSection = .logs
        clearConsole()
        let scriptName = installDepsFirst ? "tools/setup_mac_deps.sh" : "build.sh"
        appendLog("=== Running \(scriptName) [native Apple Silicon arm64] in \(engineRootURL.path) ===")

        let scriptURL = engineRootURL.appendingPathComponent(scriptName)
        let rootURL = engineRootURL
        var buildEnv: [String: String] = [
            "PATH": LauncherDefaults.childProcessPATH,
            "BB_ARCH": "arm64",
        ]
        if !installDepsFirst && hasConfiguredContentKeyFile {
            let keyPath = contentKeyFilePath.trimmingCharacters(in: .whitespacesAndNewlines)
            buildEnv["SACREDFIRE_CONTENT_KEY_FILE"] = keyPath
            appendLog("Using SACREDFIRE_CONTENT_KEY_FILE=\(keyPath)")
        }

        Task {
            let code = await runStreamingProcess(
                executable: "/bin/bash",
                arguments: [scriptURL.path],
                currentDirectory: rootURL,
                environmentOverrides: buildEnv
            )
            isBuildingEngine = false
            await probeEnvironment()
            refreshOnlineContentStatus()
            if code == 0 {
                postNotice(installDepsFirst
                    ? "Native Apple Silicon (arm64) dependencies bootstrapped!"
                    : "Native Apple Silicon (arm64) runtime built successfully!")
            } else {
                postNotice("\(scriptName) exited with code \(code). Check Console Log for details.", isError: true)
            }
        }
    }

    // MARK: - Launch & Stop CTR Nitro-Fueled

    var canLaunchGame: Bool {
        return !isGameRunning && !isMerging && !isBuildingEngine && !isPrecompilingShaders
            && envStatus.isSupportedNativeHost
            && envStatus.arm64SacredfireBinaryPath != nil
            && gameInfo.kind == .complete
            && !gameInfo.isSplitPkgLayout
            && envStatus.pythonPath != nil
    }

    var canPrecompileShaders: Bool {
        return !isGameRunning && !isMerging && !isBuildingEngine && !isPrecompilingShaders
            && envStatus.isSupportedNativeHost
            && envStatus.arm64SacredfireBinaryPath != nil
    }

    var shaderCacheSummaryText: String {
        if shaderCachePipelineCount == 0 && shaderCacheSizeBytes == 0 {
            return "Empty (shaders cache automatically as you play)"
        }
        let sizeStr = ByteCountFormatter.string(fromByteCount: shaderCacheSizeBytes, countStyle: .file)
        return "\(shaderCachePipelineCount) cached pipelines (\(sizeStr))"
    }

    func launchGame(clearShaderCache: Bool = false) {
        guard envStatus.isSupportedNativeHost else {
            postNotice("Native Apple Silicon (arm64) without Rosetta 2 is required to run CTR Nitro-Fueled.", isError: true)
            return
        }
        guard canLaunchGame, let pythonPath = envStatus.pythonPath, let arm64BinPath = envStatus.arm64SacredfireBinaryPath else {
            if envStatus.arm64SacredfireBinaryPath == nil {
                postNotice("Native arm64 sacredfire binary is not built yet — open 'Mac Port & Build' and click 'Build Native arm64 Runtime'.", isError: true)
            }
            return
        }

        saveGameIni()
        saveLauncherIni()

        if isOnlineEnabled {
            let check = onlineNicknameValidation
            if !check.isValid {
                selectedSection = .online
                postNotice("Online mode requires signing in to an OCTR account or setting a valid nickname: \(check.message)", isError: true)
                return
            }
            if onlineAccountRequired && !isSignedInToOnlineAccount {
                selectedSection = .online
                postNotice("\(effectiveOnlineServer) requires signing in with an OCTR account before playing online.", isError: true)
                return
            }
            if onlineNickAvailability.blocksOnlineLaunch {
                selectedSection = .online
                switch onlineNickAvailability {
                case .taken(let host, let linked, _, _):
                    let hint = linked
                        ? "Use 'Sign in / Create Account' or import your original ryunet_online.key, or pick another nickname."
                        : "Choose a different nickname, or import your original ryunet_online.key if you own this nickname on another PC."
                    postNotice("Nickname '\(effectiveOnlineNickname)' is already taken by another key on \(host). \(hint)", isError: true)
                case .banned(let host, let reason):
                    postNotice("RyuNET server \(host) refused this account/Mac: \(reason)", isError: true)
                case .reserved(let host), .invalid(let host):
                    postNotice("RyuNET server \(host) does not accept the nickname '\(effectiveOnlineNickname)'. Choose another nickname.", isError: true)
                default:
                    postNotice("Cannot launch online with the current nickname.", isError: true)
                }
                return
            }
        }

        clearNotice()
        clearConsole()
        isGameRunning = true
        lastStatusLine = "Launching CTR Nitro-Fueled (Native Apple Silicon arm64 JIT)..."

        // Graphics mode: Automatic follows the hardware at every launch; a preset's values are
        // written before the environment below reads them.
        let graphicsPreset = effectiveGraphicsPreset
        if let preset = graphicsPreset,
           GraphicsMode.applyPreset(preset, hardware: hardwareProfile, to: &gameIni) {
            saveGameIni()
        }

        let renderRes = gameIni.string("render_res", default: LauncherDefaults.renderResolution)
        let unlockedFPS = isUnlockedFrameRateEnabled
        let effectivePresentMode = launcherIni.string("present_mode", default: LauncherDefaults.presentMode)
        let driverChoice = GraphicsDriverChoice(rawValue: launcherIni.string("graphics_driver", default: "auto")) ?? .automatic

        var env: [String: String] = [
            "PATH": LauncherDefaults.childProcessPATH,
            "BB_ARCH": "arm64",
            "BB_GAME_DIR": gameDirPath,
            "BB_DATA_DIR": dataRootURL.path,
            "BB_USER_DIR": dataRootURL.appendingPathComponent("user").path,
            "BB_CONFIG": gameIniURL.path,
            "BB_PATCHES_CONFIG": patchesJsonURL.path,
            "BB_DLC_DIR": dataRootURL.appendingPathComponent("dlc").path,
            "BB_MODS_DIR": dataRootURL.appendingPathComponent("mods").path,
            "BB_MODS_CONFIG": dataRootURL.appendingPathComponent("mods.json").path,
            "BB_CONTENT_DIR": dataRootURL.appendingPathComponent("content").path,
            "BB_BUILTIN_CONTENT": isBuiltinContentEnabled ? "1" : "0",
            "BB_NEO": renderRes != "1080" ? "1" : "0",
            "BB_LANGUAGE": effectiveGameLanguageCode(),
            "BB_PRESENT_MODE": effectivePresentMode,
            "BB_UNLOCKED_FPS": unlockedFPS ? "1" : "0",
            "BB_MENU_LANGUAGE": "en",
            "BB_DLC": launcherIni.bool("dlc", default: true) ? "1" : "0",
            "BB_DLC_DISABLED": launcherIni.string("dlc_disabled"),
            "BB_GRAPHICS_DRIVER": driverChoice.rawValue,
            "BB_PAD_DEADZONE": String(min(126, max(0, Int((launcherIni.double("pad_deadzone", default: 0.06) * 127.0).rounded())))),
            "BB_PAD_DEADZONE_OUTER": String(min(127, max(1, Int((launcherIni.double("pad_deadzone_outer", default: 0.95) * 127.0).rounded())))),
            "BB_PAD_CENTER_CAL": launcherIni.bool("pad_center_cal", default: true) ? "1" : "0",
            "BB_PAD_RUMBLE": launcherIni.bool("pad_rumble", default: true) ? "1" : "0",
            "BB_PAD_TRIGGER_THRESHOLD": String(format: "%.2f", min(0.95, max(0.05, launcherIni.double("pad_trigger_threshold", default: 0.35)))),
            "BB_PAD_TRIGGER_DEADZONE": String(format: "%.2f", min(0.30, max(0.0, launcherIni.double("pad_trigger_deadzone", default: 0.05)))),
            "BB_PAD_GC_DRIFT_TRIGGERS": launcherIni.bool("pad_gc_drift_triggers", default: true) ? "1" : "0",
            "BB_PROBE": arm64BinPath,
            "PYTHONUTF8": "1",
            "PYTHONIOENCODING": "utf-8",
            "PYTHONDONTWRITEBYTECODE": "1",
            "PYTHONNOUSERSITE": "1",
        ]

        if gameIni.string("fullscreen").isEmpty,
           ProcessInfo.processInfo.environment["RECOMPLAUNCHER_MODE"]?.lowercased() == "bigpicture" {
            env["BB_FULLSCREEN"] = "1"
        }

        let aerolibCandidates = [
            engineRootURL.appendingPathComponent("out/arm64/aerolib.inl"),
            engineRootURL.appendingPathComponent("out/aerolib.inl"),
        ]
        if let bundledAerolib = aerolibCandidates.first(where: { FileManager.default.fileExists(atPath: $0.path) }) {
            env["BB_AEROLIB"] = bundledAerolib.path
        }
        let gamepad = launcherIni.string("gamepad")
        if !gamepad.isEmpty {
            env["BB_GAMEPAD"] = gamepad
        }
        if launcherIni.bool("save_log", default: false) {
            env["BB_SAVE_LOG"] = "1"
        }
        if clearShaderCache {
            env["BB_CLEAR_SHADER_CACHE"] = "1"
        }
        if isPreExtractedInstall {
            env["BB_SKIP_GAME_CHECK"] = "1"
        }
        switch memoryProfileChoice {
        case .lowMemory8GB:
            env["BB_LOW_MEMORY"] = "1"
        case .standard:
            env["BB_LOW_MEMORY"] = "0"
        case .auto:
            break
        }
        for (key, value) in GraphicsMode.engineEnvironment(for: graphicsPreset)
            where env[key] == nil && ProcessInfo.processInfo.environment[key] == nil {
            env[key] = value
        }
        let disabledTracks = gameIni.string("disabled_tracks").trimmingCharacters(in: .whitespacesAndNewlines)
        if !disabledTracks.isEmpty {
            env["BB_DISABLED_TRACKS"] = disabledTracks
        }

        // Select native arm64 KosmicKrisp (Metal 4 Vulkan 1.4) or arm64 MoltenVK ICD
        let selectedKKICD = envStatus.arm64KosmicKrispICDPath
        let selectedMVKICD = envStatus.moltenVKICDPath

        switch driverChoice {
        case .automatic, .kosmicKrisp:
            if envStatus.supportsMetal4KosmicKrisp, let kkICD = selectedKKICD {
                env["VK_DRIVER_FILES"] = kkICD
                env["VK_ICD_FILENAMES"] = kkICD
            } else if let mvkICD = selectedMVKICD {
                env["VK_DRIVER_FILES"] = mvkICD
                env["VK_ICD_FILENAMES"] = mvkICD
                env["MVK_FORCE_RETAIN"] = "1"
            }
        case .moltenVK:
            if let mvkICD = selectedMVKICD {
                env["VK_DRIVER_FILES"] = mvkICD
                env["VK_ICD_FILENAMES"] = mvkICD
                env["MVK_FORCE_RETAIN"] = "1"
            }
        }

        let runPy = engineRootURL.appendingPathComponent("run.py").path
        let rootURL = engineRootURL

        Task {
            let exitCode = await runStreamingProcess(
                executable: pythonPath,
                arguments: ["-B", "-X", "utf8", runPy],
                currentDirectory: rootURL,
                environmentOverrides: env
            )
            isGameRunning = false
            if exitCode == 0 {
                lastStatusLine = "Game exited cleanly."
            } else if exitCode == 15 || exitCode == 130 || exitCode == 143 || exitCode == 241 || exitCode == 254 {
                lastStatusLine = "Game stopped."
            } else if exitCode == 137 || exitCode == 247 {
                lastStatusLine = "Game was force-quit (SIGKILL)."
                postNotice("CTR Nitro-Fueled was force-quit (SIGKILL). Inspect Console Log if it stopped responding.", isError: true)
            } else {
                lastStatusLine = "Game exited with status \(exitCode)."
                postNotice("CTR Nitro-Fueled exited with code \(exitCode). Inspect Console Log for details.", isError: true)
            }
            reloadSaves()
            Task { await self.refreshShaderCacheStatsAsync() }
        }
    }

    func stopRunningProcess() {
        if activeProcessGroupID > 0 {
            kill(-activeProcessGroupID, SIGTERM)
        }
        activeProcess?.terminate()
        appendLog("--- Stop requested by user ---")
    }

    func refreshShaderCacheStatsAsync() async {
        let cacheRoot = dataRootURL.appendingPathComponent("user/cache")
        let titleCacheDir = cacheRoot.appendingPathComponent(activeTitleID)
        let driverCacheFile = cacheRoot.appendingPathComponent("vk_pipeline_cache.bin")
        let result = await Task.detached(priority: .utility) { () -> (Int, Int64) in
            let fm = FileManager.default
            var pipelineCount = 0
            var totalBytes: Int64 = 0
            if let entries = try? fm.contentsOfDirectory(
                at: titleCacheDir,
                includingPropertiesForKeys: [.fileSizeKey],
                options: [.skipsHiddenFiles]
            ) {
                for url in entries {
                    if url.pathExtension == "key" {
                        pipelineCount += 1
                    }
                    if let sz = try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize {
                        totalBytes += Int64(sz)
                    }
                }
            }
            if let sz = try? driverCacheFile.resourceValues(forKeys: [.fileSizeKey]).fileSize {
                totalBytes += Int64(sz)
            }
            return (pipelineCount, totalBytes)
        }.value
        shaderCachePipelineCount = result.0
        shaderCacheSizeBytes = result.1
    }

    func precompileShadersNow() {
        guard canPrecompileShaders, let arm64BinPath = envStatus.arm64SacredfireBinaryPath else {
            if envStatus.arm64SacredfireBinaryPath == nil {
                postNotice("Native arm64 sacredfire binary is not built yet — open 'Mac Port & Build' and click 'Build Native arm64 Runtime'.", isError: true)
            }
            return
        }

        saveGameIni()
        saveLauncherIni()
        clearNotice()
        isPrecompilingShaders = true
        lastStatusLine = "Precompiling cached Metal/Vulkan shaders for \(activeTitleID)..."

        let userDir = dataRootURL.appendingPathComponent("user").path
        let driverChoice = GraphicsDriverChoice(rawValue: launcherIni.string("graphics_driver", default: "auto")) ?? .automatic
        var env: [String: String] = [
            "PATH": LauncherDefaults.childProcessPATH,
            "BB_GPU_USER_DIR": userDir,
            "BB_USER_DIR": userDir,
            "BB_CONFIG": gameIniURL.path,
            "BB_GRAPHICS_DRIVER": driverChoice.rawValue,
        ]
        switch memoryProfileChoice {
        case .lowMemory8GB:
            env["BB_LOW_MEMORY"] = "1"
        case .standard:
            env["BB_LOW_MEMORY"] = "0"
        case .auto:
            break
        }

        let selectedKKICD = envStatus.arm64KosmicKrispICDPath
        let selectedMVKICD = envStatus.moltenVKICDPath
        switch driverChoice {
        case .automatic, .kosmicKrisp:
            if envStatus.supportsMetal4KosmicKrisp, let kkICD = selectedKKICD {
                env["VK_DRIVER_FILES"] = kkICD
                env["VK_ICD_FILENAMES"] = kkICD
            } else if let mvkICD = selectedMVKICD {
                env["VK_DRIVER_FILES"] = mvkICD
                env["VK_ICD_FILENAMES"] = mvkICD
                env["MVK_FORCE_RETAIN"] = "1"
            }
        case .moltenVK:
            if let mvkICD = selectedMVKICD {
                env["VK_DRIVER_FILES"] = mvkICD
                env["VK_ICD_FILENAMES"] = mvkICD
                env["MVK_FORCE_RETAIN"] = "1"
            }
        }

        var args = ["--precompile-shaders", "--serial", activeTitleID, "--user", userDir]
        if !gameDirPath.isEmpty {
            args.append(contentsOf: ["--app0", gameDirPath])
        }

        let rootURL = engineRootURL
        Task {
            let exitCode = await runStreamingProcess(
                executable: arm64BinPath,
                arguments: args,
                currentDirectory: rootURL,
                environmentOverrides: env
            )
            isPrecompilingShaders = false
            await refreshShaderCacheStatsAsync()
            if exitCode == 0 {
                let summary = consoleLines.last(where: { $0.text.contains("GPU: shader cache ready") })?.text
                lastStatusLine = summary ?? "Shader precompilation complete."
                postNotice(summary ?? "Precompiled \(shaderCachePipelineCount) cached shaders for \(activeTitleID).")
            } else {
                lastStatusLine = "Shader precompilation exited with status \(exitCode)."
                postNotice("Shader precompilation exited with code \(exitCode). Inspect Console Log for details.", isError: true)
            }
        }
    }

    func clearShaderCacheNow() {
        let cacheRoot = dataRootURL.appendingPathComponent("user/cache")
        let cacheDir = cacheRoot.appendingPathComponent(activeTitleID)
        let driverCache = cacheRoot.appendingPathComponent("vk_pipeline_cache.bin")
        let driverCacheTmp = cacheRoot.appendingPathComponent("vk_pipeline_cache.bin.tmp")
        do {
            for target in [cacheDir, driverCache, driverCacheTmp] {
                if FileManager.default.fileExists(atPath: target.path) {
                    try FileManager.default.removeItem(at: target)
                }
            }
            Task { await self.refreshShaderCacheStatsAsync() }
            postNotice("Cleared compiled shader cache and Vulkan driver pipeline cache for \(activeTitleID).")
        } catch {
            postNotice("Could not clear shader cache: \(error.localizedDescription)", isError: true)
        }
    }

    // MARK: - Language Choices

    private static let europeanLanguages: [SettingChoice] = [
        SettingChoice(label: "English (UK)", value: "18"),
        SettingChoice(label: "Spanish (Spain)", value: "3"),
        SettingChoice(label: "French", value: "2"),
        SettingChoice(label: "German", value: "4"),
        SettingChoice(label: "Italian", value: "5"),
        SettingChoice(label: "Arabic", value: "21"),
    ]

    private static let americasLanguages: [SettingChoice] = [
        SettingChoice(label: "English (US)", value: "1"),
        SettingChoice(label: "Spanish (Latin America)", value: "20"),
        SettingChoice(label: "French", value: "2"),
        SettingChoice(label: "Portuguese (Brazil)", value: "17"),
    ]

    var availableGameLanguages: [SettingChoice] {
        isEuropeanEdition ? Self.europeanLanguages : Self.americasLanguages
    }

    func effectiveGameLanguageCode() -> String {
        let saved = launcherIni.string("language")
        let valid = Set(availableGameLanguages.map(\.value))
        if valid.contains(saved) {
            return saved
        }
        return isEuropeanEdition ? "18" : "1"
    }

    // MARK: - RyuNET Online Multiplayer

    var isOnlineEnabled: Bool {
        gameIni.bool("online", default: false)
    }

    var isCloudSyncEnabled: Bool {
        gameIni.bool("cloud_sync", default: true)
    }

    func setCloudSyncEnabled(_ enabled: Bool) {
        gameIni.setBool("cloud_sync", enabled)
        saveGameIni()
    }

    var offlineSeasonTheme: SeasonThemeChoice {
        let raw = gameIni.string("theme", default: "default").trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        return SeasonThemeChoice(rawValue: raw) ?? .default
    }

    func setOfflineSeasonTheme(_ choice: SeasonThemeChoice) {
        if choice == .default {
            gameIni.erase("theme")
        } else {
            gameIni.set("theme", choice.rawValue)
        }
        saveGameIni()
    }

    var titleThemeMode: TitleThemeChoice {
        let raw = gameIni.string("title_theme").trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        return TitleThemeChoice(rawValue: raw) ?? .auto
    }

    func setTitleThemeMode(_ choice: TitleThemeChoice) {
        if choice == .auto {
            gameIni.erase("title_theme")
        } else {
            gameIni.set("title_theme", choice.rawValue)
        }
        saveGameIni()
    }

    var isBuiltinContentEnabled: Bool {
        gameIni.bool("builtin_content", default: true)
    }

    func setBuiltinContentEnabled(_ enabled: Bool) {
        gameIni.setBool("builtin_content", enabled)
        saveGameIni()
        if let current = onlineContentStatus {
            let oldPack = current.builtinPack
            let updatedPack = BuiltinContentPackStatus(
                component: oldPack.component,
                filename: oldPack.filename,
                version: oldPack.version,
                titleID: oldPack.titleID,
                expectedSize: oldPack.expectedSize,
                installed: oldPack.installed,
                enabled: enabled,
                path: oldPack.path
            )
            onlineContentStatus = OnlineContentStatusSnapshot(
                contentKeyReady: current.contentKeyReady,
                titleID: current.titleID,
                contentDir: current.contentDir,
                tracksDir: current.tracksDir,
                manifestReachable: current.manifestReachable,
                liveEvent: current.liveEvent,
                builtinPack: updatedPack,
                tracks: current.tracks
            )
        }
    }

    var effectiveOnlineNickname: String {
        let name = gameIni.string("online_name").trimmingCharacters(in: .whitespacesAndNewlines)
        if !name.isEmpty { return name }
        let userName = gameIni.string("user_name").trimmingCharacters(in: .whitespacesAndNewlines)
        if !userName.isEmpty && OnlineNicknameValidator.validate(userName).isValid {
            return userName
        }
        return gameIni.string("online_id").trimmingCharacters(in: .whitespacesAndNewlines)
    }

    var onlineNicknameValidation: OnlineNicknameValidator.ValidationResult {
        OnlineNicknameValidator.validate(effectiveOnlineNickname)
    }

    var isSignedInToOnlineAccount: Bool {
        onlineNicknameValidation.isValid && onlineNickAvailability.isSignedInAccount
    }

    var signedInDiscordName: String {
        onlineNickAvailability.linkedDiscordName
    }

    var isOnlineAccountBusy: Bool {
        isDeviceLoginRunning || isPasswordLoginRunning || isUnlinkingDiscord
    }

    var effectiveOnlineServer: String {
        let raw = gameIni.string("online_server").trimmingCharacters(in: .whitespacesAndNewlines)
        return raw.isEmpty ? OnlineNicknameValidator.defaultServer : raw
    }

    var effectiveOnlineHTTPPort: String {
        let raw = gameIni.string("online_http_port").trimmingCharacters(in: .whitespacesAndNewlines)
        return raw.isEmpty ? OnlineNicknameValidator.defaultHTTPPort : raw
    }

    var onlineKeyURL: URL {
        dataRootURL.appendingPathComponent("ryunet_online.key")
    }

    var onlineKeyExists: Bool {
        FileManager.default.fileExists(atPath: onlineKeyURL.path)
    }

    func openRyuNetWebPortal(_ page: RyuNetPortalPage) {
        guard let url = RyuNetPortal.url(
            for: page,
            rawHost: effectiveOnlineServer,
            nickname: effectiveOnlineNickname
        ) else {
            postNotice("Could not build web portal URL for '\(effectiveOnlineServer)'.", isError: true)
            return
        }
        NSWorkspace.shared.open(url)
    }

    func revealOnlineKeyInFinder() {
        if onlineKeyExists {
            NSWorkspace.shared.activateFileViewerSelecting([onlineKeyURL])
        } else {
            NSWorkspace.shared.open(dataRootURL)
        }
    }

    func exportOnlineKey() {
        guard let key = Self.readKeyFile(at: onlineKeyURL) else {
            postNotice("No ryunet_online.key exists yet — sign in or launch online first.", isError: true)
            return
        }
        let panel = NSSavePanel()
        panel.title = "Export RyuNET Account Key (ryunet_online.key)"
        panel.message = "Keep this file private. Anyone with this key can sign in as your unlinked nickname."
        panel.nameFieldStringValue = "ryunet_online.key"
        guard panel.runModal() == .OK, let dest = panel.url else { return }

        do {
            try (key + "\n").write(to: dest, atomically: true, encoding: .utf8)
            postNotice("Exported ryunet_online.key to '\(dest.lastPathComponent)'.")
        } catch {
            postNotice("Could not export ryunet_online.key: \(error.localizedDescription)", isError: true)
        }
    }

    func importOnlineKey() {
        let panel = NSOpenPanel()
        panel.title = "Import Existing RyuNET Account Key (ryunet_online.key)"
        panel.message = "Select your 64-character hex ryunet_online.key file from another PC or installation."
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let picked = panel.url else { return }

        guard let raw = try? String(contentsOf: picked, encoding: .utf8) else {
            postNotice("Could not read '\(picked.lastPathComponent)'.", isError: true)
            return
        }
        let cleaned = raw.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard Self.isValidHexKey(cleaned) else {
            postNotice("Invalid RyuNET key file: expected a 64-character hexadecimal key (ryunet_online.key).", isError: true)
            return
        }

        // Preserve any previous key in ryunet_online_keys.txt before replacing ryunet_online.key
        if let existing = Self.readKeyFile(at: onlineKeyURL) {
            Self.rememberOnlineKey(existing, in: dataRootURL)
        }
        guard Self.writeOnlineKey(cleaned, in: dataRootURL) else {
            postNotice("Could not save ryunet_online.key in \(dataRootURL.path).", isError: true)
            return
        }
        postNotice("Imported ryunet_online.key — verifying nickname ownership with \(effectiveOnlineServer)...")
        checkOnlineNicknameAvailability()
    }

    func checkOnlineNicknameAvailability(debounced: Bool = false) {
        nickCheckTask?.cancel()
        let nick = effectiveOnlineNickname
        let validation = OnlineNicknameValidator.validate(nick)
        guard validation.isValid else {
            isCheckingOnlineNick = false
            onlineNickAvailability = .unchecked
            onlineAvatarImage = nil
            avatarCacheKey = ""
            return
        }

        let rawHost = effectiveOnlineServer
        let port = effectiveOnlineHTTPPort
        let dataRoot = dataRootURL

        isCheckingOnlineNick = true
        onlineNickAvailability = .checking

        nickCheckTask = Task {
            if debounced {
                try? await Task.sleep(for: .milliseconds(450))
                if Task.isCancelled { return }
            }
            let probe = await Self.probeRyuNetNickname(
                nick: nick,
                rawHost: rawHost,
                port: port,
                dataRoot: dataRoot
            )
            if Task.isCancelled { return }
            onlineAccountRequired = probe.accountRequired

            // If the account was renamed on https://octr.ryu7w7.xyz/cuenta/, follow the new nickname.
            if let renamed = probe.renamedNick,
               renamed != nick,
               OnlineNicknameValidator.validate(renamed).isValid {
                gameIni.set("online_name", renamed)
                gameIni.set("user_name", renamed)
                gameIni.erase("online_id")
                saveGameIni()
                postNotice("Your OCTR account was renamed on the web — updated nickname to '\(renamed)'.")
                checkOnlineNicknameAvailability()
                return
            }

            isCheckingOnlineNick = false
            onlineNickAvailability = probe.availability
            if probe.availability.isHealthy {
                refreshOnlineAvatar()
            } else {
                onlineAvatarImage = nil
                avatarCacheKey = ""
            }
        }
    }

    private func applySignedInNickname(_ nick: String, statusMessage: String) {
        let cleaned = nick.trimmingCharacters(in: .whitespacesAndNewlines)
        if !cleaned.isEmpty {
            gameIni.set("online_name", cleaned)
            gameIni.set("user_name", cleaned)
            gameIni.erase("online_id")
        }
        if !isOnlineEnabled {
            gameIni.setBool("online", true)
            gameIni.setBool("patch_online_key", true)
            reloadPatches()
        }
        saveGameIni()
        deviceLoginError = false
        deviceLoginStatus = statusMessage
        postNotice(statusMessage)
        avatarCacheKey = ""
        checkOnlineNicknameAvailability()
        refreshOnlineAnnouncement()
        if cloudSavesLoaded {
            refreshCloudSaves()
        }
    }

    func copyDeviceLoginURL() {
        guard !deviceLoginURL.isEmpty else { return }
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(deviceLoginURL, forType: .string)
        postNotice("Copied OCTR sign-in link to clipboard.")
    }

    func reopenDeviceLoginURL() {
        guard !deviceLoginURL.isEmpty, let url = URL(string: deviceLoginURL) else { return }
        NSWorkspace.shared.open(url)
    }

    func startRyuNetDeviceLogin() {
        guard !isOnlineAccountBusy else { return }
        deviceLoginTask?.cancel()
        isDeviceLoginRunning = true
        deviceLoginError = false
        deviceLoginCode = ""
        deviceLoginURL = ""
        deviceLoginStatus = "Contacting \(effectiveOnlineServer) to start web sign-in..."

        let rawHost = effectiveOnlineServer
        let port = effectiveOnlineHTTPPort
        let dataRoot = dataRootURL

        deviceLoginTask = Task {
            let keyHex = Self.ensureOrReadOnlineKey(in: dataRoot)
            guard !keyHex.isEmpty else {
                isDeviceLoginRunning = false
                deviceLoginError = true
                deviceLoginStatus = "Could not create or read ryunet_online.key."
                return
            }

            let startResp = await Self.ryuNetJSONRequest(
                rawHost: rawHost,
                port: port,
                path: "/ryunet/device/start",
                method: "POST",
                formBody: "",
                keyHex: keyHex,
                registerKey: true
            )
            if Task.isCancelled { return }

            guard let obj = startResp.json,
                  let code = obj["code"] as? String, !code.isEmpty,
                  let urlStr = obj["url"] as? String, urlStr.hasPrefix("http"),
                  let url = URL(string: urlStr) else {
                let serverErr = (startResp.json?["error"] as? String) ?? ""
                isDeviceLoginRunning = false
                deviceLoginError = true
                if serverErr.hasPrefix("banned") {
                    deviceLoginStatus = "This Mac cannot sign in on \(rawHost)."
                } else if startResp.json == nil {
                    deviceLoginStatus = "Could not reach \(rawHost): \(startResp.error ?? "no answer")."
                } else {
                    deviceLoginStatus = "This server does not support web account sign-in yet — enter a free nickname below."
                }
                return
            }

            let pollInterval = max(2, min(10, (obj["interval"] as? Int) ?? 3))
            let expiresIn = max(60, min(900, (obj["expiresIn"] as? Int) ?? 600))
            let maxAttempts = max(1, expiresIn / pollInterval)

            deviceLoginCode = code
            deviceLoginURL = urlStr
            let opened = NSWorkspace.shared.open(url)
            if opened {
                deviceLoginStatus = "Opened \(RyuNetPortal.cleanHost(rawHost)) in your browser (code: \(code)). Sign in with Discord or create your account to authorize this Mac..."
            } else {
                NSPasteboard.general.clearContents()
                NSPasteboard.general.setString(urlStr, forType: .string)
                deviceLoginStatus = "Could not open browser automatically — the sign-in link was copied to your clipboard (code: \(code))."
            }

            let encodedCode = code.addingPercentEncoding(withAllowedCharacters: .urlQueryAllowed) ?? code
            let pollPath = "/ryunet/device/poll?code=\(encodedCode)"

            for _ in 0..<maxAttempts {
                try? await Task.sleep(for: .seconds(pollInterval))
                if Task.isCancelled { return }

                let pollResp = await Self.ryuNetJSONRequest(
                    rawHost: rawHost,
                    port: port,
                    path: pollPath,
                    method: "POST",
                    formBody: "",
                    keyHex: keyHex,
                    registerKey: true
                )
                if Task.isCancelled { return }

                let status = (pollResp.json?["status"] as? String) ?? ""
                if status == "approved" {
                    let recoveredNick = ((pollResp.json?["nick"] as? String) ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
                    isDeviceLoginRunning = false
                    deviceLoginCode = ""
                    deviceLoginURL = ""
                    let msg = recoveredNick.isEmpty
                        ? "Signed in on \(RyuNetPortal.cleanHost(rawHost))."
                        : "Signed in — this Mac now plays as '\(recoveredNick)'."
                    applySignedInNickname(recoveredNick, statusMessage: msg)
                    return
                }
                if status == "expired" {
                    break
                }
            }

            if !Task.isCancelled {
                isDeviceLoginRunning = false
                deviceLoginError = true
                deviceLoginCode = ""
                deviceLoginURL = ""
                deviceLoginStatus = "Sign-in code expired — click 'Sign in / Create Account' to try again."
            }
        }
    }

    func cancelRyuNetDeviceLogin() {
        deviceLoginTask?.cancel()
        deviceLoginTask = nil
        isDeviceLoginRunning = false
        deviceLoginCode = ""
        deviceLoginURL = ""
        deviceLoginError = false
        deviceLoginStatus = "Sign-in cancelled."
    }

    func startRyuNetPasswordLogin(nickname: String, password: String) {
        let trimmedNick = nickname.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !isOnlineAccountBusy, !trimmedNick.isEmpty, !password.isEmpty else { return }

        let rawHost = effectiveOnlineServer
        let host = RyuNetPortal.cleanHost(rawHost)
        if RyuNetPortal.isBareIPAddress(host) {
            deviceLoginError = true
            deviceLoginStatus = "Password sign-in only travels over HTTPS and requires a server domain name (not an IP address). Use 'Sign in / Create Account' instead."
            return
        }

        let port = effectiveOnlineHTTPPort
        let dataRoot = dataRootURL
        isPasswordLoginRunning = true
        deviceLoginError = false
        deviceLoginStatus = "Signing in as '\(trimmedNick)' on \(host) over HTTPS..."

        Task {
            let keyHex = Self.ensureOrReadOnlineKey(in: dataRoot)
            guard !keyHex.isEmpty else {
                isPasswordLoginRunning = false
                deviceLoginError = true
                deviceLoginStatus = "Could not create or read ryunet_online.key."
                return
            }

            let payload: [String: String] = ["nick": trimmedNick, "password": password]
            guard let jsonData = try? JSONSerialization.data(withJSONObject: payload) else {
                isPasswordLoginRunning = false
                deviceLoginError = true
                deviceLoginStatus = "Could not encode sign-in request."
                return
            }

            let resp = await Self.ryuNetJSONRequest(
                rawHost: rawHost,
                port: port,
                path: "/ryunet/account/login",
                method: "POST",
                jsonBody: jsonData,
                keyHex: keyHex,
                registerKey: true,
                httpsOnly: true
            )

            isPasswordLoginRunning = false
            let status = (resp.json?["status"] as? String) ?? ""
            let err = (resp.json?["error"] as? String) ?? ""
            if status == "ok" {
                let accountNick = ((resp.json?["nick"] as? String) ?? trimmedNick).trimmingCharacters(in: .whitespacesAndNewlines)
                applySignedInNickname(accountNick, statusMessage: "Signed in — this Mac now plays as '\(accountNick)'.")
                return
            }

            deviceLoginError = true
            if err == "wrong" {
                deviceLoginStatus = "Wrong nickname or password."
            } else if err == "too_many" {
                deviceLoginStatus = "Too many attempts — wait 15 minutes before trying again."
            } else if err == "banned" || err.hasPrefix("banned") {
                deviceLoginStatus = "This Mac cannot sign in on \(host)."
            } else if resp.json == nil {
                deviceLoginStatus = "Could not reach \(host) over HTTPS: \(resp.error ?? "no answer")."
            } else {
                deviceLoginStatus = "The server did not accept the sign-in (\(err.isEmpty ? "HTTP \(resp.statusCode)" : err))."
            }
        }
    }

    func signOutRyuNetAccount() {
        deviceLoginTask?.cancel()
        deviceLoginTask = nil
        nickCheckTask?.cancel()
        avatarFetchTask?.cancel()
        cloudSavesTask?.cancel()

        isDeviceLoginRunning = false
        isPasswordLoginRunning = false
        deviceLoginCode = ""
        deviceLoginURL = ""
        deviceLoginError = false
        deviceLoginStatus = ""

        gameIni.erase("online_name")
        gameIni.erase("online_id")
        gameIni.erase("user_name")
        saveGameIni()

        onlineNickAvailability = .unchecked
        onlineAvatarImage = nil
        avatarCacheKey = ""
        cloudSaves = []
        cloudSavesLoaded = false
        cloudSaveStatus = ""
        cloudSaveError = false
        postNotice("Signed out on this Mac. Your account, Wumpa Coins, trophies, and cloud saves remain safely stored on \(RyuNetPortal.cleanHost(effectiveOnlineServer)).")
    }

    func unlinkRyuNetDiscord() {
        let nick = effectiveOnlineNickname
        guard !isOnlineAccountBusy, OnlineNicknameValidator.validate(nick).isValid else { return }

        let rawHost = effectiveOnlineServer
        let port = effectiveOnlineHTTPPort
        let dataRoot = dataRootURL
        isUnlinkingDiscord = true
        deviceLoginError = false
        deviceLoginStatus = "Unlinking Discord from '\(nick)' on \(RyuNetPortal.cleanHost(rawHost))..."

        Task {
            let keyHex = Self.ensureOrReadOnlineKey(in: dataRoot)
            let encoded = nick.addingPercentEncoding(withAllowedCharacters: .urlQueryAllowed) ?? nick
            let resp = await Self.ryuNetJSONRequest(
                rawHost: rawHost,
                port: port,
                path: "/ryunet/discord/unlink",
                method: "POST",
                formBody: "nick=\(encoded)",
                keyHex: keyHex.isEmpty ? nil : keyHex
            )

            isUnlinkingDiscord = false
            if (resp.json?["unlinked"] as? Bool) == true {
                deviceLoginError = false
                deviceLoginStatus = "Unlinked Discord from '\(nick)'. You can now change your nickname or link another account."
                postNotice("Unlinked Discord from '\(nick)'.")
                avatarCacheKey = ""
                onlineAvatarImage = nil
                checkOnlineNicknameAvailability()
            } else {
                deviceLoginError = true
                deviceLoginStatus = "Could not unlink Discord on \(RyuNetPortal.cleanHost(rawHost)): \(resp.error ?? "request refused")."
            }
        }
    }

    func refreshOnlineAvatar(force: Bool = false) {
        let nick = effectiveOnlineNickname
        guard OnlineNicknameValidator.validate(nick).isValid else {
            onlineAvatarImage = nil
            avatarCacheKey = ""
            return
        }
        let rawHost = effectiveOnlineServer
        let port = effectiveOnlineHTTPPort
        let host = RyuNetPortal.cleanHost(rawHost)
        let cacheKey = "\(host)|\(nick)"
        if !force && avatarCacheKey == cacheKey && onlineAvatarImage != nil {
            return
        }

        avatarFetchTask?.cancel()
        let dataRoot = dataRootURL
        avatarFetchTask = Task {
            let pngData = await Self.fetchRyuNetAvatarPNG(
                nick: nick,
                rawHost: rawHost,
                port: port,
                dataRoot: dataRoot
            )
            if Task.isCancelled { return }
            avatarCacheKey = cacheKey
            if let pngData, let image = NSImage(data: pngData) {
                onlineAvatarImage = image
            } else {
                onlineAvatarImage = nil
            }
        }
    }

    func refreshOnlineAnnouncement() {
        announcementTask?.cancel()
        let rawHost = effectiveOnlineServer
        let port = effectiveOnlineHTTPPort
        announcementTask = Task {
            let resp = await Self.ryuNetJSONRequest(
                rawHost: rawHost,
                port: port,
                path: "/ryunet/announce",
                method: "GET"
            )
            if Task.isCancelled { return }
            guard let obj = resp.json,
                  let text = obj["text"] as? String, !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
                onlineAnnouncement = nil
                return
            }
            let rawID: String
            if let s = obj["id"] as? String {
                rawID = s
            } else if let n = obj["id"] as? Int {
                rawID = String(n)
            } else {
                rawID = "0"
            }
            let expiresIn = (obj["expires_in"] as? Int) ?? 0
            if rawID.isEmpty || rawID == "0" || expiresIn <= 0 {
                onlineAnnouncement = nil
                return
            }
            let level = (obj["level"] as? String) ?? "info"
            onlineAnnouncement = OnlineServerAnnouncement(
                id: rawID,
                text: text.trimmingCharacters(in: .whitespacesAndNewlines),
                level: level,
                expiresIn: expiresIn
            )
        }
    }

    func refreshCloudSaves() {
        let nick = effectiveOnlineNickname
        guard OnlineNicknameValidator.validate(nick).isValid else {
            cloudSaves = []
            cloudSavesLoaded = false
            cloudSaveError = true
            cloudSaveStatus = "Sign in to your OCTR account (Online tab) to view cloud saves."
            return
        }
        cloudSavesTask?.cancel()
        isLoadingCloudSaves = true
        cloudSaveError = false
        cloudSaveStatus = "Fetching cloud saves from \(RyuNetPortal.cleanHost(effectiveOnlineServer))..."

        let rawHost = effectiveOnlineServer
        let port = effectiveOnlineHTTPPort
        let dataRoot = dataRootURL

        cloudSavesTask = Task {
            let keyHex = Self.ensureOrReadOnlineKey(in: dataRoot)
            guard !keyHex.isEmpty else {
                isLoadingCloudSaves = false
                cloudSaveError = true
                cloudSaveStatus = "No ryunet_online.key available."
                return
            }
            let encoded = nick.addingPercentEncoding(withAllowedCharacters: .urlQueryAllowed) ?? nick
            let resp = await Self.ryuNetJSONRequest(
                rawHost: rawHost,
                port: port,
                path: "/ryunet/saves/list?name=\(encoded)",
                method: "GET",
                keyHex: keyHex
            )
            if Task.isCancelled { return }
            isLoadingCloudSaves = false

            guard let obj = resp.json else {
                cloudSaveError = true
                cloudSaveStatus = "Could not query cloud saves: \(resp.error ?? "server unreachable")."
                return
            }
            if let err = obj["error"] as? String, !err.isEmpty {
                cloudSaveError = true
                cloudSaveStatus = "Cloud saves unavailable: \(err)."
                return
            }

            let rawList = (obj["saves"] as? [[String: Any]]) ?? []
            var parsed: [CloudSaveVersion] = []
            for item in rawList {
                guard let id = item["id"] as? Int else { continue }
                let title = (item["title"] as? String) ?? CTRConstants.americasTitleID
                let size = (item["size"] as? Int64) ?? Int64((item["size"] as? Int) ?? 0)
                let created = (item["created"] as? Int64) ?? Int64((item["created"] as? Int) ?? 0)
                let source = (item["source"] as? String) ?? ""
                parsed.append(CloudSaveVersion(id: id, title: title, size: size, created: created, source: source))
            }
            cloudSaves = parsed
            cloudSavesLoaded = true
            cloudSaveError = false
            cloudSaveStatus = parsed.isEmpty
                ? "No cloud saves yet — saves upload automatically after you play online, or click 'Upload Current Save'."
                : ""
        }
    }

    func uploadCloudSaveNow() {
        guard !isSyncingCloudSave, !isGameRunning else { return }
        guard OnlineNicknameValidator.validate(effectiveOnlineNickname).isValid else {
            postNotice("Sign in to your OCTR account in the Online tab before uploading cloud saves.", isError: true)
            return
        }
        guard let pythonPath = envStatus.pythonPath else {
            postNotice("Python 3 runtime is required for cloud save sync.", isError: true)
            return
        }

        let cliScript = engineRootURL.appendingPathComponent("scripts/cloud_cli.py").path
        guard FileManager.default.fileExists(atPath: cliScript) else {
            postNotice("Missing scripts/cloud_cli.py in engine directory.", isError: true)
            return
        }

        isSyncingCloudSave = true
        cloudSaveError = false
        cloudSaveStatus = "Uploading \(activeTitleID) save to \(RyuNetPortal.cleanHost(effectiveOnlineServer))..."

        let dataPath = dataRootURL.path
        let configPath = gameIniURL.path
        let userPath = dataRootURL.appendingPathComponent("user").path
        let titleID = activeTitleID
        let rootURL = engineRootURL

        Task {
            let result = await Task.detached(priority: .utility) {
                Self.runCommandSync(
                    executable: pythonPath,
                    arguments: [
                        "-B", "-X", "utf8", cliScript,
                        "upload",
                        "--data", dataPath,
                        "--config", configPath,
                        "--user", userPath,
                        "--title", titleID,
                        "--force",
                    ],
                    currentDirectory: rootURL,
                    environmentOverrides: [
                        "PYTHONDONTWRITEBYTECODE": "1",
                        "PYTHONNOUSERSITE": "1",
                    ]
                )
            }.value

            isSyncingCloudSave = false
            let parsed = Self.parseLastJSONObject(from: result.output)
            if let err = parsed?["error"] as? String, !err.isEmpty {
                cloudSaveError = true
                cloudSaveStatus = "Cloud upload failed: \(err)."
                postNotice("Cloud save upload failed: \(err).", isError: true)
            } else if let uploaded = parsed?["uploaded"], !(uploaded is NSNull) {
                cloudSaveError = false
                cloudSaveStatus = "Uploaded \(titleID) save to your OCTR account."
                postNotice("Uploaded \(titleID) save to your OCTR cloud account.")
                refreshCloudSaves()
            } else if result.exitCode == 0 {
                cloudSaveError = false
                cloudSaveStatus = "No local \(titleID) save found to upload."
            } else {
                cloudSaveError = true
                cloudSaveStatus = "Cloud upload failed (exit \(result.exitCode))."
            }
        }
    }

    func restoreCloudSave(_ version: CloudSaveVersion) {
        guard !isSyncingCloudSave, !isGameRunning else { return }
        guard let pythonPath = envStatus.pythonPath else {
            postNotice("Python 3 runtime is required for cloud save restore.", isError: true)
            return
        }

        let cliScript = engineRootURL.appendingPathComponent("scripts/cloud_cli.py").path
        guard FileManager.default.fileExists(atPath: cliScript) else {
            postNotice("Missing scripts/cloud_cli.py in engine directory.", isError: true)
            return
        }

        isSyncingCloudSave = true
        cloudSaveError = false
        cloudSaveStatus = "Downloading cloud save #\(version.id) (\(version.regionLabel))..."

        let dataPath = dataRootURL.path
        let configPath = gameIniURL.path
        let userPath = dataRootURL.appendingPathComponent("user").path
        let rootURL = engineRootURL

        Task {
            let result = await Task.detached(priority: .utility) {
                Self.runCommandSync(
                    executable: pythonPath,
                    arguments: [
                        "-B", "-X", "utf8", cliScript,
                        "restore",
                        "--data", dataPath,
                        "--config", configPath,
                        "--user", userPath,
                        "--id", String(version.id),
                    ],
                    currentDirectory: rootURL,
                    environmentOverrides: [
                        "PYTHONDONTWRITEBYTECODE": "1",
                        "PYTHONNOUSERSITE": "1",
                    ]
                )
            }.value

            isSyncingCloudSave = false
            let parsed = Self.parseLastJSONObject(from: result.output)
            if let err = parsed?["error"] as? String, !err.isEmpty {
                cloudSaveError = true
                cloudSaveStatus = "Could not restore cloud save: \(err)."
                postNotice("Could not restore cloud save: \(err).", isError: true)
            } else if result.exitCode == 0 {
                let backupPath = (parsed?["backup"] as? String) ?? ""
                let backupNote = backupPath.isEmpty ? "" : " Previous save backed up to \(URL(fileURLWithPath: backupPath).lastPathComponent)."
                cloudSaveError = false
                cloudSaveStatus = "Restored cloud save (\(version.regionLabel)).\(backupNote)"
                postNotice("Restored cloud save (\(version.regionLabel)).\(backupNote)")
                reloadSaves()
            } else {
                cloudSaveError = true
                cloudSaveStatus = "Could not restore cloud save (exit \(result.exitCode))."
            }
        }
    }

    private nonisolated static func parseLastJSONObject(from output: String) -> [String: Any]? {
        let trimmed = output.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }
        if let lineStart = trimmed.range(of: "\n{", options: .backwards) {
            let slice = String(trimmed[trimmed.index(after: lineStart.lowerBound)...])
            if let data = slice.data(using: .utf8),
               let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
                return obj
            }
        }
        if let brace = trimmed.firstIndex(of: "{") {
            let slice = String(trimmed[brace...])
            if let data = slice.data(using: .utf8),
               let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
                return obj
            }
        }
        return nil
    }

    func testRyuNetConnection() {
        guard !isTestingOnline else { return }
        isTestingOnline = true
        onlineTestOK = nil
        onlineTestStatus = "Contacting \(effectiveOnlineServer)..."

        let rawHost = effectiveOnlineServer
        let port = effectiveOnlineHTTPPort

        Task {
            let (ok, message) = await Self.probeRyuNetServer(rawHost: rawHost, port: port)
            isTestingOnline = false
            onlineTestOK = ok
            onlineTestStatus = message
            if ok {
                refreshOnlineAnnouncement()
                refreshOnlineContentStatus()
                if onlineNicknameValidation.isValid {
                    checkOnlineNicknameAvailability()
                }
            }
        }
    }

    // MARK: - Online Events, Built-in Content Pack & Tracks

    func refreshOnlineContentStatus() {
        guard let pythonPath = envStatus.pythonPath else { return }
        let cliScript = engineRootURL.appendingPathComponent("scripts/content_cli.py").path
        guard FileManager.default.fileExists(atPath: cliScript) else { return }

        onlineContentTask?.cancel()
        isLoadingOnlineContent = true

        let settingsPath = gameIniURL.path
        let dataPath = dataRootURL.path
        let gamePath = gameDirPath
        let sacredfirePath = envStatus.arm64SacredfireBinaryPath
        let titleID = activeTitleID
        let rootURL = engineRootURL

        onlineContentTask = Task {
            var args = [
                "-B", "-X", "utf8", cliScript,
                "status",
                "--settings", settingsPath,
                "--data", dataPath,
                "--title-id", titleID,
            ]
            if !gamePath.isEmpty {
                args += ["--game", gamePath]
            }
            if let sacredfirePath, !sacredfirePath.isEmpty {
                args += ["--sacredfire", sacredfirePath]
            }

            let result = await Task.detached(priority: .utility) {
                Self.runCommandSync(
                    executable: pythonPath,
                    arguments: args,
                    currentDirectory: rootURL,
                    environmentOverrides: [
                        "PYTHONDONTWRITEBYTECODE": "1",
                        "PYTHONNOUSERSITE": "1",
                    ]
                )
            }.value

            if Task.isCancelled { return }
            isLoadingOnlineContent = false
            if let parsed = Self.parseLastJSONObject(from: result.output),
               let snapshot = Self.parseOnlineContentStatus(from: parsed) {
                onlineContentStatus = snapshot
            }
        }
    }

    func downloadBuiltinContentPack() {
        guard !isDownloadingBuiltinPack, !isGameRunning else { return }
        guard let pythonPath = envStatus.pythonPath else {
            postNotice("Python 3 runtime is required to download the OCTR content pack.", isError: true)
            return
        }
        let cliScript = engineRootURL.appendingPathComponent("scripts/content_cli.py").path
        guard FileManager.default.fileExists(atPath: cliScript) else {
            postNotice("Missing scripts/content_cli.py in engine directory.", isError: true)
            return
        }

        let edition = onlineContentStatus?.builtinPack.editionArg ?? (isEuropeanEdition ? "eu" : "usa")
        let editionLabel = edition == "eu" ? "EU (CUSA14876)" : "USA (CUSA13795)"
        isDownloadingBuiltinPack = true
        builtinPackDownloadPercent = 0
        builtinPackDownloadError = false
        builtinPackDownloadStatus = "Downloading OCTR Built-in Content Pack (\(editionLabel))..."

        let dataPath = dataRootURL.path
        let rootURL = engineRootURL

        builtinPackDownloadTask?.cancel()
        builtinPackDownloadTask = Task {
            let (exitCode, fullOutput) = await Task.detached(priority: .utility) { [weak self] () -> (Int32, String) in
                let process = Process()
                process.executableURL = URL(fileURLWithPath: pythonPath)
                process.arguments = [
                    "-B", "-X", "utf8", cliScript,
                    "download-pack", edition,
                    "--data", dataPath,
                ]
                process.currentDirectoryURL = rootURL
                process.environment = Self.sanitizedChildEnvironment(overrides: [
                    "PYTHONDONTWRITEBYTECODE": "1",
                    "PYTHONNOUSERSITE": "1",
                    "PYTHONUNBUFFERED": "1",
                ])

                let pipe = Pipe()
                process.standardOutput = pipe
                process.standardError = pipe
                process.standardInput = FileHandle.nullDevice

                do {
                    try process.run()
                } catch {
                    return (-1, error.localizedDescription)
                }
                try? pipe.fileHandleForWriting.close()

                let readHandle = pipe.fileHandleForReading
                var collected = Data()
                var lineBuffer = Data()

                while true {
                    let chunk = (try? readHandle.read(upToCount: 4096)) ?? Data()
                    if chunk.isEmpty { break }
                    collected.append(chunk)
                    lineBuffer.append(chunk)
                    while let nl = lineBuffer.firstIndex(of: UInt8(ascii: "\n")) {
                        let lineData = Data(lineBuffer[lineBuffer.startIndex..<nl])
                        lineBuffer = Data(lineBuffer[lineBuffer.index(after: nl)...])
                        let line = String(decoding: lineData, as: UTF8.self)
                            .trimmingCharacters(in: .whitespacesAndNewlines)
                        if line.hasPrefix("@progress update ") {
                            let parts = line.split(separator: " ")
                            if parts.count >= 3, let pct = Int(parts[2]) {
                                let clamped = max(0, min(100, pct))
                                let ver = parts.count >= 4 ? String(parts[3]) : ""
                                await MainActor.run { [weak self] in
                                    guard let self else { return }
                                    self.builtinPackDownloadPercent = clamped
                                    if clamped >= 100 {
                                        self.builtinPackDownloadStatus = "Verifying SHA-256 checksum..."
                                    } else {
                                        let verNote = ver.isEmpty ? "" : " v\(ver)"
                                        self.builtinPackDownloadStatus = "Downloading OCTR Content Pack\(verNote) (\(editionLabel)) — \(clamped)%"
                                    }
                                }
                            }
                        }
                    }
                }
                try? readHandle.close()
                process.waitUntilExit()
                return (process.terminationStatus, String(decoding: collected, as: UTF8.self))
            }.value

            isDownloadingBuiltinPack = false
            let parsed = Self.parseLastJSONObject(from: fullOutput)
            let ok = (parsed?["ok"] as? Bool) ?? (exitCode == 0)
            if ok {
                builtinPackDownloadPercent = 100
                builtinPackDownloadError = false
                builtinPackDownloadStatus = "OCTR Built-in Content Pack (\(editionLabel)) installed and verified."
                postNotice("OCTR Built-in Content Pack (\(editionLabel)) installed and ready for launch.")
            } else {
                let err = (parsed?["error"] as? String) ?? "Download failed (exit \(exitCode))."
                builtinPackDownloadError = true
                builtinPackDownloadStatus = err
                postNotice("Could not download OCTR Built-in Content Pack: \(err)", isError: true)
            }
            refreshOnlineContentStatus()
        }
    }

    func openCustomTracksFolder() {
        let tracksURL = dataRootURL.appendingPathComponent("content/tracks", isDirectory: true)
        try? FileManager.default.createDirectory(at: tracksURL, withIntermediateDirectories: true)
        NSWorkspace.shared.open(tracksURL)
    }

    func installCustomTrack() {
        guard !isManagingCustomTracks, !isGameRunning else { return }
        guard let pythonPath = envStatus.pythonPath else {
            postNotice("Python 3 runtime is required to install custom tracks.", isError: true)
            return
        }
        let cliScript = engineRootURL.appendingPathComponent("scripts/content_cli.py").path
        guard FileManager.default.fileExists(atPath: cliScript) else {
            postNotice("Missing scripts/content_cli.py in engine directory.", isError: true)
            return
        }

        let panel = NSOpenPanel()
        panel.title = "Import Custom Track (.zip or Folder)"
        panel.message = "Select a custom track .zip archive or folder containing track.json."
        panel.canChooseDirectories = true
        panel.canChooseFiles = true
        panel.allowsMultipleSelection = false
        if let zipType = UTType(filenameExtension: "zip") {
            panel.allowedContentTypes = [zipType, .folder]
        }
        guard panel.runModal() == .OK, let picked = panel.url else { return }

        isManagingCustomTracks = true
        customTracksActionError = false
        customTracksActionStatus = "Validating and importing '\(picked.lastPathComponent)'..."

        let dataPath = dataRootURL.path
        let sacredfirePath = envStatus.arm64SacredfireBinaryPath
        let rootURL = engineRootURL

        Task {
            var args = [
                "-B", "-X", "utf8", cliScript,
                "install-track", picked.path,
                "--data", dataPath,
            ]
            if let sacredfirePath, !sacredfirePath.isEmpty {
                args += ["--sacredfire", sacredfirePath]
            }

            let result = await Task.detached(priority: .utility) {
                Self.runCommandSync(
                    executable: pythonPath,
                    arguments: args,
                    currentDirectory: rootURL,
                    environmentOverrides: [
                        "PYTHONDONTWRITEBYTECODE": "1",
                        "PYTHONNOUSERSITE": "1",
                    ]
                )
            }.value

            isManagingCustomTracks = false
            let parsed = Self.parseLastJSONObject(from: result.output)
            let ok = (parsed?["ok"] as? Bool) ?? (result.exitCode == 0)
            if ok, let track = parsed?["track"] as? [String: Any] {
                let name = (track["name"] as? String) ?? (track["id"] as? String) ?? picked.lastPathComponent
                let readable = (track["readable"] as? Bool) ?? true
                customTracksActionError = false
                if readable {
                    customTracksActionStatus = "Installed custom track '\(name)'. It will appear in Power Charged & Online Voting on next launch."
                    postNotice("Installed custom track '\(name)'.")
                } else {
                    customTracksActionStatus = "Installed '\(name)', but it is OCTRENC1-encrypted and requires a runtime built with SACREDFIRE_CONTENT_KEY_FILE."
                    postNotice("Installed encrypted track '\(name)' — rebuild with SACREDFIRE_CONTENT_KEY_FILE to load it.", isError: true)
                }
            } else {
                let err = (parsed?["error"] as? String)
                    ?? (result.output.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                        ? "Import failed (exit \(result.exitCode))."
                        : result.output.trimmingCharacters(in: .whitespacesAndNewlines))
                customTracksActionError = true
                customTracksActionStatus = err
                postNotice("Could not install custom track: \(err)", isError: true)
            }
            refreshOnlineContentStatus()
        }
    }

    func setCustomTrackEnabled(_ track: OnlineTrackEntry, enabled: Bool) {
        guard !isManagingCustomTracks else { return }
        guard let pythonPath = envStatus.pythonPath else {
            postNotice("Python 3 runtime is required to update track settings.", isError: true)
            return
        }
        let cliScript = engineRootURL.appendingPathComponent("scripts/content_cli.py").path
        guard FileManager.default.fileExists(atPath: cliScript) else { return }

        isManagingCustomTracks = true
        customTracksActionError = false
        let settingsPath = gameIniURL.path
        let rootURL = engineRootURL
        let trackID = track.id
        let trackName = track.name

        Task {
            let result = await Task.detached(priority: .utility) {
                Self.runCommandSync(
                    executable: pythonPath,
                    arguments: [
                        "-B", "-X", "utf8", cliScript,
                        "set-track-enabled", trackID, enabled ? "1" : "0",
                        "--settings", settingsPath,
                    ],
                    currentDirectory: rootURL,
                    environmentOverrides: [
                        "PYTHONDONTWRITEBYTECODE": "1",
                        "PYTHONNOUSERSITE": "1",
                    ]
                )
            }.value

            isManagingCustomTracks = false
            gameIni.load(from: gameIniURL)
            let parsed = Self.parseLastJSONObject(from: result.output)
            let ok = (parsed?["ok"] as? Bool) ?? (result.exitCode == 0)
            if ok {
                customTracksActionError = false
                customTracksActionStatus = enabled
                    ? "Enabled custom track '\(trackName)'."
                    : "Disabled custom track '\(trackName)' (it will be skipped on next launch)."
            } else {
                let err = (parsed?["error"] as? String) ?? "Failed to update track state."
                customTracksActionError = true
                customTracksActionStatus = err
                postNotice(err, isError: true)
            }
            refreshOnlineContentStatus()
        }
    }

    func removeCustomTrack(_ track: OnlineTrackEntry) {
        guard !isManagingCustomTracks, !isGameRunning else { return }
        guard let pythonPath = envStatus.pythonPath else { return }
        let cliScript = engineRootURL.appendingPathComponent("scripts/content_cli.py").path
        guard FileManager.default.fileExists(atPath: cliScript) else { return }

        isManagingCustomTracks = true
        customTracksActionError = false
        customTracksActionStatus = "Removing '\(track.name)'..."

        let dataPath = dataRootURL.path
        let rootURL = engineRootURL
        let trackID = track.id
        let trackName = track.name

        Task {
            let result = await Task.detached(priority: .utility) {
                Self.runCommandSync(
                    executable: pythonPath,
                    arguments: [
                        "-B", "-X", "utf8", cliScript,
                        "remove-track", trackID,
                        "--data", dataPath,
                    ],
                    currentDirectory: rootURL,
                    environmentOverrides: [
                        "PYTHONDONTWRITEBYTECODE": "1",
                        "PYTHONNOUSERSITE": "1",
                    ]
                )
            }.value

            isManagingCustomTracks = false
            let parsed = Self.parseLastJSONObject(from: result.output)
            let ok = (parsed?["ok"] as? Bool) ?? (result.exitCode == 0)
            if ok {
                customTracksActionError = false
                customTracksActionStatus = "Removed custom track '\(trackName)'."
                postNotice("Removed custom track '\(trackName)'.")
            } else {
                let err = (parsed?["error"] as? String) ?? "Could not remove track '\(trackName)'."
                customTracksActionError = true
                customTracksActionStatus = err
                postNotice(err, isError: true)
            }
            refreshOnlineContentStatus()
        }
    }

    func verifyServerTracks() {
        guard !isManagingCustomTracks else { return }
        guard let pythonPath = envStatus.pythonPath else { return }
        let cliScript = engineRootURL.appendingPathComponent("scripts/content_cli.py").path
        guard FileManager.default.fileExists(atPath: cliScript) else { return }

        isManagingCustomTracks = true
        customTracksActionError = false
        customTracksActionStatus = "Verifying tracks against \(effectiveOnlineServer) manifest..."

        let settingsPath = gameIniURL.path
        let dataPath = dataRootURL.path
        let rootURL = engineRootURL

        Task {
            let result = await Task.detached(priority: .utility) {
                Self.runCommandSync(
                    executable: pythonPath,
                    arguments: [
                        "-B", "-X", "utf8", cliScript,
                        "scan",
                        "--settings", settingsPath,
                        "--data", dataPath,
                    ],
                    currentDirectory: rootURL,
                    environmentOverrides: [
                        "PYTHONDONTWRITEBYTECODE": "1",
                        "PYTHONNOUSERSITE": "1",
                    ]
                )
            }.value

            isManagingCustomTracks = false
            let parsed = Self.parseLastJSONObject(from: result.output)
            let ok = (parsed?["ok"] as? Bool) ?? (result.exitCode == 0)
            if ok {
                let rows = (parsed?["tracks"] as? [[String: Any]]) ?? []
                let okCount = rows.filter { ($0["state"] as? String) == "ok" }.count
                let missing = rows.filter { ($0["state"] as? String) == "missing" }.count
                let outdated = rows.filter { ($0["state"] as? String) == "outdated" }.count
                let damaged = rows.filter { ($0["state"] as? String) == "damaged" }.count
                var parts = ["\(okCount) verified"]
                if missing > 0 { parts.append("\(missing) not downloaded") }
                if outdated > 0 { parts.append("\(outdated) outdated") }
                if damaged > 0 { parts.append("\(damaged) damaged") }
                customTracksActionError = damaged > 0
                customTracksActionStatus = "Server track check: \(parts.joined(separator: ", "))."
                postNotice(customTracksActionStatus, isError: damaged > 0)
            } else {
                let err = (parsed?["error"] as? String) ?? "Could not verify server tracks."
                customTracksActionError = true
                customTracksActionStatus = err
                postNotice(err, isError: true)
            }
            refreshOnlineContentStatus()
        }
    }

    func syncAndRepairServerTracks() {
        guard !isManagingCustomTracks, !isGameRunning else { return }
        guard let pythonPath = envStatus.pythonPath else { return }
        let cliScript = engineRootURL.appendingPathComponent("scripts/content_cli.py").path
        guard FileManager.default.fileExists(atPath: cliScript) else { return }

        isManagingCustomTracks = true
        customTracksActionError = false
        customTracksActionStatus = "Syncing & verifying official server tracks from \(effectiveOnlineServer)..."

        let settingsPath = gameIniURL.path
        let dataPath = dataRootURL.path
        let sacredfirePath = envStatus.arm64SacredfireBinaryPath
        let rootURL = engineRootURL

        Task {
            var args = [
                "-B", "-X", "utf8", cliScript,
                "repair",
                "--settings", settingsPath,
                "--data", dataPath,
            ]
            if let sacredfirePath, !sacredfirePath.isEmpty {
                args += ["--sacredfire", sacredfirePath]
            }

            let result = await Task.detached(priority: .utility) {
                Self.runCommandSync(
                    executable: pythonPath,
                    arguments: args,
                    currentDirectory: rootURL,
                    environmentOverrides: [
                        "PYTHONDONTWRITEBYTECODE": "1",
                        "PYTHONNOUSERSITE": "1",
                    ]
                )
            }.value

            isManagingCustomTracks = false
            let parsed = Self.parseLastJSONObject(from: result.output)
            let ok = (parsed?["ok"] as? Bool) ?? (result.exitCode == 0)
            if ok {
                let changedIDs = (parsed?["changed"] as? [String]) ?? []
                customTracksActionError = false
                customTracksActionStatus = changedIDs.isEmpty
                    ? "All server tracks are already up to date."
                    : "Downloaded and verified \(changedIDs.count) server track(s): \(changedIDs.joined(separator: ", "))."
                postNotice(customTracksActionStatus)
            } else {
                let err = (parsed?["error"] as? String) ?? "Could not sync server tracks."
                customTracksActionError = true
                customTracksActionStatus = err
                postNotice(err, isError: true)
            }
            refreshOnlineContentStatus()
        }
    }

    private nonisolated static func parseOnlineContentStatus(from obj: [String: Any]) -> OnlineContentStatusSnapshot? {
        func intValue(_ val: Any?) -> Int? {
            if let i = val as? Int { return i }
            if let n = val as? NSNumber { return n.intValue }
            return nil
        }
        func int64Value(_ val: Any?) -> Int64 {
            if let i = val as? Int64 { return i }
            if let i = val as? Int { return Int64(i) }
            if let n = val as? NSNumber { return n.int64Value }
            return 0
        }

        let keyReady = (obj["content_key_ready"] as? Bool) ?? false
        let titleID = (obj["title_id"] as? String) ?? CTRConstants.americasTitleID
        let contentDir = (obj["content_dir"] as? String) ?? ""
        let tracksDir = (obj["tracks_dir"] as? String) ?? ""
        let manifestReachable = (obj["manifest_reachable"] as? Bool) ?? false

        let rawEvent = (obj["live_event"] as? [String: Any]) ?? [:]
        let liveEvent = LiveServerEventStatus(
            reachable: (rawEvent["reachable"] as? Bool) ?? false,
            server: (rawEvent["server"] as? String) ?? OnlineNicknameValidator.defaultServer,
            error: rawEvent["error"] as? String,
            theme: (rawEvent["theme"] as? String) ?? "default",
            hiddenObjects: intValue(rawEvent["hidden_objects"]),
            goldenOdds: intValue(rawEvent["golden_odds"]),
            endRaceTimeout: intValue(rawEvent["end_race_timeout"]),
            itemsID: (rawEvent["items_id"] as? String) ?? "",
            itemsName: (rawEvent["items_name"] as? String) ?? "default",
            itemlessMatchmaking: (rawEvent["itemless_matchmaking"] as? Bool) ?? false
        )

        let rawPack = (obj["builtin_pack"] as? [String: Any]) ?? [:]
        let builtinPack = BuiltinContentPackStatus(
            component: (rawPack["component"] as? String) ?? (titleID == CTRConstants.europeTitleID ? "content-eu" : "content-usa"),
            filename: (rawPack["filename"] as? String) ?? "",
            version: (rawPack["version"] as? String) ?? "",
            titleID: (rawPack["title_id"] as? String) ?? titleID,
            expectedSize: int64Value(rawPack["size"]),
            installed: (rawPack["installed"] as? Bool) ?? false,
            enabled: (rawPack["enabled"] as? Bool) ?? true,
            path: (rawPack["path"] as? String) ?? ""
        )

        let rawTracks = (obj["tracks"] as? [[String: Any]]) ?? []
        var tracks: [OnlineTrackEntry] = []
        for item in rawTracks {
            guard let id = item["id"] as? String, !id.isEmpty else { continue }
            tracks.append(OnlineTrackEntry(
                id: id,
                name: (item["name"] as? String) ?? id,
                version: (item["version"] as? String) ?? "",
                level: (item["level"] as? String) ?? "",
                source: (item["source"] as? String) ?? "local",
                installed: (item["installed"] as? Bool) ?? false,
                encrypted: (item["encrypted"] as? Bool) ?? false,
                readable: (item["readable"] as? Bool) ?? false,
                enabled: (item["enabled"] as? Bool) ?? true,
                state: (item["state"] as? String) ?? "ready",
                size: int64Value(item["size"])
            ))
        }

        return OnlineContentStatusSnapshot(
            contentKeyReady: keyReady,
            titleID: titleID,
            contentDir: contentDir,
            tracksDir: tracksDir,
            manifestReachable: manifestReachable,
            liveEvent: liveEvent,
            builtinPack: builtinPack,
            tracks: tracks
        )
    }

    // MARK: - RyuNET Cryptographic Proof & Key Helpers

    private nonisolated static let ryuNetClockState = OSAllocatedUnfairLock<(offset: Int64, usesStamps: Bool)>(
        initialState: (offset: 0, usesStamps: false)
    )

    private nonisolated static let cachedRyuNetMachineHeader: String = {
        let service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOPlatformExpertDevice"))
        guard service != 0 else { return "" }
        defer { IOObjectRelease(service) }
        guard let uuidProp = IORegistryEntryCreateCFProperty(
            service,
            "IOPlatformUUID" as CFString,
            kCFAllocatorDefault,
            0
        )?.takeRetainedValue() as? String else {
            return ""
        }
        let cleaned = uuidProp.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        let rawHex = cleaned.replacingOccurrences(of: "-", with: "")
        guard let rawBytes = hexToBytes(rawHex), rawBytes.count == 16 else { return "" }
        let placeholder: [UInt8] = [0, 2, 0, 3, 0, 4, 0, 5, 0, 6, 0, 7, 0, 8, 0, 9]
        if rawBytes.allSatisfy({ $0 == 0 }) || rawBytes.allSatisfy({ $0 == 0xFF })
            || rawBytes == placeholder || Set(rawBytes).count < 4 {
            return ""
        }
        func machineDigest(_ kind: String, _ value: String) -> String {
            let digest = SHA256.hash(data: Data("octr-machine-v1/\(kind)/\(value)".utf8))
            return String(digest.map { String(format: "%02x", $0) }.joined().prefix(32))
        }
        return "\(machineDigest("system", cleaned)).\(machineDigest("board", rawHex))"
    }()

    private nonisolated static func currentClockOffset() -> Int64 {
        ryuNetClockState.withLock { $0.offset }
    }

    private nonisolated static func updateClockOffset(from http: HTTPURLResponse, clockToken: String) -> Bool {
        let nowSec = Int64(Date().timeIntervalSince1970)
        var serverSec: Int64?

        if let stamp = http.value(forHTTPHeaderField: "X-RyuNET-Time") {
            let parts = stamp.split(separator: " ")
            ryuNetClockState.withLock { $0.usesStamps = true }
            if parts.count == 2, parts[1] == clockToken, let parsed = Int64(parts[0]) {
                serverSec = parsed
            }
        } else {
            let usesStamps = ryuNetClockState.withLock { $0.usesStamps }
            if !usesStamps,
               http.value(forHTTPHeaderField: "Age") == nil,
               let dateHeader = http.value(forHTTPHeaderField: "Date") {
                let formatter = DateFormatter()
                formatter.locale = Locale(identifier: "en_US_POSIX")
                formatter.timeZone = TimeZone(secondsFromGMT: 0)
                formatter.dateFormat = "EEE, dd MMM yyyy HH:mm:ss zzz"
                if let parsedDate = formatter.date(from: dateHeader) {
                    serverSec = Int64(parsedDate.timeIntervalSince1970)
                }
            }
        }

        guard let serverSec else { return false }
        let rawOffset = serverSec - nowSec
        let newOffset: Int64 = abs(rawOffset) > 5 ? rawOffset : 0
        return ryuNetClockState.withLock { state in
            let delta = abs(newOffset - state.offset)
            state.offset = newOffset
            return delta > 240
        }
    }

    private nonisolated static func isValidHexKey(_ s: String) -> Bool {
        s.count == 64 && s.unicodeScalars.allSatisfy {
            ($0.value >= 0x30 && $0.value <= 0x39) || ($0.value >= 0x61 && $0.value <= 0x66)
        }
    }

    private nonisolated static func readKeyFile(at url: URL) -> String? {
        guard let raw = try? String(contentsOf: url, encoding: .utf8) else { return nil }
        let k = raw.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        return isValidHexKey(k) ? k : nil
    }

    private nonisolated static func knownOnlineKeys(in dataRoot: URL) -> [String] {
        let url = dataRoot.appendingPathComponent("ryunet_online_keys.txt")
        guard let raw = try? String(contentsOf: url, encoding: .utf8) else { return [] }
        var out: [String] = []
        for token in raw.components(separatedBy: .whitespacesAndNewlines) {
            let k = token.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
            if isValidHexKey(k) && !out.contains(k) {
                out.append(k)
            }
        }
        return out
    }

    private nonisolated static func rememberOnlineKey(_ key: String, in dataRoot: URL) {
        guard isValidHexKey(key) else { return }
        var keys = knownOnlineKeys(in: dataRoot)
        if keys.contains(key) { return }
        keys.append(key)
        let url = dataRoot.appendingPathComponent("ryunet_online_keys.txt")
        try? (keys.joined(separator: "\n") + "\n").write(to: url, atomically: true, encoding: .utf8)
    }

    @discardableResult
    private nonisolated static func writeOnlineKey(_ key: String, in dataRoot: URL) -> Bool {
        guard isValidHexKey(key) else { return false }
        let url = dataRoot.appendingPathComponent("ryunet_online.key")
        do {
            try FileManager.default.createDirectory(at: dataRoot, withIntermediateDirectories: true)
            try (key + "\n").write(to: url, atomically: true, encoding: .utf8)
            rememberOnlineKey(key, in: dataRoot)
            return true
        } catch {
            return false
        }
    }

    private nonisolated static func ensureOrReadOnlineKey(in dataRoot: URL) -> String {
        let url = dataRoot.appendingPathComponent("ryunet_online.key")
        if let existing = readKeyFile(at: url) {
            rememberOnlineKey(existing, in: dataRoot)
            return existing
        }
        var bytes = [UInt8](repeating: 0, count: 32)
        guard SecRandomCopyBytes(kSecRandomDefault, bytes.count, &bytes) == errSecSuccess else {
            return ""
        }
        let hex = bytes.map { String(format: "%02x", $0) }.joined()
        return writeOnlineKey(hex, in: dataRoot) ? hex : ""
    }

    private nonisolated static func hexToBytes(_ hex: String) -> [UInt8]? {
        guard hex.count % 2 == 0 else { return nil }
        var bytes: [UInt8] = []
        bytes.reserveCapacity(hex.count / 2)
        var idx = hex.startIndex
        while idx < hex.endIndex {
            let next = hex.index(idx, offsetBy: 2)
            guard let b = UInt8(hex[idx..<next], radix: 16) else { return nil }
            bytes.append(b)
            idx = next
        }
        return bytes
    }

    private nonisolated static func cleanHostAndPort(rawHost: String, port: String) -> (host: String, port: String) {
        var host = rawHost.trimmingCharacters(in: .whitespacesAndNewlines)
        if let schemeRange = host.range(of: "://") {
            host = String(host[schemeRange.upperBound...])
        }
        if let slash = host.firstIndex(of: "/") {
            host = String(host[..<slash])
        }
        var effectivePort = port.trimmingCharacters(in: .whitespacesAndNewlines)
        if effectivePort.isEmpty { effectivePort = OnlineNicknameValidator.defaultHTTPPort }
        if !host.hasPrefix("["), let colon = host.firstIndex(of: ":") {
            let p = String(host[host.index(after: colon)...])
            if !p.isEmpty && p.allSatisfy(\.isNumber) {
                host = String(host[..<colon])
                effectivePort = p
            }
        }
        return (host.isEmpty ? OnlineNicknameValidator.defaultServer : host, effectivePort)
    }

    private nonisolated static func deriveRyuNetKeyHash(keyHex: String, host: String) -> String? {
        guard let keyBytes = hexToBytes(keyHex) else { return nil }
        let symKey = SymmetricKey(data: Data(keyBytes))
        let hostData = Data(host.trimmingCharacters(in: .whitespacesAndNewlines).lowercased().utf8)
        let skeyMac = HMAC<SHA256>.authenticationCode(for: hostData, using: symKey)
        let skeyHex = skeyMac.map { String(format: "%02x", $0) }.joined()
        let khashDigest = SHA256.hash(data: Data(skeyHex.utf8))
        return khashDigest.map { String(format: "%02x", $0) }.joined()
    }

    private nonisolated static func ryuNetProofHeader(
        keyHash: String,
        method: String,
        target: String,
        clockOffset: Int64
    ) -> String {
        let ts = Int64(Date().timeIntervalSince1970) + clockOffset
        var nonceBytes = [UInt8](repeating: 0, count: 16)
        _ = SecRandomCopyBytes(kSecRandomDefault, nonceBytes.count, &nonceBytes)
        let nonce = nonceBytes.map { String(format: "%02x", $0) }.joined()
        let message = "\(ts)\n\(nonce)\n\(method)\n\(target)"
        let symKey = SymmetricKey(data: Data(keyHash.utf8))
        let mac = HMAC<SHA256>.authenticationCode(for: Data(message.utf8), using: symKey)
        let macHex = mac.map { String(format: "%02x", $0) }.joined()
        return "1.\(ts).\(nonce).\(macHex)"
    }

    private nonisolated static func randomClockToken() -> String {
        var bytes = [UInt8](repeating: 0, count: 8)
        _ = SecRandomCopyBytes(kSecRandomDefault, bytes.count, &bytes)
        return bytes.map { String(format: "%02x", $0) }.joined()
    }

    private nonisolated static func ryuNetJSONRequest(
        rawHost: String,
        port: String,
        path: String,
        method: String = "GET",
        formBody: String? = nil,
        jsonBody: Data? = nil,
        keyHex: String? = nil,
        registerKey: Bool = false,
        httpsOnly: Bool = false
    ) async -> (json: [String: Any]?, statusCode: Int, error: String?) {
        let (host, httpPort) = cleanHostAndPort(rawHost: rawHost, port: port)
        let isIP = RyuNetPortal.isBareIPAddress(host)
        var candidates: [String] = []
        if !isIP {
            candidates.append("https://\(host)\(path)")
        }
        if !httpsOnly {
            candidates.append("http://\(host):\(httpPort)\(path)")
        }
        guard !candidates.isEmpty else {
            return (nil, 0, "HTTPS requires a domain name")
        }

        let khash = keyHex.flatMap { deriveRyuNetKeyHash(keyHex: $0, host: host) }
        let machineID = cachedRyuNetMachineHeader

        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 10
        config.timeoutIntervalForResource = 15
        let session = URLSession(configuration: config)
        defer { session.invalidateAndCancel() }

        var lastError = "Server unreachable"

        for urlString in candidates {
            guard let url = URL(string: urlString) else { continue }
            for attempt in 1...2 {
                var req = URLRequest(url: url)
                req.httpMethod = method
                req.setValue("SacredFire launcher", forHTTPHeaderField: "User-Agent")
                req.setValue("no-cache", forHTTPHeaderField: "Cache-Control")
                let clockToken = randomClockToken()
                req.setValue(clockToken, forHTTPHeaderField: "X-RyuNET-Clock")
                if !machineID.isEmpty {
                    req.setValue(machineID, forHTTPHeaderField: "X-RyuNET-Machine")
                }
                if let khash {
                    let proof = ryuNetProofHeader(
                        keyHash: khash,
                        method: method,
                        target: path,
                        clockOffset: currentClockOffset()
                    )
                    req.setValue(proof, forHTTPHeaderField: "X-RyuNET-Proof")
                    if registerKey {
                        req.setValue(khash, forHTTPHeaderField: "X-RyuNET-Key-Hash")
                    }
                }
                if let jsonBody {
                    req.httpBody = jsonBody
                    req.setValue("application/json", forHTTPHeaderField: "Content-Type")
                } else if let formBody {
                    req.httpBody = Data(formBody.utf8)
                    req.setValue("application/x-www-form-urlencoded", forHTTPHeaderField: "Content-Type")
                }

                do {
                    let (data, response) = try await session.data(for: req)
                    guard let http = response as? HTTPURLResponse else { continue }

                    let clockShiftedSignificantly = updateClockOffset(from: http, clockToken: clockToken)
                    if khash != nil && clockShiftedSignificantly && attempt == 1 {
                        continue
                    }

                    let contentType = (http.value(forHTTPHeaderField: "Content-Type") ?? "").lowercased()
                    if !contentType.contains("json") {
                        lastError = "HTTP \(http.statusCode) (non-JSON)"
                        break
                    }
                    if let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
                        return (obj, http.statusCode, nil)
                    }
                    lastError = "Invalid JSON response"
                    break
                } catch {
                    lastError = error.localizedDescription
                    break
                }
            }
        }
        return (nil, 0, lastError)
    }

    private nonisolated static func fetchRyuNetAvatarPNG(
        nick: String,
        rawHost: String,
        port: String,
        dataRoot: URL
    ) async -> Data? {
        let (host, httpPort) = cleanHostAndPort(rawHost: rawHost, port: port)
        let encoded = nick.addingPercentEncoding(withAllowedCharacters: .urlQueryAllowed) ?? nick
        let path = "/ryunet/avatar?name=\(encoded)&who=\(encoded)"
        let ownKey = ensureOrReadOnlineKey(in: dataRoot)
        let khash = ownKey.isEmpty ? nil : deriveRyuNetKeyHash(keyHex: ownKey, host: host)

        var candidates: [String] = []
        if !RyuNetPortal.isBareIPAddress(host) {
            candidates.append("https://\(host)\(path)")
        }
        candidates.append("http://\(host):\(httpPort)\(path)")

        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 8
        config.timeoutIntervalForResource = 10
        let session = URLSession(configuration: config)
        defer { session.invalidateAndCancel() }

        let machineID = cachedRyuNetMachineHeader
        for urlString in candidates {
            guard let url = URL(string: urlString) else { continue }
            var req = URLRequest(url: url)
            req.httpMethod = "GET"
            req.setValue("SacredFire launcher", forHTTPHeaderField: "User-Agent")
            req.setValue("no-cache", forHTTPHeaderField: "Cache-Control")
            let clockToken = randomClockToken()
            req.setValue(clockToken, forHTTPHeaderField: "X-RyuNET-Clock")
            if !machineID.isEmpty {
                req.setValue(machineID, forHTTPHeaderField: "X-RyuNET-Machine")
            }
            if let khash {
                let proof = ryuNetProofHeader(
                    keyHash: khash,
                    method: "GET",
                    target: path,
                    clockOffset: currentClockOffset()
                )
                req.setValue(proof, forHTTPHeaderField: "X-RyuNET-Proof")
            }
            do {
                let (data, response) = try await session.data(for: req)
                guard let http = response as? HTTPURLResponse else { continue }
                _ = updateClockOffset(from: http, clockToken: clockToken)
                guard (200...299).contains(http.statusCode),
                      data.count >= 8,
                      data[0] == 0x89, data[1] == 0x50, data[2] == 0x4E, data[3] == 0x47 else {
                    continue
                }
                return data
            } catch {
                continue
            }
        }
        return nil
    }

    private nonisolated struct RyuNetNickProbeResult: Sendable {
        let availability: OnlineNicknameAvailability
        let accountRequired: Bool
        let renamedNick: String?
    }

    private nonisolated static func probeRyuNetNickname(
        nick: String,
        rawHost: String,
        port: String,
        dataRoot: URL
    ) async -> RyuNetNickProbeResult {
        let (host, _) = cleanHostAndPort(rawHost: rawHost, port: port)
        let encoded = nick.addingPercentEncoding(withAllowedCharacters: .urlQueryAllowed) ?? nick
        let path = "/ryunet/nick?name=\(encoded)"
        let ownKey = ensureOrReadOnlineKey(in: dataRoot)

        let resp = await ryuNetJSONRequest(
            rawHost: rawHost,
            port: port,
            path: path,
            method: "GET",
            keyHex: ownKey.isEmpty ? nil : ownKey
        )
        guard let obj = resp.json else {
            return RyuNetNickProbeResult(
                availability: .unreachable(host: host, error: resp.error ?? "No response"),
                accountRequired: false,
                renamedNick: nil
            )
        }

        let accountRequired = (obj["account_required"] as? Bool) ?? false
        let renamedNick = (obj["renamed"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)

        if let bannedText = obj["banned"] as? String, !bannedText.isEmpty {
            return RyuNetNickProbeResult(
                availability: .banned(host: host, reason: bannedText),
                accountRequired: accountRequired,
                renamedNick: nil
            )
        }
        if let banned = obj["banned"] as? Bool, banned {
            let reason = (obj["ban_reason"] as? String) ?? (obj["reason"] as? String) ?? "Banned on server"
            return RyuNetNickProbeResult(
                availability: .banned(host: host, reason: reason),
                accountRequired: accountRequired,
                renamedNick: nil
            )
        }

        let status = (obj["status"] as? String) ?? ""
        let linked = (obj["linked"] as? Bool) ?? false
        let discord = (obj["discord"] as? String) ?? ""
        let discordAvail = (obj["discord_link"] as? Bool) ?? false
        let steamAvail = (obj["steam_link"] as? Bool) ?? false

        let availability: OnlineNicknameAvailability
        switch status {
        case "free":
            availability = .free(host: host)
        case "yours":
            availability = .yours(host: host, linked: linked, discord: discord, keySwitched: false)
        case "taken":
            // Try any other saved keys on this Mac before reporting taken
            for candidateKey in knownOnlineKeys(in: dataRoot) where candidateKey != ownKey {
                let alt = await ryuNetJSONRequest(
                    rawHost: rawHost,
                    port: port,
                    path: path,
                    method: "GET",
                    keyHex: candidateKey
                )
                if let altObj = alt.json,
                   (altObj["status"] as? String) == "yours",
                   writeOnlineKey(candidateKey, in: dataRoot) {
                    let altLinked = (altObj["linked"] as? Bool) ?? false
                    let altDiscord = (altObj["discord"] as? String) ?? ""
                    let altAccountReq = (altObj["account_required"] as? Bool) ?? accountRequired
                    let altRenamed = (altObj["renamed"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)
                    return RyuNetNickProbeResult(
                        availability: .yours(host: host, linked: altLinked, discord: altDiscord, keySwitched: true),
                        accountRequired: altAccountReq,
                        renamedNick: altRenamed
                    )
                }
            }
            availability = .taken(host: host, linked: linked, discordAvailable: discordAvail, steamAvailable: steamAvail)
        case "reserved":
            availability = .reserved(host: host)
        case "invalid":
            availability = .invalid(host: host)
        default:
            availability = .unreachable(host: host, error: "Unexpected status '\(status)'")
        }

        return RyuNetNickProbeResult(
            availability: availability,
            accountRequired: accountRequired,
            renamedNick: renamedNick
        )
    }

    private nonisolated static func probeRyuNetServer(rawHost: String, port: String) async -> (Bool, String) {
        var host = rawHost
        if let schemeRange = host.range(of: "://") {
            host = String(host[schemeRange.upperBound...])
        }
        if let slash = host.firstIndex(of: "/") {
            host = String(host[..<slash])
        }

        let isBareHost = !host.contains(":")
        var candidates: [String] = []
        if isBareHost {
            candidates.append("https://\(host)/ryunet/theme")
            candidates.append("http://\(host):\(port)/ryunet/theme")
        } else {
            candidates.append("http://\(host)/ryunet/theme")
            candidates.append("https://\(host)/ryunet/theme")
        }

        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 6
        config.timeoutIntervalForResource = 8
        let session = URLSession(configuration: config)
        defer { session.invalidateAndCancel() }

        var lastError = "Server unreachable"
        for urlString in candidates {
            guard let url = URL(string: urlString) else { continue }
            var req = URLRequest(url: url)
            req.httpMethod = "GET"
            req.setValue("CTR-Mac-Launcher/1.0", forHTTPHeaderField: "User-Agent")

            let start = Date()
            do {
                let (data, response) = try await session.data(for: req)
                let elapsedMs = Int(Date().timeIntervalSince(start) * 1000.0)
                guard let http = response as? HTTPURLResponse else { continue }
                guard (200...299).contains(http.statusCode) else {
                    lastError = "HTTP \(http.statusCode) from \(urlString)"
                    continue
                }
                if let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
                    let theme = (obj["theme"] as? String) ?? "default"
                    let itemsID = (obj["items_id"] as? String) ?? ""
                    let itemsText = itemsID.isEmpty ? "" : " • items \(itemsID.prefix(8))"
                    return (true, "Connected to \(host) (\(elapsedMs) ms) • theme: \(theme)\(itemsText)")
                }
                return (true, "Connected to \(host) (\(elapsedMs) ms)")
            } catch {
                lastError = error.localizedDescription
            }
        }
        return (false, "Could not reach \(host): \(lastError)")
    }

    // MARK: - XML Patches & patches.json

    private static let iniBackedPatches: [String: String] = [
        "CrashTeamRacing.xml/60 FPS Unlock": "patch_60fps",
        "CrashTeamRacing.xml/Disable Motion Blur": "patch_no_motion_blur",
        "CrashTeamRacing.xml/Resolution Patch (1080p for PS4 Pro)": "patch_pro_1080p",
        "CrashTeamRacingOnline.xml/Online: custom Demonware key": "patch_online_key",
    ]

    func reloadPatches() {
        patchesReloadTask?.cancel()
        patchesReloadTask = Task {
            await reloadPatchesAsync()
        }
    }

    private func reloadPatchesAsync() async {
        let patchesDir = engineRootURL.appendingPathComponent("patches")
        let patchesURL = patchesJsonURL
        let titleID = activeTitleID
        let iniSnapshot = gameIni
        let iniBacked = Self.iniBackedPatches

        let loaded = await Task.detached(priority: .utility) { () -> [PatchEntry] in
            guard let files = try? FileManager.default.contentsOfDirectory(atPath: patchesDir.path) else {
                return []
            }
            let (enabledSet, disabledSet) = Self.readPatchesJson(from: patchesURL)
            var result: [PatchEntry] = []

            for file in files.filter({ $0.lowercased().hasSuffix(".xml") }).sorted() {
                if Task.isCancelled { return [] }
                let fileURL = patchesDir.appendingPathComponent(file)
                guard let xml = try? String(contentsOf: fileURL, encoding: .utf8) else { continue }
                let ids = Self.extractXmlTagContents(tag: "ID", in: xml)
                if !ids.isEmpty && !ids.contains(titleID) {
                    continue
                }

                let fileName = fileURL.lastPathComponent
                let canonicalFile: String
                switch fileName {
                case "CrashTeamRacingEU.xml":
                    canonicalFile = "CrashTeamRacing.xml"
                case "CrashTeamRacingOnlineEU.xml":
                    canonicalFile = "CrashTeamRacingOnline.xml"
                default:
                    canonicalFile = fileName
                }

                for attrs in Self.extractMetadataAttributes(in: xml) {
                    let appVer = attrs["AppVer"] ?? ""
                    let appElf = attrs["AppElf"] ?? ""
                    guard appVer == CTRConstants.requiredUpdateVersion,
                          appElf.isEmpty || appElf == "eboot.bin" else {
                        continue
                    }
                    let name = attrs["Name"] ?? "Unnamed Patch"
                    let key = "\(canonicalFile)/\(name)"
                    let defaultOn = (attrs["isEnabled"] ?? "").lowercased() == "true"
                    let iniKey = iniBacked[key]

                    let isEnabled: Bool
                    if let iniKey {
                        isEnabled = iniSnapshot.bool(iniKey, default: defaultOn)
                    } else if enabledSet.contains(key) {
                        isEnabled = true
                    } else if disabledSet.contains(key) {
                        isEnabled = false
                    } else {
                        isEnabled = defaultOn
                    }

                    result.append(
                        PatchEntry(
                            key: key,
                            name: name,
                            author: attrs["Author"] ?? "",
                            note: attrs["Note"] ?? "",
                            version: attrs["PatchVer"] ?? "",
                            defaultOn: defaultOn,
                            iniKey: iniKey,
                            isEnabled: isEnabled
                        )
                    )
                }
            }
            return result
        }.value

        guard !Task.isCancelled else { return }
        patches = loaded
    }

    func setPatchEnabled(_ patch: PatchEntry, enabled: Bool) {
        if let index = patches.firstIndex(where: { $0.key == patch.key }) {
            patches[index].isEnabled = enabled
        }
        if let iniKey = patch.iniKey {
            gameIni.setBool(iniKey, enabled)
            saveGameIni()
        } else {
            var (enabledList, disabledList) = Self.readPatchesJson(from: patchesJsonURL)
            enabledList.remove(patch.key)
            disabledList.remove(patch.key)
            if enabled != patch.defaultOn {
                if enabled {
                    enabledList.insert(patch.key)
                } else {
                    disabledList.insert(patch.key)
                }
            }
            writePatchesJson(enabled: enabledList, disabled: disabledList)
        }
    }

    nonisolated private static func readPatchesJson(from url: URL) -> (Set<String>, Set<String>) {
        guard let data = try? Data(contentsOf: url),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return ([], [])
        }
        let enabled = Set((obj["enabled"] as? [String]) ?? [])
        let disabled = Set((obj["disabled"] as? [String]) ?? [])
        return (enabled, disabled)
    }

    private func writePatchesJson(enabled: Set<String>, disabled: Set<String>) {
        let payload: [String: [String]] = [
            "enabled": enabled.sorted(),
            "disabled": disabled.sorted(),
        ]
        if let data = try? JSONSerialization.data(withJSONObject: payload, options: [.prettyPrinted, .sortedKeys]) {
            try? data.write(to: patchesJsonURL, options: .atomic)
        }
    }

    // MARK: - Save Data Management

    nonisolated private static func resolveSaveRootURL(dataRoot: URL, titleID: String) -> URL {
        let base = dataRoot.appendingPathComponent("user/savedata", isDirectory: true)
        if let users = try? FileManager.default.contentsOfDirectory(at: base, includingPropertiesForKeys: nil) {
            for userURL in users {
                let candidate = userURL.appendingPathComponent(titleID, isDirectory: true)
                if FileManager.default.fileExists(atPath: candidate.path) {
                    return candidate
                }
            }
        }
        return base.appendingPathComponent("1/\(titleID)", isDirectory: true)
    }

    var activeSaveRootURL: URL {
        Self.resolveSaveRootURL(dataRoot: dataRootURL, titleID: activeTitleID)
    }

    var backupsRootURL: URL {
        dataRootURL.appendingPathComponent("backups", isDirectory: true)
    }

    func reloadSaves() {
        savesReloadTask?.cancel()
        savesReloadTask = Task {
            await reloadSavesAsync()
        }
    }

    private func reloadSavesAsync() async {
        let dataRoot = dataRootURL
        let titleID = activeTitleID
        let backupsRoot = backupsRootURL

        let (slots, backups) = await Task.detached(priority: .utility) { () -> ([SaveSlotEntry], [SaveBackupEntry]) in
            let fm = FileManager.default
            let saveRoot = Self.resolveSaveRootURL(dataRoot: dataRoot, titleID: titleID)
            var loadedSlots: [SaveSlotEntry] = []

            if let items = try? fm.contentsOfDirectory(at: saveRoot, includingPropertiesForKeys: [.isDirectoryKey, .contentModificationDateKey]) {
                for item in items {
                    if Task.isCancelled { return ([], []) }
                    let name = item.lastPathComponent
                    guard !name.hasSuffix(".sce_sys"), !name.hasSuffix(".memory"), !name.hasPrefix(".") else { continue }
                    let vals = try? item.resourceValues(forKeys: [.isDirectoryKey, .contentModificationDateKey])
                    guard vals?.isDirectory == true else { continue }

                    let metaParam = saveRoot.appendingPathComponent("\(name).sce_sys/param.bin")
                    let (title, subtitle, detail) = Self.readOrbisSaveParam(from: metaParam)
                    let bytes = Self.directorySize(at: item)
                    let modified = vals?.contentModificationDate.map(Self.formatModificationDate) ?? ""

                    loadedSlots.append(
                        SaveSlotEntry(
                            directoryName: name,
                            title: title.isEmpty ? name : title,
                            subtitle: subtitle,
                            detail: detail,
                            modifiedDate: modified,
                            bytes: bytes,
                            path: item
                        )
                    )
                }
            }
            loadedSlots.sort { $0.directoryName < $1.directoryName }

            var loadedBackups: [SaveBackupEntry] = []
            if let items = try? fm.contentsOfDirectory(at: backupsRoot, includingPropertiesForKeys: [.isDirectoryKey, .contentModificationDateKey]) {
                for item in items where item.lastPathComponent.hasPrefix("saves-") {
                    if Task.isCancelled { return ([], []) }
                    let vals = try? item.resourceValues(forKeys: [.isDirectoryKey, .contentModificationDateKey])
                    guard vals?.isDirectory == true else { continue }
                    loadedBackups.append(
                        SaveBackupEntry(
                            name: item.lastPathComponent,
                            modifiedDate: vals?.contentModificationDate.map(Self.formatModificationDate) ?? "",
                            bytes: Self.directorySize(at: item),
                            path: item
                        )
                    )
                }
            }
            loadedBackups.sort { $0.name > $1.name }

            return (loadedSlots, loadedBackups)
        }.value

        guard !Task.isCancelled else { return }
        saveSlots = slots
        saveBackups = backups
    }

    private static let backupStampFormatter: DateFormatter = {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.dateFormat = "yyyyMMdd-HHmmss"
        return formatter
    }()

    func createSaveBackup(label: String = "manual") {
        let fm = FileManager.default
        guard !saveSlots.isEmpty else {
            postNotice("No save data exists yet to back up.", isError: true)
            return
        }
        let stamp = Self.backupStampFormatter.string(from: Date())
        let saveRoot = activeSaveRootURL
        let dest = backupsRootURL.appendingPathComponent("saves-\(stamp)-\(label)", isDirectory: true)
        do {
            try fm.createDirectory(at: backupsRootURL, withIntermediateDirectories: true)
            try fm.copyItem(at: saveRoot, to: dest)
            reloadSaves()
            postNotice("Created save backup '\(dest.lastPathComponent)'.")
        } catch {
            postNotice("Backup failed: \(error.localizedDescription)", isError: true)
        }
    }

    func restoreSaveBackup(_ backup: SaveBackupEntry) {
        let fm = FileManager.default
        if !saveSlots.isEmpty {
            createSaveBackup(label: "pre-restore")
        }
        let saveRoot = activeSaveRootURL
        do {
            if fm.fileExists(atPath: saveRoot.path) {
                try fm.removeItem(at: saveRoot)
            }
            try fm.createDirectory(at: saveRoot.deletingLastPathComponent(), withIntermediateDirectories: true)
            try fm.copyItem(at: backup.path, to: saveRoot)
            reloadSaves()
            postNotice("Restored save backup '\(backup.name)'.")
        } catch {
            postNotice("Restore failed: \(error.localizedDescription)", isError: true)
        }
    }

    func deleteSaveBackup(_ backup: SaveBackupEntry) {
        do {
            try FileManager.default.removeItem(at: backup.path)
            reloadSaves()
        } catch {
            postNotice("Could not remove backup: \(error.localizedDescription)", isError: true)
        }
    }

    func importSaveFolder() {
        guard let picked = chooseFolder(title: "Select Decrypted PS4 Save (with sce_sys/param.sfo) or Save Backup") else {
            return
        }
        let fm = FileManager.default
        let sfoURL = picked.appendingPathComponent("sce_sys/param.sfo")
        let saveRoot = activeSaveRootURL

        if fm.fileExists(atPath: sfoURL.path) {
            let sfo = SfoParser.parse(url: sfoURL)
            guard let slotDir = sfo["SAVEDATA_DIRECTORY"], !slotDir.isEmpty, !slotDir.contains("/") else {
                postNotice("param.sfo is missing a valid SAVEDATA_DIRECTORY.", isError: true)
                return
            }
            if !saveSlots.isEmpty {
                createSaveBackup(label: "pre-import")
            }
            let target = saveRoot.appendingPathComponent(slotDir, isDirectory: true)
            let meta = saveRoot.appendingPathComponent("\(slotDir).sce_sys", isDirectory: true)
            do {
                try? fm.removeItem(at: target)
                try? fm.removeItem(at: meta)
                try fm.createDirectory(at: target, withIntermediateDirectories: true)
                try fm.createDirectory(at: meta, withIntermediateDirectories: true)
                for item in try fm.contentsOfDirectory(at: picked, includingPropertiesForKeys: nil)
                where item.lastPathComponent != "sce_sys" {
                    try fm.copyItem(at: item, to: target.appendingPathComponent(item.lastPathComponent))
                }
                let paramBin = Self.makeOrbisSaveParam(
                    title: sfo["MAINTITLE"] ?? "",
                    subtitle: sfo["SUBTITLE"] ?? "",
                    detail: sfo["DETAIL"] ?? ""
                )
                try paramBin.write(to: meta.appendingPathComponent("param.bin"), options: .atomic)
                let iconURL = picked.appendingPathComponent("sce_sys/icon0.png")
                if fm.fileExists(atPath: iconURL.path) {
                    try? fm.copyItem(at: iconURL, to: meta.appendingPathComponent("icon0.png"))
                }
                reloadSaves()
                postNotice("Imported decrypted PS4 save slot '\(slotDir)'.")
            } catch {
                postNotice("Save import failed: \(error.localizedDescription)", isError: true)
            }
        } else {
            // Runtime layout folder (<slot> + <slot>.sce_sys)
            if !saveSlots.isEmpty {
                createSaveBackup(label: "pre-import")
            }
            do {
                try? fm.removeItem(at: saveRoot)
                try fm.createDirectory(at: saveRoot.deletingLastPathComponent(), withIntermediateDirectories: true)
                try fm.copyItem(at: picked, to: saveRoot)
                reloadSaves()
                postNotice("Imported save folder '\(picked.lastPathComponent)'.")
            } catch {
                postNotice("Save import failed: \(error.localizedDescription)", isError: true)
            }
        }
    }

    // MARK: - DLC Management

    var dlcRootURL: URL {
        dataRootURL.appendingPathComponent("dlc", isDirectory: true)
    }

    func reloadDLC() {
        dlcReloadTask?.cancel()
        dlcReloadTask = Task {
            await reloadDLCAsync()
        }
    }

    private func reloadDLCAsync() async {
        let dlcRoot = dlcRootURL
        let disabledLabels = Set(
            launcherIni.string("dlc_disabled")
                .split(separator: ",")
                .map { $0.trimmingCharacters(in: .whitespaces) }
                .filter { !$0.isEmpty }
        )

        let entries = await Task.detached(priority: .utility) { () -> [DlcPackageEntry] in
            guard let items = try? FileManager.default.contentsOfDirectory(at: dlcRoot, includingPropertiesForKeys: nil) else {
                return []
            }
            var result: [DlcPackageEntry] = []
            for item in items.filter({ $0.pathExtension.lowercased() == "pkg" }).sorted(by: { $0.lastPathComponent < $1.lastPathComponent }) {
                if Task.isCancelled { return [] }
                let (valid, label, note) = Self.inspectPkgHeader(at: item)
                let key = label.isEmpty ? item.lastPathComponent : label
                result.append(
                    DlcPackageEntry(
                        fileName: item.lastPathComponent,
                        contentLabel: label,
                        statusNote: note,
                        isValid: valid,
                        path: item,
                        isEnabled: !disabledLabels.contains(key)
                    )
                )
            }
            return result
        }.value

        guard !Task.isCancelled else { return }
        dlcPackages = entries
    }

    func addDlcPackages() {
        let urls = chooseFiles(title: "Select CTR Nitro-Fueled Add-On .pkg Files", allowedExtensions: ["pkg"])
        guard !urls.isEmpty else { return }
        let fm = FileManager.default
        try? fm.createDirectory(at: dlcRootURL, withIntermediateDirectories: true)
        var added = 0
        for src in urls {
            let dest = dlcRootURL.appendingPathComponent(src.lastPathComponent)
            try? fm.removeItem(at: dest)
            if (try? fm.copyItem(at: src, to: dest)) != nil {
                added += 1
            }
        }
        reloadDLC()
        postNotice("Installed \(added) DLC package(s).")
    }

    func setDlcPackageEnabled(_ pkg: DlcPackageEntry, enabled: Bool) {
        if let index = dlcPackages.firstIndex(where: { $0.id == pkg.id }) {
            dlcPackages[index].isEnabled = enabled
        }
        var disabled = Set(
            launcherIni.string("dlc_disabled")
                .split(separator: ",")
                .map { $0.trimmingCharacters(in: .whitespaces) }
                .filter { !$0.isEmpty }
        )
        let idKey = pkg.contentLabel.isEmpty ? pkg.fileName : pkg.contentLabel
        if enabled {
            disabled.remove(idKey)
        } else {
            disabled.insert(idKey)
        }
        launcherIni.set("dlc_disabled", disabled.sorted().joined(separator: ","))
        saveLauncherIni()
    }

    func removeDlcPackage(_ pkg: DlcPackageEntry) {
        try? FileManager.default.removeItem(at: pkg.path)
        reloadDLC()
    }

    func revealInFinder(_ url: URL) {
        NSWorkspace.shared.activateFileViewerSelecting([url])
    }

    // MARK: - Streaming Subprocess Runner

    func appendLog(_ line: String) {
        appendLogLines([line])
    }

    /// Appends a batch of lines with one append and at most one trim, instead of invalidating
    /// observers (and doing an O(n) `removeFirst`) once per line while the game streams output.
    func appendLogLines(_ lines: [String]) {
        guard !lines.isEmpty else { return }
        var entries: [ConsoleLogLine] = []
        entries.reserveCapacity(lines.count)
        for text in lines {
            entries.append(ConsoleLogLine(id: nextConsoleLineID, text: text))
            nextConsoleLineID += 1
        }
        consoleLines.append(contentsOf: entries)
        let overflow = consoleLines.count - Self.maxConsoleLines
        if overflow > 0 {
            consoleLines.removeFirst(overflow)
        }
        if let latest = lines.last(where: { !$0.trimmingCharacters(in: .whitespaces).isEmpty }) {
            lastStatusLine = latest
        }
    }

    func clearConsole() {
        consoleLines.removeAll()
    }

    /// Splits decoded process output into non-empty lines (handles `\n`, `\r\n` and bare `\r`).
    nonisolated private static func splitLogLines(_ data: Data) -> [String] {
        String(decoding: data, as: UTF8.self)
            .split(whereSeparator: \.isNewline)
            .map(String.init)
    }

    /// Strips Xcode/debugger/Metal-validation instrumentation from inherited environment variables
    /// so launching from Xcode matches a standalone `.app` run and doesn't inject debug dylibs or
    /// `MTL_DEBUG_LAYER=1` into the native Apple Silicon `sacredfire` runtime.
    nonisolated static func sanitizedChildEnvironment(
        overrides: [String: String] = [:]
    ) -> [String: String] {
        let strippedExactKeys: Set<String> = [
            "DYLD_INSERT_LIBRARIES",
            "DYLD_LIBRARY_PATH",
            "DYLD_FRAMEWORK_PATH",
            "DYLD_FALLBACK_LIBRARY_PATH",
            "DYLD_FALLBACK_FRAMEWORK_PATH",
            "DYLD_IMAGE_SUFFIX",
            "DYLD_PRINT_LIBRARIES",
            "MTL_DEBUG_LAYER",
            "MTL_SHADER_VALIDATION",
            "MTL_CAPTURE_ENABLED",
            "METAL_DEVICE_WRAPPER_TYPE",
            "METAL_DEBUG_ERROR_MODE",
            "MallocNanoZone",
            "MallocScribble",
            "MallocGuardEdges",
            "MallocStackLogging",
            "MallocStackLoggingNoCompact",
            "NSUnbufferedIO",
            "SQLITE_ENABLE_THREAD_ASSERTIONS",
            "SWIFTUI_VIEW_DEBUG",
            "IDE_DISABLED_OS_ACTIVITY_DT_MODE",
            "XCODE_RUNNING_FOR_PREVIEWS",
            "__XCODE_BUILT_PRODUCTS_DIR_PATHS",
        ]
        let strippedPrefixes = [
            "MTL_DEBUG_",
            "METAL_DEBUG_",
            "OS_LOG_DT_",
            "__XPC_DYLD_",
            "IDE_",
        ]

        var env = ProcessInfo.processInfo.environment.filter { key, _ in
            if strippedExactKeys.contains(key) { return false }
            for prefix in strippedPrefixes where key.hasPrefix(prefix) {
                return false
            }
            return true
        }
        for (k, v) in overrides {
            if v.isEmpty {
                env.removeValue(forKey: k)
            } else {
                env[k] = v
            }
        }
        return env
    }

    private func runStreamingProcess(
        executable: String,
        arguments: [String],
        currentDirectory: URL,
        environmentOverrides: [String: String]
    ) async -> Int32 {
        // Prevent macOS App Nap from throttling or suspending the occluded launcher window while
        // the game runs fullscreen, which would otherwise stop draining the child stdout/stderr pipe.
        let activity = ProcessInfo.processInfo.beginActivity(
            options: .userInitiatedAllowingIdleSystemSleep,
            reason: "Running CTR Nitro-Fueled child process and draining console output"
        )
        defer {
            ProcessInfo.processInfo.endActivity(activity)
        }

        let process = Process()
        process.executableURL = URL(fileURLWithPath: executable)
        process.arguments = arguments
        process.currentDirectoryURL = currentDirectory
        process.environment = Self.sanitizedChildEnvironment(overrides: environmentOverrides)

        let pipe = Pipe()
        process.standardOutput = pipe
        process.standardError = pipe
        process.standardInput = FileHandle.nullDevice

        // Bounded stream so the dedicated pipe-reader queue always drains the kernel pipe at full
        // speed even if MainActor is momentarily busy; the full log is still persisted by run.py.
        let (chunkStream, chunkContinuation) = AsyncStream<Data>.makeStream(bufferingPolicy: .bufferingNewest(256))
        let (exitStream, exitContinuation) = AsyncStream<Int32>.makeStream(bufferingPolicy: .bufferingNewest(1))
        let processExited = OSAllocatedUnfairLock(initialState: false)

        process.terminationHandler = { terminated in
            processExited.withLock { $0 = true }
            exitContinuation.yield(terminated.terminationStatus)
            exitContinuation.finish()
        }

        let logConsumer = Task.detached(priority: .utility) { [weak self] in
            var pending = Data()
            for await chunk in chunkStream {
                pending.append(chunk)
                guard let lastNewline = pending.lastIndex(of: UInt8(ascii: "\n")) else { continue }
                let complete = Data(pending[pending.startIndex...lastNewline])
                pending = Data(pending[pending.index(after: lastNewline)...])
                let lines = Self.splitLogLines(complete)
                if !lines.isEmpty {
                    await MainActor.run { [weak self] in
                        self?.appendLogLines(lines)
                    }
                }
            }
            if !pending.isEmpty {
                let lines = Self.splitLogLines(pending)
                if !lines.isEmpty {
                    await MainActor.run { [weak self] in
                        self?.appendLogLines(lines)
                    }
                }
            }
        }

        do {
            try process.run()
            let pid = process.processIdentifier
            setpgid(pid, pid)
            self.activeProcess = process
            self.activeProcessGroupID = pid
        } catch {
            process.terminationHandler = nil
            processExited.withLock { $0 = true }
            exitContinuation.finish()
            chunkContinuation.finish()
            try? pipe.fileHandleForWriting.close()
            try? pipe.fileHandleForReading.close()
            appendLog("Failed to start \(executable): \(error.localizedDescription)")
            return -1
        }

        // Close the parent's copy of the write end so the read end receives clean EOF when the
        // child exits.
        try? pipe.fileHandleForWriting.close()

        // Drain the read end on a dedicated queue with POSIX poll/read instead of
        // FileHandle.readabilityHandler so pipe draining is immune to GCD timer coalescing and
        // never occupies the Swift cooperative thread pool.
        let readHandle = pipe.fileHandleForReading
        let readerQueue = DispatchQueue(label: "com.ctr.launcher.process-pipe-reader", qos: .userInitiated)
        readerQueue.async {
            let fd = readHandle.fileDescriptor
            var buffer = [UInt8](repeating: 0, count: 16_384)
            var pfd = pollfd(fd: fd, events: Int16(POLLIN | POLLHUP), revents: 0)
            var idlePollsAfterExit = 0
            while fd >= 0 {
                pfd.revents = 0
                let ready = Darwin.poll(&pfd, 1, 250)
                if ready > 0 {
                    let count = Darwin.read(fd, &buffer, buffer.count)
                    if count > 0 {
                        idlePollsAfterExit = 0
                        chunkContinuation.yield(Data(buffer[0..<count]))
                    } else if count == 0 {
                        break
                    } else if errno == EINTR {
                        continue
                    } else {
                        break
                    }
                } else if ready == 0 {
                    if processExited.withLock({ $0 }) {
                        idlePollsAfterExit += 1
                        if idlePollsAfterExit >= 4 {
                            break
                        }
                    }
                } else if errno == EINTR {
                    continue
                } else {
                    break
                }
            }
            try? readHandle.close()
            chunkContinuation.finish()
        }

        var exitCode: Int32 = -1
        for await status in exitStream {
            exitCode = status
        }

        await logConsumer.value
        self.activeProcess = nil
        self.activeProcessGroupID = 0
        return exitCode
    }

    // MARK: - Nonisolated Filesystem & Binary Helpers

    nonisolated static func findExecutable(named name: String, extraDirs: [String]) -> String? {
        let fm = FileManager.default
        let pathDirs = (ProcessInfo.processInfo.environment["PATH"] ?? "")
            .split(separator: ":")
            .map(String.init)
        for dir in extraDirs + pathDirs {
            let candidate = "\(dir)/\(name)"
            if fm.isExecutableFile(atPath: candidate) {
                return candidate
            }
        }
        return nil
    }

    nonisolated static func runCommandSync(
        executable: String,
        arguments: [String],
        currentDirectory: URL? = nil,
        environmentOverrides: [String: String] = [:]
    ) -> (exitCode: Int32, output: String) {
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: executable)
        proc.arguments = arguments
        if let currentDirectory {
            proc.currentDirectoryURL = currentDirectory
        }
        proc.environment = sanitizedChildEnvironment(overrides: environmentOverrides)
        let pipe = Pipe()
        proc.standardOutput = pipe
        proc.standardError = pipe
        proc.standardInput = FileHandle.nullDevice
        do {
            try proc.run()
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            proc.waitUntilExit()
            return (proc.terminationStatus, String(decoding: data, as: UTF8.self))
        } catch {
            return (-1, error.localizedDescription)
        }
    }

    nonisolated private static func findDumpLayout(in dir: URL, allowPreExtracted: Bool = false) -> (files: URL, sys: URL, isSplit: Bool)? {
        let fm = FileManager.default
        let flatEboot = dir.appendingPathComponent("eboot.bin")
        let flatSfo = dir.appendingPathComponent("sce_sys/param.sfo")
        let image0 = dir.appendingPathComponent("Image0")
        let image0Eboot = image0.appendingPathComponent("eboot.bin")

        if fm.fileExists(atPath: flatEboot.path),
           fm.fileExists(atPath: flatSfo.path),
           (!fm.fileExists(atPath: image0Eboot.path) || fm.fileExists(atPath: dir.appendingPathComponent("sce_module").path)) {
            return (dir, dir.appendingPathComponent("sce_sys"), false)
        }

        if fm.fileExists(atPath: image0Eboot.path) {
            for sysCandidate in [
                image0.appendingPathComponent("sce_sys"),
                dir.appendingPathComponent("Sc0"),
                dir.appendingPathComponent("sce_sys"),
            ] where fm.fileExists(atPath: sysCandidate.appendingPathComponent("param.sfo").path) {
                return (image0, sysCandidate, true)
            }
        }

        // Pre-extracted installation from another device: accept eboot.bin even if sce_sys/param.sfo
        // was stripped or is located in a sibling/Sc0 folder.
        if allowPreExtracted {
            if fm.fileExists(atPath: flatEboot.path) {
                for sysCandidate in [
                    dir.appendingPathComponent("sce_sys"),
                    dir.appendingPathComponent("Sc0"),
                    dir,
                ] {
                    return (dir, sysCandidate, false)
                }
            }
            if fm.fileExists(atPath: image0Eboot.path) {
                return (image0, dir.appendingPathComponent("Sc0"), true)
            }
        }
        return nil
    }

    nonisolated static func resolveGameRoot(_ dir: URL) -> URL {
        if findDumpLayout(in: dir, allowPreExtracted: true) != nil {
            return dir
        }
        if dir.lastPathComponent.lowercased() == "image0",
           findDumpLayout(in: dir.deletingLastPathComponent(), allowPreExtracted: true) != nil {
            return dir.deletingLastPathComponent()
        }
        guard let children = try? FileManager.default.contentsOfDirectory(at: dir, includingPropertiesForKeys: nil) else {
            return dir
        }
        // Check direct children and 1-level deeper (e.g. a portable SacredFire install with orig/CUSA13795)
        for candidate in [
            dir.appendingPathComponent("orig/CUSA13795"),
            dir.appendingPathComponent("orig/CUSA14876"),
            dir.appendingPathComponent("CUSA13795"),
            dir.appendingPathComponent("CUSA14876"),
            dir.appendingPathComponent("CUSA13795-1.21"),
            dir.appendingPathComponent("CUSA14876-1.21"),
        ] where findDumpLayout(in: candidate, allowPreExtracted: true) != nil {
            return candidate
        }
        var singleMatch: URL?
        for child in children {
            if findDumpLayout(in: child, allowPreExtracted: true) != nil {
                if singleMatch != nil {
                    return dir
                }
                singleMatch = child
            }
        }
        return singleMatch ?? dir
    }

    nonisolated static func analyzeDumpFolder(_ dir: URL, allowPreExtracted: Bool = false) -> GameFolderInfo {
        var info = GameFolderInfo(path: dir.path)
        var isDir: ObjCBool = false
        guard FileManager.default.fileExists(atPath: dir.path, isDirectory: &isDir), isDir.boolValue else {
            info.kind = .missing
            return info
        }
        guard let layout = findDumpLayout(in: dir, allowPreExtracted: allowPreExtracted) else {
            info.kind = .notGame
            return info
        }
        info.isSplitPkgLayout = layout.isSplit

        // Verify decrypted ELF (\x7FELF) or plaintext PS4 SELF (\x4F\x15\x3D\x1D whose embedded ELF header is present)
        let ebootURL = layout.files.appendingPathComponent("eboot.bin")
        if let fh = try? FileHandle(forReadingFrom: ebootURL) {
            let headerData = (try? fh.read(upToCount: 4096)) ?? Data()
            try? fh.close()
            let isPlainElf = headerData.count >= 4
                && headerData[0] == 0x7F && headerData[1] == 0x45 && headerData[2] == 0x4C && headerData[3] == 0x46
            var isPlainSelf = false
            if !isPlainElf && headerData.count >= 32
                && headerData[0] == 0x4F && headerData[1] == 0x15 && headerData[2] == 0x3D && headerData[3] == 0x1D {
                let segCount = Int(headerData[24]) | (Int(headerData[25]) << 8)
                let elfBase = 32 + segCount * 32
                if elfBase + 4 <= headerData.count {
                    isPlainSelf = headerData[elfBase] == 0x7F
                        && headerData[elfBase + 1] == 0x45
                        && headerData[elfBase + 2] == 0x4C
                        && headerData[elfBase + 3] == 0x46
                }
            }
            if !isPlainElf && !isPlainSelf {
                info.kind = .encryptedSelf
                return info
            }
        }

        let sfo = SfoParser.parse(url: layout.sys.appendingPathComponent("param.sfo"))
        info.titleID = sfo["TITLE_ID"] ?? ""
        info.titleName = sfo["TITLE"] ?? ""
        info.version = sfo["APP_VER"] ?? ""
        info.category = sfo["CATEGORY"] ?? ""

        if allowPreExtracted {
            if info.titleID.isEmpty {
                let upperPath = dir.path.uppercased()
                if upperPath.contains(CTRConstants.europeTitleID) || upperPath.contains("EU") {
                    info.titleID = CTRConstants.europeTitleID
                } else {
                    info.titleID = CTRConstants.americasTitleID
                }
            }
            if info.version.isEmpty {
                info.version = CTRConstants.requiredUpdateVersion
            }
            guard CTRConstants.supportedTitleIDs.contains(info.titleID) else {
                info.kind = .otherTitle
                return info
            }
            info.bytes = directorySize(at: layout.isSplit ? layout.files : dir)
            info.kind = .complete
            return info
        }

        guard CTRConstants.supportedTitleIDs.contains(info.titleID) else {
            info.kind = .otherTitle
            return info
        }
        if info.category == "gd" {
            info.bytes = directorySize(at: layout.isSplit ? layout.files : dir)
            // Note: A pre-merged folder on another device often retains the base game's param.sfo
            // (CATEGORY="gd", APP_VER="01.00") if only eboot.bin + archives were overwritten, OR
            // has APP_VER="01.21" with CATEGORY="gd". If APP_VER=="01.21" and size >= 10 GiB, treat as complete!
            if info.version == CTRConstants.requiredUpdateVersion && info.bytes >= CTRConstants.completeGameMinBytes {
                info.kind = .complete
            } else {
                info.kind = .base
            }
        } else if info.version != CTRConstants.requiredUpdateVersion {
            info.kind = .otherVersion
        } else {
            info.bytes = directorySize(at: layout.isSplit ? layout.files : dir)
            info.kind = info.bytes >= CTRConstants.completeGameMinBytes ? .complete : .update
        }
        return info
    }

    nonisolated static func collectLayoutFiles(in dir: URL) -> [(source: URL, relativePath: String)] {
        guard let layout = findDumpLayout(in: dir) else { return [] }
        var results: [(URL, String)] = []
        let regularFileKey: Set<URLResourceKey> = [.isRegularFileKey]

        func walk(_ base: URL, prefix: String) {
            let baseStd = base.standardizedFileURL
            let basePath = baseStd.path
            let basePrefix = basePath.hasSuffix("/") ? basePath : basePath + "/"
            lazy var baseComponents = baseStd.pathComponents

            guard let enumerator = FileManager.default.enumerator(
                at: baseStd,
                includingPropertiesForKeys: [.isRegularFileKey],
                options: [.skipsHiddenFiles]
            ) else { return }

            for case let fileURL as URL in enumerator {
                guard let vals = try? fileURL.resourceValues(forKeys: regularFileKey),
                      vals.isRegularFile == true else { continue }
                let filePath = fileURL.standardizedFileURL.path
                let rel: String
                if filePath.hasPrefix(basePrefix) {
                    rel = String(filePath.dropFirst(basePrefix.count))
                } else {
                    let comps = fileURL.standardizedFileURL.pathComponents
                    guard comps.count > baseComponents.count else { continue }
                    rel = comps.dropFirst(baseComponents.count).joined(separator: "/")
                }
                guard !rel.isEmpty else { continue }
                let fullRel = prefix.isEmpty ? rel : "\(prefix)/\(rel)"
                results.append((fileURL, fullRel))
            }
        }

        walk(layout.files, prefix: "")
        if layout.isSplit && layout.sys.standardizedFileURL != layout.files.appendingPathComponent("sce_sys").standardizedFileURL {
            walk(layout.sys, prefix: "sce_sys")
        }
        return results
    }

    /// Collects files across `sources` (e.g. Base + Update 01.21) and deduplicates by relative path
    /// so later sources win without linking or copying overwritten base files first.
    nonisolated static func deduplicatedLayoutEntries(for sources: [URL]) -> [(source: URL, relativePath: String)] {
        guard sources.count > 1 else {
            return sources.first.map { collectLayoutFiles(in: $0) } ?? []
        }
        var entries: [(source: URL, relativePath: String)] = []
        var indexByPath: [String: Int] = [:]
        for source in sources {
            for item in collectLayoutFiles(in: source) {
                if let existing = indexByPath[item.relativePath] {
                    entries[existing] = item
                } else {
                    indexByPath[item.relativePath] = entries.count
                    entries.append(item)
                }
            }
        }
        return entries
    }

    nonisolated private static func directorySize(at url: URL) -> UInt64 {
        let resourceKeys: Set<URLResourceKey> = [.isRegularFileKey, .fileSizeKey]
        guard let enumerator = FileManager.default.enumerator(
            at: url,
            includingPropertiesForKeys: [.isRegularFileKey, .fileSizeKey],
            options: []
        ) else { return 0 }
        var total: UInt64 = 0
        for case let fileURL as URL in enumerator {
            if let vals = try? fileURL.resourceValues(forKeys: resourceKeys),
               vals.isRegularFile == true,
               let size = vals.fileSize {
                total += UInt64(max(0, size))
            }
        }
        return total
    }

    nonisolated private static func formatModificationDate(_ date: Date) -> String {
        date.formatted(date: .abbreviated, time: .shortened)
    }

    nonisolated private static func readOrbisSaveParam(from url: URL) -> (String, String, String) {
        guard let data = try? Data(contentsOf: url), data.count >= 1280 else {
            return ("", "", "")
        }
        func cString(_ range: Range<Int>) -> String {
            let slice = data[range]
            if let zero = slice.firstIndex(of: 0) {
                return String(decoding: data[range.lowerBound..<zero], as: UTF8.self)
            }
            return String(decoding: slice, as: UTF8.self)
        }
        return (cString(0..<128), cString(128..<256), cString(256..<1280))
    }

    nonisolated private static func makeOrbisSaveParam(title: String, subtitle: String, detail: String) -> Data {
        var data = Data(count: 1328)
        func writeFixed(_ str: String, offset: Int, maxLen: Int) {
            let bytes = Array(str.utf8.prefix(maxLen - 1))
            data.replaceSubrange(offset..<(offset + bytes.count), with: bytes)
        }
        writeFixed(title, offset: 0, maxLen: 128)
        writeFixed(subtitle, offset: 128, maxLen: 128)
        writeFixed(detail, offset: 256, maxLen: 1024)
        var mtime = Int64(Date().timeIntervalSince1970).littleEndian
        withUnsafeBytes(of: &mtime) { ptr in
            data.replaceSubrange(1288..<1296, with: ptr)
        }
        return data
    }

    nonisolated private static func inspectPkgHeader(at url: URL) -> (Bool, String, String) {
        guard let fh = try? FileHandle(forReadingFrom: url) else {
            return (false, "", "Cannot read file")
        }
        let header = (try? fh.read(upToCount: 0x80)) ?? Data()
        try? fh.close()
        guard header.count >= 0x70,
              header[0] == 0x7F, header[1] == 0x43, header[2] == 0x4E, header[3] == 0x54 else { // "\x7FCNT"
            return (false, "", "Not a PS4 PKG header")
        }
        let contentIDSlice = header[0x40..<0x64]
        let endIdx = contentIDSlice.firstIndex(of: 0) ?? contentIDSlice.endIndex
        let contentID = String(decoding: header[0x40..<endIdx], as: UTF8.self)
        let parts = contentID.split(separator: "-")
        let label = parts.count >= 3 ? String(parts[2]) : contentID
        return (true, label, contentID)
    }

    // Simple XML helpers matching upstream patches/*.xml
    nonisolated private static func extractXmlTagContents(tag: String, in xml: String) -> [String] {
        let open = "<\(tag)>"
        let close = "</\(tag)>"
        var results: [String] = []
        var searchRange = xml.startIndex..<xml.endIndex
        while let openRange = xml.range(of: open, range: searchRange),
              let closeRange = xml.range(of: close, range: openRange.upperBound..<xml.endIndex) {
            let val = xml[openRange.upperBound..<closeRange.lowerBound].trimmingCharacters(in: .whitespacesAndNewlines)
            results.append(val)
            searchRange = closeRange.upperBound..<xml.endIndex
        }
        return results
    }

    nonisolated private static func extractMetadataAttributes(in xml: String) -> [[String: String]] {
        var list: [[String: String]] = []
        var searchRange = xml.startIndex..<xml.endIndex
        while let start = xml.range(of: "<Metadata", range: searchRange),
              let end = xml.range(of: ">", range: start.upperBound..<xml.endIndex) {
            let body = String(xml[start.upperBound..<end.lowerBound])
            list.append(parseXmlAttributes(body))
            searchRange = end.upperBound..<xml.endIndex
        }
        return list
    }

    nonisolated private static func parseXmlAttributes(_ body: String) -> [String: String] {
        var out: [String: String] = [:]
        let chars = Array(body)
        var i = 0
        while i < chars.count {
            while i < chars.count && chars[i].isWhitespace || (i < chars.count && chars[i] == "/") {
                i += 1
            }
            let nameStart = i
            while i < chars.count && chars[i] != "=" && !chars[i].isWhitespace {
                i += 1
            }
            let name = String(chars[nameStart..<i])
            while i < chars.count && chars[i].isWhitespace { i += 1 }
            guard i < chars.count, chars[i] == "=" else { break }
            i += 1
            while i < chars.count && chars[i].isWhitespace { i += 1 }
            guard i < chars.count, chars[i] == "\"" || chars[i] == "'" else { break }
            let quote = chars[i]
            i += 1
            let valStart = i
            while i < chars.count && chars[i] != quote { i += 1 }
            let rawVal = String(chars[valStart..<i])
            out[name] = rawVal
                .replacingOccurrences(of: "&quot;", with: "\"")
                .replacingOccurrences(of: "&apos;", with: "'")
                .replacingOccurrences(of: "&lt;", with: "<")
                .replacingOccurrences(of: "&gt;", with: ">")
                .replacingOccurrences(of: "&amp;", with: "&")
            if i < chars.count { i += 1 }
        }
        return out
    }
}
