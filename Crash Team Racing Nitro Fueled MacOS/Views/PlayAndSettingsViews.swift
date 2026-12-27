import SwiftUI

// MARK: - Play Tab

struct PlaySectionView: View {
    @Bindable var store: LauncherStore
    @Namespace private var heroNamespace
    @State private var showMergeDrawer: Bool = false

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 20) {
                heroCard

                readinessGrid

                gameFolderSection

                quickLaunchOptionsSection
            }
            .padding(24)
        }
    }

    private var heroCard: some View {
        VStack(alignment: .leading, spacing: 16) {
            HStack(alignment: .top, spacing: 16) {
                Image(systemName: "flag.checkered.2.crossed")
                    .font(.system(size: 38, weight: .bold))
                    .foregroundStyle(.orange.gradient)
                    .frame(width: 64, height: 64)
                    .background(.orange.opacity(0.15), in: .rect(cornerRadius: 16))

                VStack(alignment: .leading, spacing: 6) {
                    HStack(spacing: 8) {
                        Text("CTR Nitro-Fueled")
                            .font(.title.bold())
                        Text("macOS Apple Silicon")
                            .font(.caption.weight(.semibold))
                            .padding(.horizontal, 8)
                            .padding(.vertical, 3)
                            .background(.orange.opacity(0.2), in: Capsule())
                            .foregroundStyle(.orange)
                        if store.isOnlineEnabled {
                            Button {
                                store.selectedSection = .online
                            } label: {
                                let labelText: String = {
                                    if store.isSignedInToOnlineAccount {
                                        return "OCTR • \(store.effectiveOnlineNickname)"
                                    } else if store.onlineNicknameValidation.isValid {
                                        return "RyuNET • \(store.effectiveOnlineNickname)"
                                    } else {
                                        return "Sign in to OCTR"
                                    }
                                }()
                                let pillColor: Color = store.isSignedInToOnlineAccount
                                    ? .green
                                    : (store.onlineNicknameValidation.isValid ? .teal : .orange)
                                Label(labelText, systemImage: store.isSignedInToOnlineAccount ? "person.crop.circle.badge.checkmark" : "globe")
                                    .font(.caption.weight(.semibold))
                                    .padding(.horizontal, 8)
                                    .padding(.vertical, 3)
                                    .background(pillColor.opacity(0.2), in: Capsule())
                                    .foregroundStyle(pillColor)
                            }
                            .buttonStyle(.plain)
                            .help("Open Online (RyuNET) account & server settings")
                        }
                    }

                    Text("Native Apple Silicon arm64 JIT Runtime • Mesa KosmicKrisp Vulkan 1.4 on Metal 4")
                        .font(.subheadline)
                        .foregroundStyle(.secondary)

                    Text(store.gameCheckMessage.isEmpty ? store.gameInfo.statusSummary : store.gameCheckMessage)
                        .font(.callout)
                        .foregroundStyle(store.gameInfo.kind == .complete ? .primary : .secondary)
                        .padding(.top, 2)
                }

                Spacer()
            }

            Divider()

            GlassEffectContainer(spacing: 14) {
                HStack(spacing: 12) {
                    if store.isGameRunning {
                        Button {
                            store.stopRunningProcess()
                        } label: {
                            Label("Stop Game", systemImage: "stop.fill")
                                .font(.headline)
                                .padding(.horizontal, 12)
                                .padding(.vertical, 4)
                        }
                        .buttonStyle(.glassProminent)
                        .tint(.red)
                        .glassEffectID("primaryAction", in: heroNamespace)
                    } else {
                        Button {
                            store.launchGame()
                        } label: {
                            Label("Play CTR Nitro-Fueled", systemImage: "play.fill")
                                .font(.headline)
                                .padding(.horizontal, 14)
                                .padding(.vertical, 4)
                        }
                        .buttonStyle(.glassProminent)
                        .tint(.orange)
                        .disabled(!store.canLaunchGame)
                        .glassEffectID("primaryAction", in: heroNamespace)
                    }

                    if store.envStatus.arm64SacredfireBinaryPath == nil {
                        Button {
                            store.selectedSection = .engine
                        } label: {
                            Label("Build Runtime", systemImage: "hammer.fill")
                        }
                        .buttonStyle(.glass)
                    }

                    Button {
                        store.selectedSection = .logs
                    } label: {
                        Label("Console", systemImage: "terminal")
                    }
                    .buttonStyle(.glass)

                    Spacer()

                    HStack(spacing: 6) {
                        if store.isGameRunning {
                            ProgressView()
                                .controlSize(.small)
                        }
                        Text(store.lastStatusLine)
                            .font(.caption.monospaced())
                            .foregroundStyle(.secondary)
                            .lineLimit(1)
                            .truncationMode(.tail)
                    }
                        .lineLimit(1)
                        .truncationMode(.middle)
                }
            }
        }
        .padding(20)
        .background(.regularMaterial, in: .rect(cornerRadius: 18))
    }

    private var readinessGrid: some View {
        let activeKKICD = store.envStatus.arm64KosmicKrispICDPath
        return LazyVGrid(columns: [GridItem(.adaptive(minimum: 210), spacing: 12)], spacing: 12) {
            StatusBadgeCard(
                title: "Apple Silicon Native",
                detail: !store.envStatus.isSupportedNativeHost
                    ? "Requires Native Apple Silicon (No Rosetta 2)"
                    : (store.envStatus.arm64SacredfireBinaryPath != nil
                        ? "arm64 MAP_JIT (Zero Rosetta 2)"
                        : "Native arm64 not built yet"),
                icon: "cpu.fill",
                isReady: store.envStatus.isSupportedNativeHost && store.envStatus.arm64SacredfireBinaryPath != nil
            )

            StatusBadgeCard(
                title: "Vulkan on Metal",
                detail: store.envStatus.isBundledKosmicKrisp
                    ? "KosmicKrisp arm64 Built-In"
                    : (activeKKICD != nil
                        ? "KosmicKrisp arm64 Ready"
                        : (store.envStatus.moltenVKICDPath != nil ? "MoltenVK arm64 Fallback" : "ICD Not Installed Yet")),
                icon: "sparkles.tv",
                isReady: activeKKICD != nil || store.envStatus.moltenVKICDPath != nil
            )

            StatusBadgeCard(
                title: "SacredFire Runtime",
                detail: store.envStatus.isFullySelfContained
                    ? "All arm64 Dependencies Built-In"
                    : (store.envStatus.arm64SacredfireBinaryPath != nil
                        ? "Native arm64 (sacredfire)"
                        : "Needs arm64 Compile"),
                icon: "gearshape.2.fill",
                isReady: store.envStatus.arm64SacredfireBinaryPath != nil && store.envStatus.pythonPath != nil
            )

            StatusBadgeCard(
                title: "CTR v01.21 Dump",
                detail: store.gameInfo.kind == .complete
                    ? "\(store.activeTitleID) (\(store.gameInfo.formattedSize))"
                    : (store.gameDirPath.isEmpty ? "Select Game Folder" : store.gameInfo.statusSummary),
                icon: "opticaldisc.fill",
                isReady: store.gameInfo.kind == .complete && !store.gameInfo.isSplitPkgLayout && store.gameCheckPassed
            )
        }
    }

    private var gameFolderSection: some View {
        GroupBox {
            VStack(alignment: .leading, spacing: 14) {
                HStack(alignment: .top, spacing: 12) {
                    VStack(alignment: .leading, spacing: 6) {
                        HStack(spacing: 8) {
                            Text("Merged Game Folder (CTR v01.21)")
                                .font(.headline)
                            if !store.gameDirPath.isEmpty {
                                let isValid = store.gameInfo.kind == .complete && !store.gameInfo.isSplitPkgLayout && store.gameCheckPassed
                                Label(
                                    isValid ? (store.isPreExtractedInstall ? "Pre-Extracted Ready" : "Ready") : (store.gameInfo.kind == .base || store.gameInfo.kind == .update ? "Merge Required" : "Invalid Folder"),
                                    systemImage: isValid ? "checkmark.circle.fill" : "xmark.octagon.fill"
                                )
                                .font(.caption.weight(.semibold))
                                .padding(.horizontal, 8)
                                .padding(.vertical, 2)
                                .background((isValid ? Color.green : Color.red).opacity(0.18), in: Capsule())
                                .foregroundStyle(isValid ? .green : .red)
                            }
                        }

                        Text(store.gameDirPath.isEmpty ? "Choose your decrypted CUSA13795 or CUSA14876 1.21 dump, or a pre-extracted game folder from another device." : store.gameDirPath)
                            .font(.caption.monospaced())
                            .foregroundStyle(.secondary)
                            .textSelection(.enabled)

                        if !store.gameDirPath.isEmpty {
                            let isValid = store.gameInfo.kind == .complete && !store.gameInfo.isSplitPkgLayout && store.gameCheckPassed
                            HStack(spacing: 6) {
                                Image(systemName: isValid ? "checkmark.seal.fill" : "exclamationmark.triangle.fill")
                                Text(store.gameCheckMessage.isEmpty ? store.gameInfo.statusSummary : store.gameCheckMessage)
                            }
                            .font(.caption.weight(.medium))
                            .foregroundStyle(isValid ? .green : .red)
                            .textSelection(.enabled)
                        }

                        Toggle(
                            "Pre-extracted installation from another device (relax strict param.sfo / image hash check)",
                            isOn: Binding(
                                get: { store.isPreExtractedInstall },
                                set: { newValue in
                                    store.isPreExtractedInstall = newValue
                                    store.saveLauncherIni()
                                    Task { await store.inspectGameFolders() }
                                }
                            )
                        )
                        .font(.caption)
                        .padding(.top, 2)
                    }
                    Spacer()
                    Menu {
                        Button {
                            store.isPreExtractedInstall = false
                            store.saveLauncherIni()
                            store.selectGameFolder(slot: .merged)
                        } label: {
                            Label("Select Merged v01.21 Dump Folder…", systemImage: "opticaldisc.fill")
                        }

                        Button {
                            store.selectPreExtractedGameFolder()
                        } label: {
                            Label("Select Pre-Extracted Folder (From Another Device)…", systemImage: "externaldrive.fill.badge.checkmark")
                        }

                        Divider()

                        Button {
                            showMergeDrawer = true
                            store.selectGameFolder(slot: .base)
                        } label: {
                            Label("Select Base Game + Update 01.21 to Merge…", systemImage: "square.stack.3d.up.fill")
                        }
                    } label: {
                        Label("Choose Folder…", systemImage: "folder.badge.plus")
                    } primaryAction: {
                        if store.isPreExtractedInstall {
                            store.selectPreExtractedGameFolder()
                        } else {
                            store.selectGameFolder(slot: .merged)
                        }
                    }
                    .frame(width: 155)

                    if !store.gameDirPath.isEmpty {
                        Button {
                            store.revealInFinder(URL(fileURLWithPath: store.gameDirPath))
                        } label: {
                            Image(systemName: "folder")
                        }
                        .help("Reveal in Finder")
                    }
                }

                Divider()

                DisclosureGroup(
                    isExpanded: Binding(
                        get: { showMergeDrawer || store.baseInfo.kind == .base || store.updateInfo.kind == .update || store.isMerging },
                        set: { showMergeDrawer = $0 }
                    )
                ) {
                    VStack(alignment: .leading, spacing: 12) {
                        Text("Have separate Base Game (1.00) and Update (01.21) folders? Select both below to merge them instantaneously using APFS hard links without duplicating disk space.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .padding(.top, 4)

                        folderPickerRow(
                            label: "Base Game (gd)",
                            path: store.baseDirPath,
                            info: store.baseInfo,
                            expectedKind: .base
                        ) {
                            store.selectGameFolder(slot: .base)
                        }

                        folderPickerRow(
                            label: "Update 01.21 (gp)",
                            path: store.updateDirPath,
                            info: store.updateInfo,
                            expectedKind: .update
                        ) {
                            store.selectGameFolder(slot: .update)
                        }

                        if store.isMerging {
                            ProgressView(
                                value: Double(store.mergeCompletedFiles),
                                total: Double(max(1, store.mergeTotalFiles))
                            ) {
                                Text("Merging files (\(store.mergeCompletedFiles) / \(store.mergeTotalFiles))…")
                                    .font(.caption)
                            }
                        } else {
                            HStack {
                                Button("Merge Base + Update 01.21") {
                                    store.mergeBaseAndUpdate()
                                }
                                .buttonStyle(.borderedProminent)
                                .disabled(!store.canMergeBaseAndUpdate)

                                if store.baseInfo.kind == .base && store.updateInfo.kind == .update && store.baseInfo.titleID != store.updateInfo.titleID {
                                    Text("Title ID mismatch (\(store.baseInfo.titleID) vs \(store.updateInfo.titleID))")
                                        .font(.caption)
                                        .foregroundStyle(.red)
                                }
                            }
                        }
                    }
                    .padding(.top, 6)
                } label: {
                    Label("Merge Base Game + Update 01.21 Utility", systemImage: "square.stack.3d.up.fill")
                        .font(.subheadline.weight(.medium))
                }
            }
            .padding(8)
        } label: {
            Label("Game Files", systemImage: "externaldrive.fill")
        }
    }

    private func folderPickerRow(label: String, path: String, info: GameFolderInfo, expectedKind: DumpKind, action: @escaping () -> Void) -> some View {
        let isExpected = (info.kind == expectedKind) || (expectedKind == .base && info.kind == .complete)
        return HStack(alignment: .top, spacing: 10) {
            VStack(alignment: .leading, spacing: 4) {
                HStack(spacing: 8) {
                    Text(label)
                        .font(.subheadline.weight(.medium))
                    if !path.isEmpty {
                        Label(
                            isExpected ? "Valid" : "Invalid",
                            systemImage: isExpected ? "checkmark.circle.fill" : "exclamationmark.triangle.fill"
                        )
                        .font(.caption2.weight(.semibold))
                        .padding(.horizontal, 6)
                        .padding(.vertical, 1.5)
                        .background((isExpected ? Color.green : Color.red).opacity(0.18), in: Capsule())
                        .foregroundStyle(isExpected ? .green : .red)
                    }
                }
                if !path.isEmpty {
                    Text(path)
                        .font(.caption.monospaced())
                        .foregroundStyle(.secondary)
                        .lineLimit(1)
                        .truncationMode(.middle)
                        .textSelection(.enabled)
                }
                Text(info.statusSummary)
                    .font(.caption)
                    .foregroundStyle(path.isEmpty ? Color.secondary : (isExpected ? Color.green : Color.red))
            }
            Spacer()
            Button("Select…", action: action)
                .controlSize(.small)
        }
    }

    private var quickLaunchOptionsSection: some View {
        GroupBox {
            VStack(alignment: .leading, spacing: 12) {
                HStack(spacing: 18) {
                    Toggle("60 FPS Unlock Patch", isOn: Binding(
                        get: { store.gameIni.bool("patch_60fps", default: false) },
                        set: { newValue in
                            store.gameIni.setBool("patch_60fps", newValue)
                            if !newValue && store.isUnlockedFrameRateEnabled {
                                store.gameIni.setBool("unlocked_fps", false)
                            }
                            store.saveGameIni()
                            store.reloadPatches()
                        }
                    ))

                    Toggle("Unlocked Frame Rate", isOn: Binding(
                        get: { store.isUnlockedFrameRateEnabled },
                        set: { store.setUnlockedFrameRateMode($0) }
                    ))
                    .help("Removes the FPS cap and enables the 60 FPS unlock patch with 480 Hz virtual vblank. Uses tear-free display-synced presentation (up to 120 Hz+ on ProMotion) by default.")

                    Toggle("Fullscreen", isOn: Binding(
                        get: { store.gameIni.bool("fullscreen", default: false) },
                        set: { newValue in
                            store.gameIni.setBool("fullscreen", newValue)
                            store.saveGameIni()
                        }
                    ))

                    Toggle("FPS Counter", isOn: Binding(
                        get: { store.gameIni.bool("show_fps", default: false) },
                        set: { newValue in
                            store.gameIni.setBool("show_fps", newValue)
                            store.saveGameIni()
                        }
                    ))
                    .help("Displays live FPS, frame time (ms), upscaler, and Frame Generation status in the top-right corner.")

                    Spacer()

                    Button {
                        store.precompileShadersNow()
                    } label: {
                        if store.isPrecompilingShaders {
                            Label("Precompiling...", systemImage: "hourglass")
                        } else {
                            Label("Precompile Shaders", systemImage: "flame")
                        }
                    }
                    .controlSize(.small)
                    .disabled(!store.canPrecompileShaders)
                    .help("Precompiles all cached SPIR-V shaders into Metal/Vulkan binaries (vk_pipeline_cache.bin) before launching.")

                    Button("Clear Shader Cache") {
                        store.clearShaderCacheNow()
                    }
                    .controlSize(.small)
                    .disabled(store.isGameRunning || store.isPrecompilingShaders)
                }

                Divider()

                HStack(spacing: 20) {
                    Picker("Upscaling", selection: Binding(
                        get: { store.gameIni.string("temporal", default: "metalfx") },
                        set: {
                            store.markGraphicsCustom()
                            store.gameIni.set("temporal", $0)
                            store.saveGameIni()
                        }
                    )) {
                        Text("MetalFX Temporal").tag("metalfx")
                        Text("MetalFX Spatial").tag("metalfx_spatial")
                        Text("AMD FSR 3.1").tag("fsr3")
                        Text("AMD FSR 1.0").tag("fsr1")
                        Text("Off").tag("off")
                    }
                    .frame(maxWidth: 250)

                    Picker("Frame Gen", selection: Binding(
                        get: { store.gameIni.string("framegen", default: "off") },
                        set: {
                            store.gameIni.set("framegen", $0)
                            store.saveGameIni()
                        }
                    )) {
                        Text("Off").tag("off")
                        Text("Apple MetalFX (2×)").tag("metalfx")
                        Text("AMD FSR 3.1 (2×)").tag("fsr3")
                    }
                    .frame(maxWidth: 250)

                    Spacer()
                }

                Text("Tip: Press Shift + W, F1, or L3 + R3 in-game to open the live SacredFire overlay and toggle FPS counter, MetalFX upscaling, or Frame Generation at runtime.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            .padding(8)
        } label: {
            Label("Quick Settings", systemImage: "bolt.fill")
        }
    }
}

private struct StatusBadgeCard: View {
    let title: String
    let detail: String
    let icon: String
    let isReady: Bool

    var body: some View {
        HStack(spacing: 12) {
            Image(systemName: isReady ? "checkmark.circle.fill" : "exclamationmark.triangle.fill")
                .font(.title3)
                .foregroundStyle(isReady ? .green : .orange)

            VStack(alignment: .leading, spacing: 2) {
                Label(title, systemImage: icon)
                    .font(.caption.weight(.semibold))
                    .foregroundStyle(.secondary)
                Text(detail)
                    .font(.callout.weight(.medium))
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
            Spacer(minLength: 0)
        }
        .padding(12)
        .background(.quaternary.opacity(0.5), in: .rect(cornerRadius: 12))
    }
}

// MARK: - Display & Graphics Tab

struct GraphicsSectionView: View {
    @Bindable var store: LauncherStore

    private let renderResChoices: [SettingChoice] = DisplayResolutionCatalog.renderChoices

    private let outputResChoices: [SettingChoice] = DisplayResolutionCatalog.outputChoices

    private let aspectChoices: [SettingChoice] = DisplayResolutionCatalog.aspectChoices

    private let upscalerChoices: [SettingChoice] = [
        .init(label: "Apple MetalFX Temporal (Native Apple Silicon — Recommended)", value: "metalfx"),
        .init(label: "Apple MetalFX Spatial (Zero-Ghosting Spatial)", value: "metalfx_spatial"),
        .init(label: "AMD FSR 3.1 (Temporal AA + Upscaling)", value: "fsr3"),
        .init(label: "AMD FSR 1.0 (Spatial EASU + RCAS)", value: "fsr1"),
        .init(label: "Off (Native Stretch)", value: "off"),
    ]

    private let frameGenChoices: [SettingChoice] = [
        .init(label: "Off", value: "off"),
        .init(label: "Apple MetalFX Frame Generation (Native 2× — macOS 26+)", value: "metalfx"),
        .init(label: "AMD FSR 3.1 Frame Generation (2× Output Rate)", value: "fsr3"),
    ]

    private let frameGenMotionChoices: [SettingChoice] = [
        .init(label: "Optical Flow (Recommended)", value: "flow"),
        .init(label: "Game Motion + Optical Flow", value: "game"),
    ]

    private let presentModes: [SettingChoice] = [
        .init(label: "FIFO (Tear-Free VSync / 120 Hz ProMotion — Recommended)", value: "Fifo"),
        .init(label: "Mailbox (Falls back to tear-free FIFO on macOS)", value: "Mailbox"),
        .init(label: "FIFO Relaxed", value: "FifoRelaxed"),
        .init(label: "Immediate (Unsynced — May Tear / Flicker on macOS)", value: "Immediate"),
    ]

    private let fpsLimits: [SettingChoice] = [
        .init(label: "30 FPS (Console Default)", value: "30"),
        .init(label: "60 FPS (Recommended with 60 FPS Patch)", value: "60"),
        .init(label: "90 FPS", value: "90"),
        .init(label: "120 FPS (ProMotion Display)", value: "120"),
        .init(label: "144 FPS", value: "144"),
        .init(label: "240 FPS", value: "240"),
        .init(label: "Uncapped (0)", value: "0"),
    ]

    var body: some View {
        Form {
            Section("Graphics Mode") {
                let hardware = store.hardwareProfile
                let recommended = hardware.recommendedMode
                VStack(alignment: .leading, spacing: 4) {
                    HStack(spacing: 8) {
                        Text("Detected: \(hardware.summary)")
                            .font(.callout.weight(.semibold))
                        Text("Recommended: \(recommended.title)")
                            .font(.caption2.weight(.semibold))
                            .padding(.horizontal, 7)
                            .padding(.vertical, 2)
                            .background(Color.accentColor.opacity(0.16), in: Capsule())
                            .foregroundStyle(Color.accentColor)
                    }
                    if let active = store.effectiveGraphicsPreset, store.graphicsMode == .auto {
                        Text("Automatic is using \(active.title) on this Mac.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                Picker("Mode", selection: Binding(
                    get: { store.graphicsMode },
                    set: { store.setGraphicsMode($0) }
                )) {
                    ForEach(GraphicsMode.allCases) { mode in
                        Text(mode.title).tag(mode)
                    }
                }

                Text(store.graphicsMode.detail)
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Section("Apple Silicon Vulkan Backend") {
                Picker("Graphics Driver", selection: Binding(
                    get: { store.launcherIni.string("graphics_driver", default: "auto") },
                    set: {
                        store.launcherIni.set("graphics_driver", $0)
                        store.saveLauncherIni()
                    }
                )) {
                    ForEach(GraphicsDriverChoice.allCases) { driver in
                        Text(driver.title).tag(driver.rawValue)
                    }
                }

                Text("Mesa KosmicKrisp translates Vulkan 1.4 directly onto Metal 4 on macOS 26+, providing native geometry-shader execution for CTR's character fur without CPU fallbacks.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Section("Unified Memory & 8 GB Mac Optimization") {
                HStack(alignment: .center, spacing: 10) {
                    VStack(alignment: .leading, spacing: 2) {
                        HStack(spacing: 8) {
                            Text(store.envStatus.physicalMemoryGB > 0
                                 ? "Detected Unified Memory: \(store.envStatus.physicalMemoryGB) GB"
                                 : "Unified Memory Profile")
                                .font(.callout.weight(.semibold))
                            Text(store.isEffectiveLowMemoryMode ? "Low-Memory Mode Active" : "Standard Mode")
                                .font(.caption2.weight(.semibold))
                                .padding(.horizontal, 7)
                                .padding(.vertical, 2)
                                .background((store.isEffectiveLowMemoryMode ? Color.teal : Color.secondary).opacity(0.16), in: Capsule())
                                .foregroundStyle(store.isEffectiveLowMemoryMode ? .teal : .secondary)
                        }
                        Text(store.isEffectiveLowMemoryMode
                             ? "Trims ARM64 JIT cache (128 MiB), GPU arenas (32 MiB), staging pool (64 MiB), stream buffer (48 MiB), and texture GC budget (896 MiB), with APFS physical page hole-punching."
                             : "Uses full Apple Silicon JIT & GPU pool budgets with APFS physical page reclamation enabled.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    Spacer()
                    Button {
                        store.applyM1Air8GBPreset()
                    } label: {
                        Label("Apply M1 Air (8 GB) Preset", systemImage: "memorychip")
                    }
                    .controlSize(.small)
                }

                Picker("Memory Profile", selection: Binding(
                    get: { store.memoryProfileChoice },
                    set: { store.setMemoryProfile($0) }
                )) {
                    ForEach(MemoryProfileChoice.allCases) { choice in
                        Text(choice.title).tag(choice)
                    }
                }
            }

            Section("Resolution & Display") {
                Picker("Internal Scene Resolution", selection: Binding(
                    get: { store.gameIni.string("render_res", default: "1080") },
                    set: {
                        store.markGraphicsCustom()
                        store.gameIni.set("render_res", $0)
                        store.saveGameIni()
                    }
                )) {
                    ForEach(renderResChoices) { item in
                        Text(item.label).tag(item.value)
                    }
                }

                Picker("Output Resolution", selection: Binding(
                    get: { store.activeOutputResolution },
                    set: { store.setOutputResolution($0) }
                )) {
                    ForEach(outputResChoices) { item in
                        Text(item.label).tag(item.value)
                    }
                }

                Picker("Aspect Ratio", selection: Binding(
                    get: { store.activeAspectRatio },
                    set: { store.setAspectRatio($0) }
                )) {
                    ForEach(aspectChoices) { item in
                        Text(item.label).tag(item.value)
                    }
                }

                Toggle("Start in Fullscreen", isOn: Binding(
                    get: { store.gameIni.bool("fullscreen", default: false) },
                    set: {
                        store.gameIni.setBool("fullscreen", $0)
                        store.saveGameIni()
                    }
                ))
            }

            Section("Upscaling & Frame Pacing") {
                let activeUpscaler = store.gameIni.string("temporal", default: "metalfx")
                Picker("Upscaler / Anti-Aliasing", selection: Binding(
                    get: { activeUpscaler },
                    set: {
                        store.markGraphicsCustom()
                        store.gameIni.set("temporal", $0)
                        store.saveGameIni()
                    }
                )) {
                    ForEach(upscalerChoices) { item in
                        Text(item.label).tag(item.value)
                    }
                }

                if activeUpscaler == "metalfx" || activeUpscaler == "metalfx_spatial" {
                    Text(activeUpscaler == "metalfx"
                        ? "Apple MetalFX Temporal reconstructs crisp high-resolution detail on Apple Silicon using CTR's depth buffer, motion vectors, and sub-pixel jitter via zero-copy Metal heap sharing."
                        : "Apple MetalFX Spatial performs fast single-frame spatial upscaling on Apple Silicon with zero temporal ghosting — works across both races and menus.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                if activeUpscaler == "fsr3" || activeUpscaler == "fsr4" {
                    HStack {
                        Text("FSR Sharpness")
                        Spacer()
                        Slider(
                            value: Binding(
                                get: { store.gameIni.double("fsr3_sharpness", default: 0.3) },
                                set: {
                                    store.gameIni.set("fsr3_sharpness", String(format: "%.2f", $0))
                                    store.saveGameIni()
                                }
                            ),
                            in: 0.0...1.0,
                            step: 0.05
                        )
                        .frame(width: 200)
                        Text(String(format: "%.2f", store.gameIni.double("fsr3_sharpness", default: 0.3)))
                            .font(.caption.monospacedDigit())
                            .frame(width: 36, alignment: .trailing)
                    }
                }

                let activeFrameGen = store.gameIni.string("framegen", default: "off")
                Picker("Frame Generation", selection: Binding(
                    get: { activeFrameGen },
                    set: {
                        store.gameIni.set("framegen", $0)
                        store.saveGameIni()
                    }
                )) {
                    ForEach(frameGenChoices) { item in
                        Text(item.label).tag(item.value)
                    }
                }

                if activeFrameGen == "metalfx" {
                    Text("Native Apple MetalFX Frame Interpolation (MTLFXFrameInterpolator on macOS 26+) generates an intermediate frame on Apple Silicon GPUs for up to 2× output smoothness on 120 Hz+ ProMotion displays, with HUD decompositing.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                } else if activeFrameGen == "fsr3" {
                    Text("AMD FSR 3.1 Frame Generation inserts an interpolated frame between each pair of game frames (2× display rate).")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                if activeFrameGen != "off" {
                    Picker("Frame Generation Motion", selection: Binding(
                        get: { store.gameIni.string("framegen_motion", default: "flow") },
                        set: {
                            store.gameIni.set("framegen_motion", $0)
                            store.saveGameIni()
                        }
                    )) {
                        ForEach(frameGenMotionChoices) { item in
                            Text(item.label).tag(item.value)
                        }
                    }
                }

                Toggle(isOn: Binding(
                    get: { store.gameIni.bool("show_fps", default: false) },
                    set: {
                        store.gameIni.setBool("show_fps", $0)
                        store.saveGameIni()
                    }
                )) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Show In-Game FPS Counter")
                        Text("Displays live FPS, frame time (ms), active upscaler, and Frame Generation status in the top-right corner.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                Toggle(isOn: Binding(
                    get: { store.isUnlockedFrameRateEnabled },
                    set: { store.setUnlockedFrameRateMode($0) }
                )) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Unlocked Frame Rate Mode")
                        Text("Enables the 60 FPS unlock patch, uncaps the frame limiter (0), and uses 480 Hz virtual vblank. Keeps tear-free display sync (up to 120 Hz+ on ProMotion) while pacing loading screens automatically so tracks load at full speed.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                Picker("Frame Rate Limit", selection: Binding(
                    get: { store.gameIni.string("fps_limit", default: "60") },
                    set: {
                        store.gameIni.set("fps_limit", $0)
                        if $0 != "0" && store.isUnlockedFrameRateEnabled {
                            store.gameIni.setBool("unlocked_fps", false)
                        }
                        store.saveGameIni()
                    }
                )) {
                    ForEach(fpsLimits) { item in
                        Text(item.label).tag(item.value)
                    }
                }
                .disabled(store.isUnlockedFrameRateEnabled)

                Picker("Vulkan Present Mode", selection: Binding(
                    get: { store.launcherIni.string("present_mode", default: "Fifo") },
                    set: {
                        store.launcherIni.set("present_mode", $0)
                        store.saveLauncherIni()
                    }
                )) {
                    ForEach(presentModes) { item in
                        Text(item.label).tag(item.value)
                    }
                }

                Toggle("Asynchronous Shader Pipeline Compilation", isOn: Binding(
                    get: { store.gameIni.bool("async_pipelines", default: true) },
                    set: {
                        store.gameIni.setBool("async_pipelines", $0)
                        store.saveGameIni()
                    }
                ))
                Text("Compiles newly encountered Metal/Vulkan pipelines on background worker threads so unseen tracks and effects don't freeze gameplay.")
                    .font(.caption)
                    .foregroundStyle(.secondary)

                HStack {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Shader Cache")
                        Text(store.shaderCacheSummaryText)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    Spacer()
                    if store.isPrecompilingShaders {
                        ProgressView()
                            .controlSize(.small)
                    }
                    Button(store.isPrecompilingShaders ? "Precompiling..." : "Precompile Shaders Now") {
                        store.precompileShadersNow()
                    }
                    .disabled(!store.canPrecompileShaders)

                    Button("Clear Cache") {
                        store.clearShaderCacheNow()
                    }
                    .disabled(store.isGameRunning || store.isPrecompilingShaders)
                }
                Text("Cached shaders are also automatically precompiled across parallel CPU cores before the game window opens, and newly discovered pipelines are saved to vk_pipeline_cache.bin on exit.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Section("Language") {
                Picker("Game Audio & Text Language", selection: Binding(
                    get: { store.effectiveGameLanguageCode() },
                    set: {
                        store.launcherIni.set("language", $0)
                        store.saveLauncherIni()
                    }
                )) {
                    ForEach(store.availableGameLanguages) { lang in
                        Text(lang.label).tag(lang.value)
                    }
                }
            }
        }
        .formStyle(.grouped)
    }
}

// MARK: - Online (RyuNET) Tab

struct OnlineSectionView: View {
    @Bindable var store: LauncherStore
    @State private var passwordLoginExpanded: Bool = false
    @State private var loginNickname: String = ""
    @State private var loginPassword: String = ""
    @State private var confirmSignOut: Bool = false
    @State private var confirmUnlinkDiscord: Bool = false
    @State private var trackPendingRemoval: OnlineTrackEntry?

    var body: some View {
        let nickCheck = store.onlineNicknameValidation
        let onlineOn = store.isOnlineEnabled
        let signedIn = store.isSignedInToOnlineAccount
        let cleanHost = RyuNetPortal.cleanHost(store.effectiveOnlineServer)

        Form {
            Section {
                accountProfileCard(signedIn: signedIn, onlineOn: onlineOn, cleanHost: cleanHost)

                if let announcement = store.onlineAnnouncement {
                    announcementBanner(announcement)
                }

                if store.isDeviceLoginRunning && !store.deviceLoginCode.isEmpty {
                    deviceLoginActiveCard
                }

                if !store.deviceLoginStatus.isEmpty {
                    HStack(alignment: .top, spacing: 8) {
                        if store.isOnlineAccountBusy {
                            ProgressView()
                                .controlSize(.small)
                        } else {
                            Image(systemName: store.deviceLoginError ? "exclamationmark.triangle.fill" : "checkmark.circle.fill")
                                .foregroundStyle(store.deviceLoginError ? Color.orange : Color.green)
                        }
                        Text(store.deviceLoginStatus)
                            .font(.caption)
                            .foregroundStyle(store.deviceLoginError ? Color.orange : Color.secondary)
                            .textSelection(.enabled)
                    }
                }

                if !signedIn {
                    DisclosureGroup("Sign in with Nickname & Password", isExpanded: $passwordLoginExpanded) {
                        VStack(alignment: .leading, spacing: 10) {
                            Text("Use the password you set on \(cleanHost)/cuenta/. Credentials are sent only over HTTPS.")
                                .font(.caption)
                                .foregroundStyle(.secondary)

                            HStack(spacing: 10) {
                                TextField("Nickname", text: $loginNickname)
                                    .textFieldStyle(.roundedBorder)
                                    .frame(maxWidth: 180)
                                SecureField("Password", text: $loginPassword)
                                    .textFieldStyle(.roundedBorder)
                                    .frame(maxWidth: 200)
                                    .onSubmit {
                                        submitPasswordLogin()
                                    }
                                Button("Sign In") {
                                    submitPasswordLogin()
                                }
                                .disabled(
                                    store.isOnlineAccountBusy
                                        || loginNickname.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                                        || loginPassword.isEmpty
                                )
                            }
                        }
                        .padding(.top, 6)
                    }
                }
            } header: {
                Text("OCTR Online Account (\(cleanHost))")
            }

            Section("OCTR Web Portal") {
                HStack(spacing: 8) {
                    Button {
                        store.openRyuNetWebPortal(.account)
                    } label: {
                        Label("My Account", systemImage: "person.crop.circle")
                    }

                    if nickCheck.isValid {
                        Button {
                            store.openRyuNetWebPortal(.publicProfile)
                        } label: {
                            Label("Profile", systemImage: "person.text.rectangle")
                        }
                    }

                    Button {
                        store.openRyuNetWebPortal(.records)
                    } label: {
                        Label("Records", systemImage: "stopwatch")
                    }

                    Button {
                        store.openRyuNetWebPortal(.ranked)
                    } label: {
                        Label("Ranked", systemImage: "trophy")
                    }

                    Button {
                        store.openRyuNetWebPortal(.clans)
                    } label: {
                        Label("Clans", systemImage: "person.3")
                    }

                    Button {
                        store.openRyuNetWebPortal(.status)
                    } label: {
                        Label("Status", systemImage: "waveform.path.ecg")
                    }

                    Spacer()
                }
                .controlSize(.small)
            }

            Section {
                Toggle(isOn: Binding(
                    get: { store.gameIni.bool("online", default: false) },
                    set: { enabled in
                        store.gameIni.setBool("online", enabled)
                        store.gameIni.setBool("patch_online_key", enabled)
                        store.saveGameIni()
                        store.reloadPatches()
                        if enabled && store.onlineNicknameValidation.isValid {
                            store.checkOnlineNicknameAvailability()
                        }
                    }
                )) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Enable Online Multiplayer (RyuNET)")
                            .font(.headline)
                        Text("Connects to OCTR / RyuNET for Online Matchmaking, Private Rooms, Friends, and the Pit Stop.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                Toggle(isOn: Binding(
                    get: { store.isCloudSyncEnabled },
                    set: { store.setCloudSyncEnabled($0) }
                )) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Automatic Cloud Sync (Saves & Trophies)")
                        Text("Merges trophies before and after online play and uploads changed saves to your OCTR account.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }
                .disabled(!onlineOn)

                HStack {
                    Text("Download or manually upload cloud saves stored on \(cleanHost).")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button {
                        store.selectedSection = .saves
                        store.refreshCloudSaves()
                    } label: {
                        Label("Manage Cloud Saves…", systemImage: "icloud")
                    }
                    .controlSize(.small)
                }
            } header: {
                Text("RyuNET Online Mode & Cloud Sync")
            }

            liveEventsAndContentSection(cleanHost: cleanHost, onlineOn: onlineOn)

            Section("Player Identity & Key") {
                HStack(spacing: 8) {
                    TextField("Online Nickname (3–16 characters)", text: Binding(
                        get: { store.effectiveOnlineNickname },
                        set: { raw in
                            let cleaned = raw.trimmingCharacters(in: .whitespacesAndNewlines)
                            if cleaned.isEmpty {
                                store.gameIni.erase("online_name")
                                store.gameIni.erase("online_id")
                                store.gameIni.erase("user_name")
                            } else {
                                store.gameIni.set("online_name", cleaned)
                                store.gameIni.set("user_name", cleaned)
                                store.gameIni.erase("online_id")
                            }
                            store.saveGameIni()
                            store.checkOnlineNicknameAvailability(debounced: true)
                        }
                    ))
                    .textFieldStyle(.roundedBorder)
                    .disabled(signedIn)

                    Button {
                        store.checkOnlineNicknameAvailability()
                    } label: {
                        if store.isCheckingOnlineNick {
                            ProgressView()
                                .controlSize(.small)
                        } else {
                            Label("Check", systemImage: "arrow.clockwise")
                        }
                    }
                    .controlSize(.small)
                    .disabled(!nickCheck.isValid || store.isCheckingOnlineNick)
                    .help("Verify nickname availability and ownership on \(store.effectiveOnlineServer)")
                }

                if signedIn {
                    Text("Linked account nicknames are managed on \(cleanHost)/cuenta/#ajustes (renames sync automatically on launch).")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                if !nickCheck.isValid {
                    HStack(spacing: 8) {
                        Image(systemName: onlineOn ? "exclamationmark.triangle.fill" : "info.circle")
                            .foregroundStyle(onlineOn ? Color.orange : Color.secondary)
                        Text(nickCheck.message)
                            .font(.caption)
                            .foregroundStyle(onlineOn ? Color.orange : Color.secondary)
                    }
                } else {
                    nicknameAvailabilityView
                }

                if signedIn {
                    HStack {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(store.signedInDiscordName.isEmpty
                                 ? "Discord Account Linked"
                                 : "Discord Account: \(store.signedInDiscordName)")
                                .font(.callout)
                            Text("Unlinking lets you pick a different nickname here, but disables Discord recovery for this nickname.")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        Spacer()
                        Button("Unlink Discord…", role: .destructive) {
                            confirmUnlinkDiscord = true
                        }
                        .controlSize(.small)
                        .disabled(store.isOnlineAccountBusy)
                    }
                }

                HStack {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Account Recovery Key (ryunet_online.key)")
                            .font(.callout)
                        Text(store.onlineKeyExists
                             ? "Present — stored in your data folder to authenticate this Mac with \(cleanHost)."
                             : "Will be created automatically when you sign in or launch online.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    Spacer()
                    Button("Import Key…") {
                        store.importOnlineKey()
                    }
                    .help("Import an existing 64-character ryunet_online.key from another PC or installation")
                    Button("Export Key…") {
                        store.exportOnlineKey()
                    }
                    .disabled(!store.onlineKeyExists)
                    .help("Back up your ryunet_online.key file")
                    Button("Reveal in Finder") {
                        store.revealOnlineKeyInFinder()
                    }
                }
            }

            Section("RyuNET Server") {
                TextField("Server Host", text: Binding(
                    get: { store.gameIni.string("online_server") },
                    set: { raw in
                        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
                        if trimmed.isEmpty {
                            store.gameIni.erase("online_server")
                        } else {
                            store.gameIni.set("online_server", trimmed)
                        }
                        store.saveGameIni()
                        store.checkOnlineNicknameAvailability(debounced: true)
                    }
                ), prompt: Text(OnlineNicknameValidator.defaultServer))

                TextField("HTTP Port", text: Binding(
                    get: { store.gameIni.string("online_http_port") },
                    set: { raw in
                        let digits = raw.filter(\.isNumber)
                        if digits.isEmpty {
                            store.gameIni.erase("online_http_port")
                        } else {
                            store.gameIni.set("online_http_port", digits)
                        }
                        store.saveGameIni()
                        store.checkOnlineNicknameAvailability(debounced: true)
                    }
                ), prompt: Text(OnlineNicknameValidator.defaultHTTPPort))

                HStack(spacing: 12) {
                    Button {
                        store.testRyuNetConnection()
                    } label: {
                        if store.isTestingOnline {
                            HStack(spacing: 6) {
                                ProgressView()
                                    .controlSize(.small)
                                Text("Testing...")
                            }
                        } else {
                            Label("Test Connection", systemImage: "network")
                        }
                    }
                    .disabled(store.isTestingOnline)

                    Button("Reset to Default") {
                        store.gameIni.erase("online_server")
                        store.gameIni.erase("online_http_port")
                        store.saveGameIni()
                        store.onlineTestOK = nil
                        store.onlineTestStatus = ""
                        store.checkOnlineNicknameAvailability()
                        store.refreshOnlineAnnouncement()
                        store.refreshOnlineContentStatus()
                    }

                    Spacer()
                }

                if !store.onlineTestStatus.isEmpty {
                    HStack(spacing: 8) {
                        if let ok = store.onlineTestOK {
                            Image(systemName: ok ? "checkmark.circle.fill" : "xmark.octagon.fill")
                                .foregroundStyle(ok ? .green : .red)
                        }
                        Text(store.onlineTestStatus)
                            .font(.caption)
                            .foregroundStyle(store.onlineTestOK == false ? .red : .secondary)
                    }
                }
            }

            Section("Multiplayer & Pit Stop") {
                Picker("Pit Stop Inventory", selection: Binding(
                    get: {
                        OnlineInventoryMode(rawValue: store.gameIni.string("online_inventory", default: "server").lowercased()) ?? .server
                    },
                    set: { mode in
                        store.gameIni.set("online_inventory", mode.rawValue)
                        store.saveGameIni()
                    }
                )) {
                    ForEach(OnlineInventoryMode.allCases) { mode in
                        Text(mode.title).tag(mode)
                    }
                }

                Toggle(isOn: Binding(
                    get: { store.gameIni.bool("party_server", default: true) },
                    set: { enabled in
                        store.gameIni.setBool("party_server", enabled)
                        store.saveGameIni()
                    }
                )) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Server-Backed Private Rooms")
                        Text("Keeps private rooms synchronized via RyuNET when players join or disconnect.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                TextField("UPnP UDP Port (optional, blank = auto)", text: Binding(
                    get: { store.gameIni.string("upnp_port") },
                    set: { raw in
                        let digits = raw.filter(\.isNumber)
                        if digits.isEmpty {
                            store.gameIni.erase("upnp_port")
                        } else {
                            store.gameIni.set("upnp_port", digits)
                        }
                        store.saveGameIni()
                    }
                ), prompt: Text("Auto"))
            }

            Section("Compatibility Notes") {
                Label("Runs natively on Apple Silicon (arm64 JIT — zero Rosetta 2).", systemImage: "cpu")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Label("Automatically applies the RyuNET Demonware RSA-2048 patch (USA CUSA13795 & EU CUSA14876), server clock sync, and UDP NAT relay tunnel on launch.", systemImage: "lock.shield")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        }
        .formStyle(.grouped)
        .onAppear {
            if store.onlineNicknameValidation.isValid && store.onlineNickAvailability == .unchecked {
                store.checkOnlineNicknameAvailability()
            } else if store.onlineNickAvailability.isHealthy && store.onlineAvatarImage == nil {
                store.refreshOnlineAvatar()
            }
            if store.onlineAnnouncement == nil {
                store.refreshOnlineAnnouncement()
            }
            if store.onlineContentStatus == nil && !store.isLoadingOnlineContent {
                store.refreshOnlineContentStatus()
            }
        }
        .alert("Sign Out of OCTR on This Mac?", isPresented: $confirmSignOut) {
            Button("Sign Out", role: .destructive) {
                store.signOutRyuNetAccount()
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("This Mac will stop playing with '\(store.effectiveOnlineNickname)' until you sign in again. Your account, Wumpa Coins, trophies, and cloud saves remain safely stored on \(cleanHost).")
        }
        .alert("Unlink Discord Account?", isPresented: $confirmUnlinkDiscord) {
            Button("Unlink", role: .destructive) {
                store.unlinkRyuNetDiscord()
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("Unlinks '\(store.effectiveOnlineNickname)' from Discord on \(cleanHost). You will be able to change your nickname, but won't be able to recover it via Discord if you reinstall.")
        }
        .alert(
            "Remove Custom Track?",
            isPresented: Binding(
                get: { trackPendingRemoval != nil },
                set: { if !$0 { trackPendingRemoval = nil } }
            ),
            presenting: trackPendingRemoval
        ) { track in
            Button("Remove", role: .destructive) {
                store.removeCustomTrack(track)
                trackPendingRemoval = nil
            }
            Button("Cancel", role: .cancel) {
                trackPendingRemoval = nil
            }
        } message: { track in
            Text("Deletes '\(track.name)' (\(track.id)) from your local content/tracks/ folder. Official server tracks can be re-synced later if a content key is configured.")
        }
    }

    private func submitPasswordLogin() {
        let nick = loginNickname.trimmingCharacters(in: .whitespacesAndNewlines)
        let pwd = loginPassword
        guard !nick.isEmpty, !pwd.isEmpty else { return }
        loginPassword = ""
        store.startRyuNetPasswordLogin(nickname: nick, password: pwd)
    }

    private func accountProfileCard(signedIn: Bool, onlineOn: Bool, cleanHost: String) -> some View {
        let nick = store.effectiveOnlineNickname
        let hasValidNick = store.onlineNicknameValidation.isValid

        return HStack(spacing: 14) {
            Group {
                if let avatar = store.onlineAvatarImage {
                    Image(nsImage: avatar)
                        .resizable()
                        .scaledToFill()
                } else {
                    ZStack {
                        Circle()
                            .fill(
                                LinearGradient(
                                    colors: signedIn ? [.blue, .cyan] : [.orange, .pink],
                                    startPoint: .topLeading,
                                    endPoint: .bottomTrailing
                                )
                            )
                        Text(hasValidNick ? String(nick.prefix(1)).uppercased() : "?")
                            .font(.title2.bold())
                            .foregroundStyle(.white)
                    }
                }
            }
            .frame(width: 52, height: 52)
            .clipShape(Circle())
            .overlay(
                Circle()
                    .strokeBorder(signedIn ? Color.green.opacity(0.8) : Color.secondary.opacity(0.35), lineWidth: 2)
            )

            VStack(alignment: .leading, spacing: 3) {
                HStack(spacing: 8) {
                    Text(hasValidNick ? nick : "Not Signed In")
                        .font(.title3.bold())
                    if signedIn {
                        Label("Connected", systemImage: "checkmark.seal.fill")
                            .font(.caption2.weight(.semibold))
                            .padding(.horizontal, 7)
                            .padding(.vertical, 2)
                            .background(Color.green.opacity(0.18), in: Capsule())
                            .foregroundStyle(.green)
                    } else if store.onlineAccountRequired {
                        Label("Account Required", systemImage: "exclamationmark.triangle.fill")
                            .font(.caption2.weight(.semibold))
                            .padding(.horizontal, 7)
                            .padding(.vertical, 2)
                            .background(Color.orange.opacity(0.2), in: Capsule())
                            .foregroundStyle(.orange)
                    }
                }

                Group {
                    if signedIn {
                        Text(store.signedInDiscordName.isEmpty
                             ? "Signed in to \(cleanHost) • coins, trophies, friends & saves sync across devices."
                             : "Signed in via Discord (\(store.signedInDiscordName)) • coins, trophies & saves sync across devices.")
                            .foregroundStyle(.green)
                    } else if !onlineOn {
                        Text("Sign in or create an account on \(cleanHost) (linking Discord & choosing your nickname) — enables Online Mode automatically.")
                            .foregroundStyle(.secondary)
                    } else if store.onlineAccountRequired {
                        Text("\(cleanHost) requires signing in with an OCTR account to play online.")
                            .foregroundStyle(.orange)
                    } else if hasValidNick {
                        Text("Playing as '\(nick)' without a linked web account — sign in to protect your nickname and sync across devices.")
                            .foregroundStyle(.secondary)
                    } else {
                        Text("Sign in with Discord or create an account on \(cleanHost) to keep your nickname, Wumpa Coins, trophies & cloud saves.")
                            .foregroundStyle(.secondary)
                    }
                }
                .font(.caption)
            }

            Spacer()

            VStack(alignment: .trailing, spacing: 6) {
                if signedIn {
                    HStack(spacing: 8) {
                        Button {
                            store.openRyuNetWebPortal(.account)
                        } label: {
                            Label("My Account", systemImage: "safari")
                        }
                        .controlSize(.small)

                        Button("Sign Out", role: .destructive) {
                            confirmSignOut = true
                        }
                        .controlSize(.small)
                    }
                } else if store.isDeviceLoginRunning {
                    Button("Cancel Sign-In") {
                        store.cancelRyuNetDeviceLogin()
                    }
                    .controlSize(.small)
                } else {
                    Button {
                        store.startRyuNetDeviceLogin()
                    } label: {
                        Label("Sign in / Create Account", systemImage: "person.badge.key.fill")
                    }
                    .buttonStyle(.borderedProminent)
                    .tint(.orange)
                    .disabled(store.isOnlineAccountBusy)
                }
            }
        }
        .padding(.vertical, 4)
    }

    private var deviceLoginActiveCard: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 10) {
                ProgressView()
                    .controlSize(.small)
                Text("Waiting for browser authorization…")
                    .font(.callout.weight(.semibold))
                Spacer()
                Text(store.deviceLoginCode)
                    .font(.title3.monospaced().bold())
                    .padding(.horizontal, 10)
                    .padding(.vertical, 3)
                    .background(Color.orange.opacity(0.15), in: RoundedRectangle(cornerRadius: 6))
                    .foregroundStyle(.orange)
                    .textSelection(.enabled)
            }

            if !store.deviceLoginURL.isEmpty {
                Text(store.deviceLoginURL)
                    .font(.caption.monospaced())
                    .foregroundStyle(.secondary)
                    .textSelection(.enabled)
            }

            HStack(spacing: 8) {
                Button {
                    store.reopenDeviceLoginURL()
                } label: {
                    Label("Open in Browser Again", systemImage: "safari")
                }
                Button {
                    store.copyDeviceLoginURL()
                } label: {
                    Label("Copy Link", systemImage: "doc.on.doc")
                }
                Spacer()
                Button("Cancel") {
                    store.cancelRyuNetDeviceLogin()
                }
            }
            .controlSize(.small)
        }
        .padding(10)
        .background(Color.orange.opacity(0.08), in: RoundedRectangle(cornerRadius: 10))
    }

    private func announcementBanner(_ announcement: OnlineServerAnnouncement) -> some View {
        let isWarning = announcement.level.lowercased() == "warning" || announcement.level.lowercased() == "error"
        let tint: Color = isWarning ? .orange : .blue
        return HStack(alignment: .top, spacing: 8) {
            Image(systemName: isWarning ? "megaphone.fill" : "info.circle.fill")
                .foregroundStyle(tint)
            Text(announcement.text)
                .font(.caption)
                .foregroundStyle(.primary)
                .textSelection(.enabled)
        }
        .padding(8)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(tint.opacity(0.1), in: RoundedRectangle(cornerRadius: 8))
    }

    @ViewBuilder
    private var nicknameAvailabilityView: some View {
        switch store.onlineNickAvailability {
        case .unchecked:
            HStack(spacing: 8) {
                Image(systemName: "checkmark.circle.fill")
                    .foregroundStyle(Color.green)
                Text("Valid RyuNET nickname format.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        case .checking:
            HStack(spacing: 8) {
                ProgressView()
                    .controlSize(.small)
                Text("Checking '\(store.effectiveOnlineNickname)' on \(store.effectiveOnlineServer)...")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        case .free(let host):
            HStack(spacing: 8) {
                Image(systemName: "checkmark.seal.fill")
                    .foregroundStyle(Color.green)
                Text("Available on \(host) — will be claimed automatically for this Mac when you launch online (or sign in above to link Discord).")
                    .font(.caption)
                    .foregroundStyle(Color.green)
            }
        case .yours(let host, let linked, let discord, let keySwitched):
            HStack(alignment: .top, spacing: 8) {
                Image(systemName: "checkmark.seal.fill")
                    .foregroundStyle(Color.green)
                let recovered = keySwitched ? " (recovered from another saved key on this Mac)" : ""
                let linkNote = linked ? (discord.isEmpty ? " • linked to OCTR account" : " • Discord: \(discord)") : " • not linked to web account"
                Text("Verified yours on \(host)\(recovered)\(linkNote).")
                    .font(.caption)
                    .foregroundStyle(Color.green)
            }
        case .taken(let host, let linked, _, _):
            VStack(alignment: .leading, spacing: 6) {
                HStack(alignment: .top, spacing: 8) {
                    Image(systemName: "xmark.octagon.fill")
                        .foregroundStyle(Color.red)
                    VStack(alignment: .leading, spacing: 3) {
                        Text("'\(store.effectiveOnlineNickname)' is already taken on \(host) by a different account key.")
                            .font(.caption.weight(.semibold))
                            .foregroundStyle(Color.red)
                        Text(linked
                             ? "Pit Stop and Online Multiplayer will fail with HTTP 403 until you click 'Sign in / Create Account' above to authorize this Mac, import your original ryunet_online.key, or pick a different nickname."
                             : "Pit Stop and Online Multiplayer will fail with HTTP 403 until you either choose a different available nickname, or click 'Import Key…' if you own this nickname on another PC.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }
            }
            .padding(8)
            .background(Color.red.opacity(0.08), in: RoundedRectangle(cornerRadius: 8))
        case .reserved(let host), .invalid(let host):
            HStack(spacing: 8) {
                Image(systemName: "exclamationmark.triangle.fill")
                    .foregroundStyle(Color.red)
                Text("'\(store.effectiveOnlineNickname)' is not accepted by \(host) — choose a different nickname.")
                    .font(.caption)
                    .foregroundStyle(Color.red)
            }
        case .banned(let host, let reason):
            HStack(alignment: .top, spacing: 8) {
                Image(systemName: "hand.raised.fill")
                    .foregroundStyle(Color.red)
                Text("\(host) refused this account/Mac: \(reason)")
                    .font(.caption)
                    .foregroundStyle(Color.red)
            }
        case .unreachable(let host, let error):
            HStack(spacing: 8) {
                Image(systemName: "wifi.exclamationmark")
                    .foregroundStyle(Color.orange)
                Text("Could not check nickname on \(host): \(error)")
                    .font(.caption)
                    .foregroundStyle(Color.orange)
            }
        }
    }

    @ViewBuilder
    private func liveEventsAndContentSection(cleanHost: String, onlineOn: Bool) -> some View {
        let status = store.onlineContentStatus

        Section {
            HStack(alignment: .top, spacing: 10) {
                VStack(alignment: .leading, spacing: 4) {
                    if let event = status?.liveEvent {
                        if event.reachable {
                            HStack(spacing: 8) {
                                Label(event.formattedTheme, systemImage: "sparkles")
                                    .font(.callout.weight(.semibold))
                                if let timeout = event.endRaceTimeout {
                                    Text("Race End: \(timeout)s")
                                        .font(.caption2.weight(.semibold))
                                        .padding(.horizontal, 7)
                                        .padding(.vertical, 2)
                                        .background(Color.blue.opacity(0.14), in: Capsule())
                                        .foregroundStyle(.blue)
                                }
                                if !event.itemsID.isEmpty {
                                    Text("Item Rules: \(event.itemsName)")
                                        .font(.caption2.weight(.semibold))
                                        .padding(.horizontal, 7)
                                        .padding(.vertical, 2)
                                        .background(Color.purple.opacity(0.14), in: Capsule())
                                        .foregroundStyle(.purple)
                                }
                                if event.itemlessMatchmaking {
                                    Text("Itemless Queue")
                                        .font(.caption2.weight(.semibold))
                                        .padding(.horizontal, 7)
                                        .padding(.vertical, 2)
                                        .background(Color.teal.opacity(0.14), in: Capsule())
                                        .foregroundStyle(.teal)
                                }
                            }
                            Text("Live from \(event.server) • Full 40-track online voting playlist + seasonal title art & server item rules apply automatically when launching online.")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        } else {
                            Label("Could not reach \(cleanHost) for live event metadata", systemImage: "wifi.exclamationmark")
                                .font(.callout)
                                .foregroundStyle(.orange)
                            if let err = event.error, !err.isEmpty {
                                Text(err)
                                    .font(.caption)
                                    .foregroundStyle(.secondary)
                            }
                        }
                    } else if store.isLoadingOnlineContent {
                        HStack(spacing: 8) {
                            ProgressView()
                                .controlSize(.small)
                            Text("Checking live events and track catalog on \(cleanHost)...")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                    } else {
                        Text("Click Refresh to check active seasonal events, server item rules, and online tracks on \(cleanHost).")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }
                Spacer()
                Button {
                    store.refreshOnlineContentStatus()
                } label: {
                    if store.isLoadingOnlineContent {
                        ProgressView()
                            .controlSize(.small)
                    } else {
                        Label("Refresh", systemImage: "arrow.clockwise")
                    }
                }
                .controlSize(.small)
                .disabled(store.isLoadingOnlineContent)
            }

            Picker("Offline Season Theme", selection: Binding(
                get: { store.offlineSeasonTheme },
                set: { store.setOfflineSeasonTheme($0) }
            )) {
                ForEach(SeasonThemeChoice.allCases) { choice in
                    Text(choice.title).tag(choice)
                }
            }

            Picker("Seasonal Title Screen", selection: Binding(
                get: { store.titleThemeMode },
                set: { store.setTitleThemeMode($0) }
            )) {
                ForEach(TitleThemeChoice.allCases) { choice in
                    Text(choice.title).tag(choice)
                }
            }

            Text(onlineOn
                 ? "Online Mode is active — the live \(cleanHost) season event overrides the offline theme automatically while connected."
                 : "Applies seasonal world events (Spooky Ghosts, Golden Wumpa, or Winter Event) in offline play.")
                .font(.caption)
                .foregroundStyle(.secondary)
        } header: {
            Text("Live Server Events & Online Rules")
        }

        Section {
            let pack = status?.builtinPack
            let packInstalled = pack?.installed ?? false
            let regionLabel = pack?.regionBadge ?? (store.isEuropeanEdition ? "EU (CUSA14876)" : "USA (CUSA13795)")
            let sizeText = (pack?.formattedExpectedSize.isEmpty == false) ? " • \(pack!.formattedExpectedSize)" : ""
            let versionText = (pack?.version.isEmpty == false) ? " v\(pack!.version)" : ""

            VStack(alignment: .leading, spacing: 8) {
                HStack(alignment: .center, spacing: 10) {
                    VStack(alignment: .leading, spacing: 2) {
                        HStack(spacing: 8) {
                            Text("OCTR Built-in Content Pack\(versionText)")
                                .font(.callout.weight(.semibold))
                            Text(packInstalled ? "Installed" : "Not Downloaded")
                                .font(.caption2.weight(.semibold))
                                .padding(.horizontal, 7)
                                .padding(.vertical, 2)
                                .background((packInstalled ? Color.green : Color.secondary).opacity(0.16), in: Capsule())
                                .foregroundStyle(packInstalled ? .green : .secondary)
                        }
                        Text("Hatsune Miku + Tacho's Grand Prix Pack for \(regionLabel)\(sizeText). Mounted automatically at launch without modifying your PS4 dump.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    Spacer()
                    Button {
                        store.downloadBuiltinContentPack()
                    } label: {
                        if store.isDownloadingBuiltinPack {
                            HStack(spacing: 6) {
                                ProgressView()
                                    .controlSize(.small)
                                Text("\(store.builtinPackDownloadPercent)%")
                            }
                        } else {
                            Label(packInstalled ? "Verify Pack" : "Download Pack", systemImage: packInstalled ? "checkmark.shield" : "arrow.down.circle")
                        }
                    }
                    .controlSize(.small)
                    .disabled(store.isDownloadingBuiltinPack || store.isGameRunning)
                }

                Toggle(isOn: Binding(
                    get: { store.isBuiltinContentEnabled },
                    set: { store.setBuiltinContentEnabled($0) }
                )) {
                    Text("Enable OCTR Built-in Content Pack on Launch")
                        .font(.callout)
                }

                if store.isDownloadingBuiltinPack {
                    ProgressView(value: Double(store.builtinPackDownloadPercent), total: 100.0)
                        .progressViewStyle(.linear)
                }

                if !store.builtinPackDownloadStatus.isEmpty {
                    Text(store.builtinPackDownloadStatus)
                        .font(.caption)
                        .foregroundStyle(store.builtinPackDownloadError ? .red : .secondary)
                }
            }

            VStack(alignment: .leading, spacing: 8) {
                HStack(spacing: 8) {
                    Text("Online & Custom Tracks")
                        .font(.callout.weight(.semibold))
                    Spacer()
                    Button {
                        store.installCustomTrack()
                    } label: {
                        Label("Install Track…", systemImage: "plus.circle")
                    }
                    .controlSize(.small)
                    .disabled(store.isManagingCustomTracks || store.isGameRunning)
                    .help("Import a custom track .zip archive or folder containing track.json")

                    if status?.contentKeyReady == true {
                        Button {
                            store.syncAndRepairServerTracks()
                        } label: {
                            Label("Sync / Repair", systemImage: "icloud.and.arrow.down")
                        }
                        .controlSize(.small)
                        .disabled(store.isManagingCustomTracks || store.isGameRunning)
                    }

                    Button {
                        store.verifyServerTracks()
                    } label: {
                        Label("Verify", systemImage: "checkmark.shield")
                    }
                    .controlSize(.small)
                    .disabled(store.isManagingCustomTracks)

                    Button {
                        store.openCustomTracksFolder()
                    } label: {
                        Label("Open Folder", systemImage: "folder")
                    }
                    .controlSize(.small)
                }

                if store.isManagingCustomTracks || !store.customTracksActionStatus.isEmpty {
                    HStack(spacing: 8) {
                        if store.isManagingCustomTracks {
                            ProgressView()
                                .controlSize(.small)
                        }
                        Text(store.customTracksActionStatus)
                            .font(.caption)
                            .foregroundStyle(store.customTracksActionError ? .red : .secondary)
                    }
                }

                if let tracks = status?.tracks, !tracks.isEmpty {
                    ForEach(tracks) { track in
                        HStack(spacing: 10) {
                            VStack(alignment: .leading, spacing: 2) {
                                HStack(spacing: 6) {
                                    Text(track.name)
                                        .font(.callout.weight(.medium))
                                        .foregroundStyle(track.enabled ? .primary : .secondary)
                                    if !track.version.isEmpty {
                                        Text("v\(track.version)")
                                            .font(.caption2.monospaced())
                                            .foregroundStyle(.secondary)
                                    }
                                    Text(track.source == "server" ? "Server" : "Local")
                                        .font(.caption2)
                                        .padding(.horizontal, 6)
                                        .padding(.vertical, 1)
                                        .background(Color.secondary.opacity(0.14), in: Capsule())
                                        .foregroundStyle(.secondary)
                                }
                                let detailParts = [track.id, track.level.isEmpty ? nil : track.level, track.formattedSize.isEmpty ? nil : track.formattedSize].compactMap { $0 }
                                Text(detailParts.joined(separator: " • "))
                                    .font(.caption2)
                                    .foregroundStyle(.secondary)
                            }
                            Spacer()
                            trackStateBadge(for: track)
                            if track.installed && track.readable {
                                Toggle("", isOn: Binding(
                                    get: { track.enabled },
                                    set: { store.setCustomTrackEnabled(track, enabled: $0) }
                                ))
                                .labelsHidden()
                                .toggleStyle(.switch)
                                .controlSize(.small)
                                .disabled(store.isManagingCustomTracks || store.isGameRunning)
                                .help(track.enabled ? "Disable track on next launch" : "Enable track on next launch")
                            }
                            if track.installed {
                                Button(role: .destructive) {
                                    trackPendingRemoval = track
                                } label: {
                                    Image(systemName: "trash")
                                }
                                .controlSize(.small)
                                .disabled(store.isManagingCustomTracks || store.isGameRunning)
                                .help("Remove installed track from content/tracks/")
                            }
                        }
                        .padding(.vertical, 2)
                    }
                } else {
                    Text("No custom tracks found yet. Click 'Install Track…' to import a custom track .zip or folder (with track.json) to appear under Power Charged & Online Voting.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                if let status, !status.contentKeyReady {
                    VStack(alignment: .leading, spacing: 6) {
                        HStack(alignment: .top, spacing: 8) {
                            Image(systemName: "key.slash")
                                .foregroundStyle(.orange)
                            Text("Official server-hosted tracks (such as Baku Christmas and Neo Bowser City) ship as OCTRENC1-encrypted archives whose decryption key is kept private outside the open-source repository. This open-source macOS build skips encrypted server tracks cleanly so online play, all 40 official tracks, live events, the OCTR Built-in Content Pack, and any unencrypted custom tracks imported above work normally. If you hold a content key file, configure SACREDFIRE_CONTENT_KEY_FILE in Mac Port & Build.")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        if store.envStatus.hasBuildSources {
                            HStack {
                                Spacer()
                                Button {
                                    store.selectedSection = .engine
                                } label: {
                                    Label("Configure Content Key in Mac Port & Build…", systemImage: "key.fill")
                                }
                                .controlSize(.small)
                            }
                        }
                    }
                    .padding(8)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .background(Color.orange.opacity(0.08), in: RoundedRectangle(cornerRadius: 8))
                }
            }
        } header: {
            Text("OCTR Content Pack & Online Tracks")
        }
    }

    @ViewBuilder
    private func trackStateBadge(for track: OnlineTrackEntry) -> some View {
        switch track.state {
        case "ready":
            Label("Ready", systemImage: "checkmark.circle.fill")
                .font(.caption2.weight(.semibold))
                .padding(.horizontal, 7)
                .padding(.vertical, 2)
                .background(Color.green.opacity(0.16), in: Capsule())
                .foregroundStyle(.green)
        case "disabled":
            Label("Disabled", systemImage: "pause.circle.fill")
                .font(.caption2.weight(.semibold))
                .padding(.horizontal, 7)
                .padding(.vertical, 2)
                .background(Color.secondary.opacity(0.18), in: Capsule())
                .foregroundStyle(.secondary)
        case "available":
            Label("Auto-Sync on Launch", systemImage: "icloud.and.arrow.down")
                .font(.caption2.weight(.semibold))
                .padding(.horizontal, 7)
                .padding(.vertical, 2)
                .background(Color.blue.opacity(0.16), in: Capsule())
                .foregroundStyle(.blue)
        default:
            Label("OCTRENC1 Key Required", systemImage: "lock.fill")
                .font(.caption2.weight(.semibold))
                .padding(.horizontal, 7)
                .padding(.vertical, 2)
                .background(Color.orange.opacity(0.18), in: Capsule())
                .foregroundStyle(.orange)
        }
    }
}

// MARK: - Effects & Patches Tab

struct PatchesAndEffectsView: View {
    @Bindable var store: LauncherStore

    var body: some View {
        Form {
            Section("Executable Patches (\(store.activeTitleID) v01.21)") {
                if store.patches.isEmpty {
                    Text("No XML patches found in \(store.engineRootURL.appendingPathComponent("patches").path).")
                        .foregroundStyle(.secondary)
                } else {
                    ForEach(store.patches) { patch in
                        Toggle(isOn: Binding(
                            get: { patch.isEnabled },
                            set: { store.setPatchEnabled(patch, enabled: $0) }
                        )) {
                            VStack(alignment: .leading, spacing: 2) {
                                HStack(spacing: 6) {
                                    Text(patch.name)
                                        .font(.body.weight(.medium))
                                    if !patch.author.isEmpty {
                                        Text("by \(patch.author)")
                                            .font(.caption)
                                            .foregroundStyle(.secondary)
                                    }
                                }
                                if !patch.note.isEmpty {
                                    Text(patch.note)
                                        .font(.caption)
                                        .foregroundStyle(.secondary)
                                }
                            }
                        }
                    }
                }
            }

            Section("Scene & Post-Processing Effects (bbport.ini)") {
                ForEach(EffectToggleDefinition.builtInEffects) { effect in
                    Toggle(isOn: Binding(
                        get: { store.gameIni.bool(effect.key, default: effect.defaultOn) },
                        set: {
                            store.gameIni.setBool(effect.key, $0)
                            store.saveGameIni()
                        }
                    )) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(effect.title)
                                .font(.body.weight(.medium))
                            Text(effect.subtitle)
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                    }
                }

                Picker("Character & Kart Model LOD Bias", selection: Binding(
                    get: { store.gameIni.int("model_lod", default: 0) },
                    set: {
                        store.gameIni.set("model_lod", String($0))
                        store.saveGameIni()
                    }
                )) {
                    Text("-2 (Highest Detail)").tag(-2)
                    Text("-1 (Higher Detail)").tag(-1)
                    Text("0 (Console Default)").tag(0)
                    Text("+1 (Lower Detail)").tag(1)
                    Text("+2 (Lowest Detail)").tag(2)
                }
            }
        }
        .formStyle(.grouped)
    }
}
