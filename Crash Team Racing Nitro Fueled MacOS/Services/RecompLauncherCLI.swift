import Darwin
import Foundation

/// Headless CLI entry point for RecompLauncher (`--prepare` and `--play` / `--game`)
/// and direct command-line launches. Without CLI launch flags, returns `nil` so the
/// standard SwiftUI macOS launcher opens unchanged.
nonisolated enum RecompLauncherCLI {
    nonisolated(unsafe) static var cliDataRootOverride: URL?

    private struct ParsedArguments {
        var mode: Mode?
        var gamePath: String?
        var updatePath: String?
        var dataPath: String?
        var passthroughArgs: [String] = []

        enum Mode {
            case prepare
            case play
            case help
        }
    }

    private struct PreparedState: Codable {
        let formatVersion: Int
        let inputGamePath: String
        let inputUpdatePath: String
        let effectiveGamePath: String
        let titleID: String
        let appVersion: String
        let ebootSize: UInt64
        let ebootMtime: Int64
        let updateEbootSize: UInt64
        let updateEbootMtime: Int64
        let runtimeFingerprint: String
    }

    private struct RuntimeTools {
        let engineRoot: URL
        let pythonPath: String
        let arm64SacredfirePath: String
        let arm64KosmicKrispICDPath: String?
        let arm64MoltenVKICDPath: String?
        let aerolibPath: String?
        let supportsMetal4KosmicKrisp: Bool
    }

    private static let preparedFormatVersion = 1

    /// Active child process group ID for forwarding SIGTERM/SIGINT cleanly during `--play`.
    private nonisolated(unsafe) static var activeChildPGID: pid_t = 0

    static func runIfRequested(arguments: [String]) -> Int32? {
        let parsed = parse(arguments: Array(arguments.dropFirst()))
        if let dataPath = parsed.dataPath, !dataPath.isEmpty {
            cliDataRootOverride = URL(fileURLWithPath: dataPath, isDirectory: true)
        }

        guard let mode = parsed.mode else {
            return nil
        }

        switch mode {
        case .help:
            printUsage()
            return 0
        case .prepare:
            return runPrepare(parsed)
        case .play:
            return runPlay(parsed)
        }
    }

    // MARK: - Argument Parsing

    private static func parse(arguments: [String]) -> ParsedArguments {
        var result = ParsedArguments()
        var index = 0
        var afterDoubleDash = false

        while index < arguments.count {
            let arg = arguments[index]
            if afterDoubleDash {
                result.passthroughArgs.append(arg)
                index += 1
                continue
            }

            if arg == "--" {
                afterDoubleDash = true
                index += 1
                continue
            }

            // Ignore macOS LaunchServices / Xcode runtime arguments. `-psn_<id>` is a single token;
            // the NS/Apple user-default overrides may be followed by a value (e.g. `YES`).
            if arg.hasPrefix("-psn_") {
                index += 1
                continue
            }
            if arg == "-NSDocumentRevisionsDebugMode" || arg == "-ApplePersistenceIgnoreState" {
                index += 1
                if index < arguments.count && !arguments[index].hasPrefix("-") {
                    index += 1
                }
                continue
            }

            if arg == "--help" || arg == "-h" {
                result.mode = .help
                index += 1
            } else if arg == "--prepare" {
                result.mode = .prepare
                index += 1
            } else if arg == "--play" {
                if result.mode != .prepare {
                    result.mode = .play
                }
                index += 1
            } else if let value = optionValue(arg, prefix: "--game=", index: &index) {
                result.gamePath = value
                if result.mode == nil {
                    result.mode = .play
                }
            } else if arg == "--game", index + 1 < arguments.count {
                result.gamePath = arguments[index + 1]
                if result.mode == nil {
                    result.mode = .play
                }
                index += 2
            } else if let value = optionValue(arg, prefix: "--update=", index: &index) {
                result.updatePath = value
            } else if arg == "--update", index + 1 < arguments.count {
                result.updatePath = arguments[index + 1]
                index += 2
            } else if let value = optionValue(arg, prefix: "--data=", index: &index) {
                result.dataPath = value
            } else if arg == "--data", index + 1 < arguments.count {
                result.dataPath = arguments[index + 1]
                index += 2
            } else {
                index += 1
            }
        }

        return result
    }

    /// Parses `--name=value` style options. Advances `index` past the token when it matches.
    private static func optionValue(
        _ arg: String,
        prefix: String,
        index: inout Int
    ) -> String? {
        guard arg.hasPrefix(prefix) else { return nil }
        index += 1
        return String(arg.dropFirst(prefix.count))
    }

    private static func printUsage() {
        writeStdout("""
        Crash Team Racing Nitro-Fueled (macOS Apple Silicon)
        Usage:
          --play --game=<path> [--update=<path>] [--data=<path>]
              Launch the game directly without opening the launcher window.
          --prepare --game=<path> [--update=<path>] [--data=<path>]
              Verify the PS4 game dump (and merge optional 01.21 update) and link the runtime.
          --help
              Show this message.
        Without launch flags, opens the macOS SwiftUI launcher window.
        """ + "\n")
    }

    // MARK: - Prepare Step (`--prepare`)

    private static func runPrepare(_ parsed: ParsedArguments) -> Int32 {
        installSignalForwarders()
        emitProgress(0.02, "Checking macOS runtime environment...")

        let dataRoot = resolveDataRoot(cliPath: parsed.dataPath)
        LauncherStore.ensureDataDirectories(at: dataRoot)

        // Clean up any leftover temp directory from an earlier cancelled prepare run
        let fm = FileManager.default
        let mergedTempURL = dataRoot.appendingPathComponent("merged-game.tmp", isDirectory: true)
        if fm.fileExists(atPath: mergedTempURL.path) {
            try? fm.removeItem(at: mergedTempURL)
        }

        guard let tools = discoverRuntimeTools() else {
            return 1
        }

        guard let rawGamePath = parsed.gamePath, !rawGamePath.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            emitWrongInput("game", "Select your decrypted PS4 CTR Nitro-Fueled folder (CUSA13795 or CUSA14876).")
            return 1
        }

        let resolvedGameURL = LauncherStore.resolveGameRoot(URL(fileURLWithPath: rawGamePath, isDirectory: true))
        let gameInfo = LauncherStore.analyzeDumpFolder(resolvedGameURL, allowPreExtracted: false)

        let rawUpdatePath = parsed.updatePath?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        let resolvedUpdateURL: URL? = rawUpdatePath.isEmpty
            ? nil
            : LauncherStore.resolveGameRoot(URL(fileURLWithPath: rawUpdatePath, isDirectory: true))
        let updateInfo: GameFolderInfo? = resolvedUpdateURL.map {
            LauncherStore.analyzeDumpFolder($0, allowPreExtracted: false)
        }

        // Validate inputs and report clear wrong-input lines for Easy Setup
        var needsMerge = false
        var mergeSources: [URL] = []
        var effectiveTitleID = gameInfo.titleID
        var effectiveVersion = gameInfo.version

        switch gameInfo.kind {
        case .empty, .missing:
            emitWrongInput("game", "The selected game folder does not exist on disk.")
            return 1
        case .notGame:
            emitWrongInput("game", "Missing eboot.bin or sce_sys/param.sfo. Select your decrypted PS4 dump folder (CUSA13795 or CUSA14876).")
            return 1
        case .encryptedSelf:
            emitWrongInput("game", "Encrypted PS4 FSELF detected. eboot.bin must be decrypted before setup.")
            return 1
        case .otherTitle:
            emitWrongInput("game", "Found PS4 title \(gameInfo.titleID). Crash Team Racing Nitro-Fueled requires CUSA13795 (Americas) or CUSA14876 (Europe).")
            return 1
        case .otherVersion:
            emitWrongInput("game", "Found version \(gameInfo.version). Crash Team Racing Nitro-Fueled requires update 01.21.")
            return 1
        case .update:
            emitWrongInput("game", "This folder is only the 01.21 update patch. Select your merged v01.21 game folder (or your v01.00 base game folder, with the 01.21 update in Add-ons).")
            return 1
        case .base:
            guard let resolvedUpdateURL, let updateInfo else {
                emitWrongInput("game", "This folder is the v01.00 base game. Select a merged v01.21 folder here, or add your decrypted 01.21 update folder in Add-ons.")
                return 1
            }
            guard updateInfo.kind == .update || updateInfo.kind == .complete else {
                emitWrongInput("update", "Invalid 01.21 update folder: \(updateInfo.statusSummary)")
                return 1
            }
            guard updateInfo.titleID == gameInfo.titleID else {
                emitWrongInput("update", "Region mismatch: base game is \(gameInfo.titleID) but update is \(updateInfo.titleID).")
                return 1
            }
            needsMerge = true
            mergeSources = [resolvedGameURL, resolvedUpdateURL]
            effectiveTitleID = updateInfo.titleID
            effectiveVersion = updateInfo.version.isEmpty ? CTRConstants.requiredUpdateVersion : updateInfo.version
        case .complete:
            if gameInfo.isSplitPkgLayout {
                needsMerge = true
                mergeSources = [resolvedGameURL]
            }
            if effectiveVersion.isEmpty {
                effectiveVersion = CTRConstants.requiredUpdateVersion
            }
        }

        let mergedGameURL = dataRoot.appendingPathComponent("merged-game", isDirectory: true)
        let effectiveGameURL = needsMerge ? mergedGameURL : resolvedGameURL
        let preparedURL = dataRoot.appendingPathComponent("prepared.json")
        let outDir = dataRoot.appendingPathComponent("out", isDirectory: true)
        let bootLinkedURL = outDir.appendingPathComponent("boot-linked.bin")
        let importNamesURL = outDir.appendingPathComponent("import_names.txt")

        let (gameEbootSize, gameEbootMtime) = ebootFingerprint(in: resolvedGameURL)
        let (updateEbootSize, updateEbootMtime) = resolvedUpdateURL.map { ebootFingerprint(in: $0) } ?? (0, 0)
        let runtimeFingerprint = computeRuntimeFingerprint(engineRoot: tools.engineRoot, sacredfirePath: tools.arm64SacredfirePath)

        // Check if already prepared and up-to-date (runs on every new release)
        let previousState = loadPreparedState(from: preparedURL)
        let sameInputs = previousState.map { state in
            state.formatVersion == preparedFormatVersion
                && state.inputGamePath == resolvedGameURL.standardizedFileURL.path
                && state.inputUpdatePath == (resolvedUpdateURL?.standardizedFileURL.path ?? "")
                && state.effectiveGamePath == effectiveGameURL.standardizedFileURL.path
                && state.ebootSize == gameEbootSize
                && state.ebootMtime == gameEbootMtime
                && state.updateEbootSize == updateEbootSize
                && state.updateEbootMtime == updateEbootMtime
        } ?? false

        if sameInputs,
           previousState?.runtimeFingerprint == runtimeFingerprint,
           fm.fileExists(atPath: effectiveGameURL.appendingPathComponent("eboot.bin").path),
           fm.fileExists(atPath: bootLinkedURL.path),
           fm.fileExists(atPath: importNamesURL.path) {
            emitProgress(1.0, "Already built")
            return 0
        }

        // Remove marker and prepare.done targets before rebuilding so a cancelled run never appears finished
        try? fm.removeItem(at: preparedURL)
        try? fm.removeItem(at: bootLinkedURL)
        try? fm.removeItem(at: importNamesURL)

        // Merge Base + Update or flatten Image0/Sc0 into {data}/merged-game if needed
        if needsMerge {
            let reuseExistingMerge = sameInputs
                && fm.fileExists(atPath: mergedGameURL.appendingPathComponent("eboot.bin").path)
            if reuseExistingMerge {
                emitProgress(0.55, "Reusing merged v01.21 game files...")
            } else {
                emitProgress(0.08, mergeSources.count > 1 ? "Merging base game and 01.21 update..." : "Flattening PS4 PKG Tool folder layout...")
                do {
                    try mergeFoldersSync(sources: mergeSources, tempTarget: mergedTempURL, finalTarget: mergedGameURL)
                } catch {
                    try? fm.removeItem(at: mergedTempURL)
                    writeStderr("Failed to prepare game folder: \(error.localizedDescription)")
                    return 1
                }
            }
        } else if fm.fileExists(atPath: mergedGameURL.path) {
            // Player switched to a flat merged dump; remove stale merged copy
            try? fm.removeItem(at: mergedGameURL)
        }

        let pyEnv: [String: String] = [
            "PATH": LauncherDefaults.childProcessPATH,
            "PYTHONUTF8": "1",
            "PYTHONIOENCODING": "utf-8",
            "PYTHONDONTWRITEBYTECODE": "1",
            "PYTHONNOUSERSITE": "1",
        ]

        // 1. Validate game dump via scripts/game_check.py
        emitProgress(0.62, "Verifying game executable and archives...")
        let checkRes = runPythonScript(
            pythonPath: tools.pythonPath,
            engineRoot: tools.engineRoot,
            script: "scripts/game_check.py",
            arguments: [effectiveGameURL.path],
            environmentOverrides: pyEnv
        )
        if checkRes.exitCode != 0 {
            let reason = sanitizeSingleLine(checkRes.output, fallback: "Game verification failed.")
            emitWrongInput("game", reason)
            return 1
        }

        // 2. Pre-link PS4 executable & system PRX modules into {data}/out
        emitProgress(0.72, "Preparing PS4 executable image...")
        let prepRes = runPythonScript(
            pythonPath: tools.pythonPath,
            engineRoot: tools.engineRoot,
            script: "scripts/prepare.py",
            arguments: [effectiveGameURL.path, "--out", outDir.path],
            environmentOverrides: pyEnv
        )
        if prepRes.exitCode != 0 {
            writeStderr(prepRes.output.isEmpty ? "scripts/prepare.py failed." : prepRes.output)
            return prepRes.exitCode
        }

        emitProgress(0.80, "Linking PS4 libc.prx...")
        let libcRes = runPythonScript(
            pythonPath: tools.pythonPath,
            engineRoot: tools.engineRoot,
            script: "scripts/link_libc.py",
            arguments: [effectiveGameURL.path, "--out", outDir.path],
            environmentOverrides: pyEnv
        )
        if libcRes.exitCode != 0 {
            writeStderr(libcRes.output.isEmpty ? "scripts/link_libc.py failed." : libcRes.output)
            return libcRes.exitCode
        }

        emitProgress(0.88, "Linking PS4 system modules...")
        let modRes = runPythonScript(
            pythonPath: tools.pythonPath,
            engineRoot: tools.engineRoot,
            script: "scripts/link_modules.py",
            arguments: [effectiveGameURL.path, "--out", outDir.path, "--modules", "libc.prx", "libSceFios2.prx", "libSceNpToolkit2.prx"],
            environmentOverrides: pyEnv
        )
        if modRes.exitCode != 0 {
            writeStderr(modRes.output.isEmpty ? "scripts/link_modules.py failed." : modRes.output)
            return modRes.exitCode
        }

        emitProgress(0.94, "Generating PS4 symbol table...")
        var importArgs = ["--out", outDir.path]
        if let aerolib = tools.aerolibPath {
            importArgs += ["--aerolib", aerolib]
        }
        let importRes = runPythonScript(
            pythonPath: tools.pythonPath,
            engineRoot: tools.engineRoot,
            script: "tools/gen_import_names.py",
            arguments: importArgs,
            environmentOverrides: pyEnv
        )
        if importRes.exitCode != 0 {
            writeStderr(importRes.output.isEmpty ? "tools/gen_import_names.py failed." : importRes.output)
            return importRes.exitCode
        }

        // Seed default bbport.ini only if missing (never overwrite player settings)
        let gameIniURL = dataRoot.appendingPathComponent("bbport.ini")
        if !fm.fileExists(atPath: gameIniURL.path) {
            let defaultTemplate = tools.engineRoot.appendingPathComponent("bbport.default.ini")
            if fm.fileExists(atPath: defaultTemplate.path) {
                try? fm.copyItem(at: defaultTemplate, to: gameIniURL)
            }
        }

        let finalState = PreparedState(
            formatVersion: preparedFormatVersion,
            inputGamePath: resolvedGameURL.standardizedFileURL.path,
            inputUpdatePath: resolvedUpdateURL?.standardizedFileURL.path ?? "",
            effectiveGamePath: effectiveGameURL.standardizedFileURL.path,
            titleID: effectiveTitleID.isEmpty ? CTRConstants.americasTitleID : effectiveTitleID,
            appVersion: effectiveVersion.isEmpty ? CTRConstants.requiredUpdateVersion : effectiveVersion,
            ebootSize: gameEbootSize,
            ebootMtime: gameEbootMtime,
            updateEbootSize: updateEbootSize,
            updateEbootMtime: updateEbootMtime,
            runtimeFingerprint: runtimeFingerprint
        )
        if let encoded = try? JSONEncoder().encode(finalState) {
            try? encoded.write(to: preparedURL, options: .atomic)
        }

        emitProgress(1.0, "Ready to play")
        return 0
    }

    // MARK: - Direct Launch (`--play` / `--game`)

    private static func runPlay(_ parsed: ParsedArguments) -> Int32 {
        let dataRoot = resolveDataRoot(cliPath: parsed.dataPath)
        LauncherStore.ensureDataDirectories(at: dataRoot)

        guard let tools = discoverRuntimeTools() else {
            return 1
        }

        let fm = FileManager.default
        let gameIniURL = dataRoot.appendingPathComponent("bbport.ini")
        let launcherIniURL = dataRoot.appendingPathComponent("launcher.ini")
        let patchesJsonURL = dataRoot.appendingPathComponent("patches.json")
        let preparedURL = dataRoot.appendingPathComponent("prepared.json")

        if !fm.fileExists(atPath: gameIniURL.path) {
            let defaultTemplate = tools.engineRoot.appendingPathComponent("bbport.default.ini")
            if fm.fileExists(atPath: defaultTemplate.path) {
                try? fm.copyItem(at: defaultTemplate, to: gameIniURL)
            }
        }

        var gameIni = IniDocument(contentsOf: gameIniURL)
        var launcherIni = IniDocument(contentsOf: launcherIniURL)

        let selectedSacredfirePath = tools.arm64SacredfirePath

        var gameIniDirty = false
        let physicalGB = Int((Double(ProcessInfo.processInfo.physicalMemory) / Double(1024 * 1024 * 1024)).rounded())
        if gameIni.string("render_res").isEmpty && physicalGB > 0 && physicalGB <= 10 {
            gameIni.set("render_res", "720")
            gameIniDirty = true
        }
        if gameIni.string("fps_limit").isEmpty {
            gameIni.set("fps_limit", LauncherDefaults.fpsLimit)
            gameIniDirty = true
        }
        if gameIni.string("temporal").isEmpty {
            gameIni.set("temporal", LauncherDefaults.temporalUpscaler)
            gameIniDirty = true
        }
        // Graphics mode (Automatic / Performance / Best Looking): the preset's values are written
        // before they are read below; Custom (or no mode set) leaves bbport.ini as it is.
        let hardware = MacHardwareProfile.detect()
        let graphicsMode = GraphicsMode(
            rawValue: gameIni.string("graphics_mode").trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        ) ?? .custom
        let graphicsPreset = graphicsMode.effectivePreset(on: hardware)
        if let preset = graphicsPreset, GraphicsMode.applyPreset(preset, hardware: hardware, to: &gameIni) {
            gameIniDirty = true
        }
        if gameIniDirty {
            _ = gameIni.save(to: gameIniURL, headerComment: "# CTR Nitro-Fueled macOS settings (bbport.ini)")
        }

        if launcherIni.string("graphics_driver").isEmpty {
            launcherIni.set("graphics_driver", GraphicsDriverChoice.automatic.rawValue)
        }
        if launcherIni.string("present_mode").isEmpty {
            launcherIni.set("present_mode", LauncherDefaults.presentMode)
        }

        // Resolve effective game directory (using merged-game from --prepare when present)
        let rawGamePath = parsed.gamePath?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        let rawUpdatePath = parsed.updatePath?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        let resolvedInputGame = rawGamePath.isEmpty
            ? nil
            : LauncherStore.resolveGameRoot(URL(fileURLWithPath: rawGamePath, isDirectory: true))
        let resolvedInputUpdate = rawUpdatePath.isEmpty
            ? nil
            : LauncherStore.resolveGameRoot(URL(fileURLWithPath: rawUpdatePath, isDirectory: true))

        var effectiveGameURL: URL?
        if let state = loadPreparedState(from: preparedURL),
           fm.fileExists(atPath: URL(fileURLWithPath: state.effectiveGamePath).appendingPathComponent("eboot.bin").path) {
            let matchesGame = resolvedInputGame == nil
                || state.inputGamePath == resolvedInputGame?.standardizedFileURL.path
            let matchesUpdate = resolvedInputUpdate == nil
                || state.inputUpdatePath == resolvedInputUpdate?.standardizedFileURL.path
            if matchesGame && matchesUpdate {
                effectiveGameURL = URL(fileURLWithPath: state.effectiveGamePath, isDirectory: true)
            }
        }

        if effectiveGameURL == nil {
            if let resolvedInputGame {
                effectiveGameURL = resolvedInputGame
            } else {
                let saved = launcherIni.string("game_dir")
                if !saved.isEmpty {
                    effectiveGameURL = LauncherStore.resolveGameRoot(URL(fileURLWithPath: saved, isDirectory: true))
                }
            }
        }

        guard let gameURL = effectiveGameURL, fm.fileExists(atPath: gameURL.path) else {
            writeStderr("No CTR Nitro-Fueled game folder found. Pass --game=<path> or set it up in RecompLauncher.")
            return 2
        }

        let gameInfo = LauncherStore.analyzeDumpFolder(gameURL, allowPreExtracted: launcherIni.bool("pre_extracted_install", default: false))
        let isEuropean = gameInfo.titleID == CTRConstants.europeTitleID
        let savedLanguage = launcherIni.string("language")
        let validLanguages: Set<String> = isEuropean
            ? ["18", "3", "2", "4", "5", "21"]
            : ["1", "20", "2", "17"]
        let effectiveLanguage = validLanguages.contains(savedLanguage)
            ? savedLanguage
            : (isEuropean ? "18" : "1")

        let renderRes = gameIni.string("render_res", default: LauncherDefaults.renderResolution)
        let unlockedFPS = gameIni.bool("unlocked_fps", default: false)
        let effectivePresentMode = launcherIni.string("present_mode", default: LauncherDefaults.presentMode)
        let driverChoice = GraphicsDriverChoice(rawValue: launcherIni.string("graphics_driver", default: "auto")) ?? .automatic

        var env: [String: String] = [
            "PATH": LauncherDefaults.childProcessPATH,
            "BB_ARCH": "arm64",
            "BB_GAME_DIR": gameURL.path,
            "BB_DATA_DIR": dataRoot.path,
            "BB_USER_DIR": dataRoot.appendingPathComponent("user").path,
            "BB_CONFIG": gameIniURL.path,
            "BB_PATCHES_CONFIG": patchesJsonURL.path,
            "BB_DLC_DIR": dataRoot.appendingPathComponent("dlc").path,
            "BB_MODS_DIR": dataRoot.appendingPathComponent("mods").path,
            "BB_MODS_CONFIG": dataRoot.appendingPathComponent("mods.json").path,
            "BB_CONTENT_DIR": dataRoot.appendingPathComponent("content").path,
            "BB_BUILTIN_CONTENT": gameIni.bool("builtin_content", default: true) ? "1" : "0",
            "BB_NEO": renderRes != "1080" ? "1" : "0",
            "BB_LANGUAGE": effectiveLanguage,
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
            "BB_PROBE": selectedSacredfirePath,
            "PYTHONUTF8": "1",
            "PYTHONIOENCODING": "utf-8",
            "PYTHONDONTWRITEBYTECODE": "1",
            "PYTHONNOUSERSITE": "1",
        ]

        // Default to fullscreen in RecompLauncher Big Picture mode unless explicitly set in bbport.ini
        if gameIni.string("fullscreen").isEmpty,
           ProcessInfo.processInfo.environment["RECOMPLAUNCHER_MODE"]?.lowercased() == "bigpicture" {
            env["BB_FULLSCREEN"] = "1"
        }

        if let aerolib = tools.aerolibPath {
            env["BB_AEROLIB"] = aerolib
        }
        let gamepad = launcherIni.string("gamepad")
        if !gamepad.isEmpty {
            env["BB_GAMEPAD"] = gamepad
        }
        if launcherIni.bool("save_log", default: false) {
            env["BB_SAVE_LOG"] = "1"
        }
        if launcherIni.bool("pre_extracted_install", default: false) {
            env["BB_SKIP_GAME_CHECK"] = "1"
        }
        let memoryProfile = MemoryProfileChoice(
            rawValue: gameIni.string("memory_profile", default: "auto").trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        ) ?? .auto
        switch memoryProfile {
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

        let selectedKKICD = tools.arm64KosmicKrispICDPath
        let selectedMVKICD = tools.arm64MoltenVKICDPath

        switch driverChoice {
        case .automatic, .kosmicKrisp:
            if tools.supportsMetal4KosmicKrisp, let kkICD = selectedKKICD {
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

        let runPy = tools.engineRoot.appendingPathComponent("run.py").path
        let process = Process()
        process.executableURL = URL(fileURLWithPath: tools.pythonPath)
        process.arguments = ["-B", "-X", "utf8", runPy] + parsed.passthroughArgs
        process.currentDirectoryURL = tools.engineRoot
        process.environment = LauncherStore.sanitizedChildEnvironment(overrides: env)
        process.standardInput = FileHandle.nullDevice
        process.standardOutput = FileHandle.standardOutput
        process.standardError = FileHandle.standardError

        installSignalForwarders()

        do {
            try process.run()
            let pid = process.processIdentifier
            setpgid(pid, pid)
            activeChildPGID = pid
        } catch {
            writeStderr("Failed to launch CTR Nitro-Fueled runtime: \(error.localizedDescription)")
            return 1
        }

        process.waitUntilExit()
        activeChildPGID = 0
        return process.terminationStatus
    }

    // MARK: - Helpers

    private static func resolveDataRoot(cliPath: String?) -> URL {
        if let cliPath, !cliPath.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            return URL(fileURLWithPath: cliPath, isDirectory: true)
        }
        return LauncherStore.resolveDefaultDataRoot()
    }

    private static func discoverRuntimeTools() -> RuntimeTools? {
        let fm = FileManager.default
        let engineRoot = LauncherStore.discoverDefaultEngineRoot()
        let osVer = ProcessInfo.processInfo.operatingSystemVersion

        #if !arch(arm64)
        writeStderr("Crash Team Racing Nitro-Fueled for macOS requires native Apple Silicon (arm64). Rosetta 2 / x86_64 is not supported.")
        return nil
        #else
        if LauncherStore.isProcessTranslatedUnderRosetta() {
            writeStderr("Rosetta 2 translation is not supported. Launch this app natively on Apple Silicon (arm64).")
            return nil
        }

        let arm64BinaryCandidates = [
            engineRoot.appendingPathComponent("out/arm64/sacredfire"),
            engineRoot.appendingPathComponent("bin/arm64/sacredfire"),
            engineRoot.appendingPathComponent("bin/sacredfire-arm64"),
        ]
        guard let arm64SacredfirePath = arm64BinaryCandidates.first(where: {
            fm.isExecutableFile(atPath: $0.path) && LauncherStore.isArm64MachO(atPath: $0.path)
        })?.path else {
            writeStderr("Native Apple Silicon (arm64) sacredfire binary was not found inside \(engineRoot.path). Build it with './build.sh'.")
            return nil
        }

        var bundledPythonCandidates = [
            engineRoot.appendingPathComponent("python/bin/python3"),
            engineRoot.appendingPathComponent("out/python/bin/python3"),
        ]
        if let bundledRes = Bundle.main.resourceURL {
            bundledPythonCandidates.append(
                bundledRes.appendingPathComponent("CTR-NitroFueled-PC/python/bin/python3")
            )
        }
        var pythonPath = bundledPythonCandidates.first(where: { fm.isExecutableFile(atPath: $0.path) })?.standardizedFileURL.path
        if pythonPath == nil {
            let cltInstalled = LauncherStore.runCommandSync(executable: "/usr/bin/xcode-select", arguments: ["-p"]).exitCode == 0
            var dirs = ["/opt/homebrew/bin", "/Applications/Xcode.app/Contents/Developer/usr/bin"]
            if cltInstalled {
                dirs.append("/usr/bin")
            }
            pythonPath = LauncherStore.findExecutable(named: "python3", extraDirs: dirs)
        }
        guard let resolvedPythonPath = pythonPath else {
            writeStderr("Python 3 runtime was not found.")
            return nil
        }

        let arm64KKCandidates = [
            engineRoot.appendingPathComponent("out/arm64/icd/kosmickrisp_mesa_icd.aarch64.json").path,
            engineRoot.appendingPathComponent("out/arm64/icd/kosmickrisp_mesa_icd.json").path,
            engineRoot.appendingPathComponent("bin/kosmickrisp_mesa_icd.aarch64.json").path,
            "/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json",
            "/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.json",
            "/opt/homebrew/etc/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json",
        ]
        let arm64KosmicKrispICDPath = arm64KKCandidates.first(where: { fm.fileExists(atPath: $0) })

        let arm64MVKCandidates = [
            engineRoot.appendingPathComponent("out/arm64/icd/MoltenVK_icd.json").path,
            "/opt/homebrew/share/vulkan/icd.d/MoltenVK_icd.json",
            "/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json",
        ]
        let arm64MoltenVKICDPath = arm64MVKCandidates.first(where: { fm.fileExists(atPath: $0) })

        let aerolibCandidates = [
            engineRoot.appendingPathComponent("out/arm64/aerolib.inl"),
            engineRoot.appendingPathComponent("out/aerolib.inl"),
        ]
        let aerolibPath = aerolibCandidates.first(where: { fm.fileExists(atPath: $0.path) })?.path

        return RuntimeTools(
            engineRoot: engineRoot,
            pythonPath: resolvedPythonPath,
            arm64SacredfirePath: arm64SacredfirePath,
            arm64KosmicKrispICDPath: arm64KosmicKrispICDPath,
            arm64MoltenVKICDPath: arm64MoltenVKICDPath,
            aerolibPath: aerolibPath,
            supportsMetal4KosmicKrisp: osVer.majorVersion >= 26
        )
        #endif
    }

    private static func mergeFoldersSync(sources: [URL], tempTarget: URL, finalTarget: URL) throws {
        let fm = FileManager.default
        if fm.fileExists(atPath: tempTarget.path) {
            try fm.removeItem(at: tempTarget)
        }
        try fm.createDirectory(at: tempTarget, withIntermediateDirectories: true)

        // Deduplicate overlapping base/update entries so replaced files aren't linked or copied twice.
        let allEntries = LauncherStore.deduplicatedLayoutEntries(for: sources)

        var createdDirs: Set<String> = [tempTarget.path]
        let total = max(1, allEntries.count)
        for (index, item) in allEntries.enumerated() {
            let dest = tempTarget.appendingPathComponent(item.relativePath)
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
            }

            if index % 40 == 0 || index + 1 == total {
                let fraction = 0.10 + (Double(index + 1) / Double(total)) * 0.48
                emitProgress(fraction, "Preparing game files (\(index + 1)/\(total))...")
            }
        }

        if fm.fileExists(atPath: finalTarget.path) {
            try fm.removeItem(at: finalTarget)
        }
        try fm.moveItem(at: tempTarget, to: finalTarget)
    }

    private static func runPythonScript(
        pythonPath: String,
        engineRoot: URL,
        script: String,
        arguments: [String],
        environmentOverrides: [String: String]
    ) -> (exitCode: Int32, output: String) {
        let scriptURL = engineRoot.appendingPathComponent(script)
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: pythonPath)
        proc.arguments = ["-B", "-X", "utf8", scriptURL.path] + arguments
        proc.currentDirectoryURL = engineRoot
        proc.environment = LauncherStore.sanitizedChildEnvironment(overrides: environmentOverrides)
        let pipe = Pipe()
        proc.standardOutput = pipe
        proc.standardError = pipe
        proc.standardInput = FileHandle.nullDevice
        do {
            try proc.run()
            let pid = proc.processIdentifier
            setpgid(pid, pid)
            activeChildPGID = pid
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            proc.waitUntilExit()
            activeChildPGID = 0
            return (proc.terminationStatus, String(decoding: data, as: UTF8.self))
        } catch {
            activeChildPGID = 0
            return (1, error.localizedDescription)
        }
    }

    private static func ebootFingerprint(in dir: URL) -> (UInt64, Int64) {
        let fm = FileManager.default
        let candidates = [
            dir.appendingPathComponent("eboot.bin"),
            dir.appendingPathComponent("Image0/eboot.bin"),
        ]
        for candidate in candidates {
            if let attrs = try? fm.attributesOfItem(atPath: candidate.path),
               let size = attrs[.size] as? NSNumber,
               let mdate = attrs[.modificationDate] as? Date {
                return (size.uint64Value, Int64(mdate.timeIntervalSince1970))
            }
        }
        return (0, 0)
    }

    private static func computeRuntimeFingerprint(engineRoot: URL, sacredfirePath: String) -> String {
        let stampURL = engineRoot.appendingPathComponent(".bundle-stamp")
        if let stamp = try? String(contentsOf: stampURL, encoding: .utf8).trimmingCharacters(in: .whitespacesAndNewlines),
           !stamp.isEmpty {
            return "bundle:\(stamp)"
        }
        let fm = FileManager.default
        let paths = [
            sacredfirePath,
            engineRoot.appendingPathComponent("scripts/prepare.py").path,
            engineRoot.appendingPathComponent("scripts/link_libc.py").path,
            engineRoot.appendingPathComponent("scripts/link_modules.py").path,
        ]
        let parts: [String] = paths.map { p in
            if let attrs = try? fm.attributesOfItem(atPath: p),
               let size = attrs[.size] as? NSNumber,
               let mdate = attrs[.modificationDate] as? Date {
                return "\(size.uint64Value):\(Int64(mdate.timeIntervalSince1970))"
            }
            return "missing"
        }
        return "dev:" + parts.joined(separator: "|")
    }

    private static func loadPreparedState(from url: URL) -> PreparedState? {
        guard let data = try? Data(contentsOf: url) else { return nil }
        return try? JSONDecoder().decode(PreparedState.self, from: data)
    }

    private static func installSignalForwarders() {
        let handler: @convention(c) (Int32) -> Void = { sig in
            let pgid = RecompLauncherCLI.activeChildPGID
            if pgid > 0 {
                kill(-pgid, SIGTERM)
            }
            _exit(128 + sig)
        }
        signal(SIGTERM, handler)
        signal(SIGINT, handler)
    }

    private static func emitProgress(_ fraction: Double, _ message: String) {
        let clamped = min(1.0, max(0.0, fraction))
        let formatted = clamped >= 1.0 ? "1" : String(format: "%.2f", clamped)
        writeStdout("progress \(formatted) \(message)\n")
    }

    private static func emitWrongInput(_ inputID: String, _ reason: String) {
        writeStdout("wrong-input \(inputID) \(sanitizeSingleLine(reason, fallback: "Invalid file or folder."))\n")
    }

    private static func sanitizeSingleLine(_ text: String, fallback: String) -> String {
        let cleaned = text
            .replacingOccurrences(of: "\r\n", with: " ")
            .replacingOccurrences(of: "\n", with: " ")
            .trimmingCharacters(in: .whitespacesAndNewlines)
        return cleaned.isEmpty ? fallback : cleaned
    }

    private static func writeStdout(_ text: String) {
        if let data = text.data(using: .utf8) {
            FileHandle.standardOutput.write(data)
        }
        fflush(stdout)
    }

    private static func writeStderr(_ text: String) {
        let line = text.hasSuffix("\n") ? text : text + "\n"
        if let data = line.data(using: .utf8) {
            FileHandle.standardError.write(data)
        }
        fflush(stderr)
    }
}
