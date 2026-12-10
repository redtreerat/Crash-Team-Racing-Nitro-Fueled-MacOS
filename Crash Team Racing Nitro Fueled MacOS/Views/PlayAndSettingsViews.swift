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
                            Label("RyuNET Online", systemImage: "globe")
                                .font(.caption.weight(.semibold))
                                .padding(.horizontal, 8)
                                .padding(.vertical, 3)
                                .background(.green.opacity(0.2), in: Capsule())
                                .foregroundStyle(.green)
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

                    Button("Clear Shader Cache") {
                        store.clearShaderCacheNow()
                    }
                    .controlSize(.small)
                }

                Divider()

                HStack(spacing: 20) {
                    Picker("Upscaling", selection: Binding(
                        get: { store.gameIni.string("temporal", default: "metalfx") },
                        set: {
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

            Section("Resolution & Display") {
                Picker("Internal Scene Resolution", selection: Binding(
                    get: { store.gameIni.string("render_res", default: "1080") },
                    set: {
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
                Text("Compiles new Metal/Vulkan pipelines on background worker threads to prevent gameplay freezes on new tracks and effects.")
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

    var body: some View {
        let nickCheck = store.onlineNicknameValidation
        let onlineOn = store.isOnlineEnabled

        Form {
            Section {
                Toggle(isOn: Binding(
                    get: { store.gameIni.bool("online", default: false) },
                    set: { enabled in
                        store.gameIni.setBool("online", enabled)
                        store.gameIni.setBool("patch_online_key", enabled)
                        store.saveGameIni()
                        store.reloadPatches()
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
            } header: {
                Text("RyuNET Online Mode")
            }

            Section("Player Identity") {
                HStack(spacing: 8) {
                    TextField("Online Nickname (3–16 characters)", text: Binding(
                        get: { store.effectiveOnlineNickname },
                        set: { raw in
                            let cleaned = raw.trimmingCharacters(in: .whitespacesAndNewlines)
                            if cleaned.isEmpty {
                                store.gameIni.erase("online_name")
                                store.gameIni.erase("online_id")
                            } else {
                                store.gameIni.set("online_name", cleaned)
                                store.gameIni.erase("online_id")
                            }
                            store.saveGameIni()
                            store.checkOnlineNicknameAvailability(debounced: true)
                        }
                    ))
                    .textFieldStyle(.roundedBorder)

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

                HStack {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Account Recovery Key (ryunet_online.key)")
                            .font(.callout)
                        Text(store.onlineKeyExists
                             ? "Present — stored in your data folder to protect your nickname."
                             : "Will be created automatically on your first online launch.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    Spacer()
                    Button("Import Key…") {
                        store.importOnlineKey()
                    }
                    .help("Import an existing 64-character ryunet_online.key from another PC or installation")
                    Button("Reveal in Finder") {
                        store.revealOnlineKeyInFinder()
                    }
                }

                VStack(alignment: .leading, spacing: 6) {
                    HStack {
                        VStack(alignment: .leading, spacing: 2) {
                            Text("RyuNET Account Sign-In & Recovery")
                                .font(.callout)
                            Text("Link this Mac to your RyuNET web / Discord / Steam account, or recover a linked nickname.")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        Spacer()
                        if store.isDeviceLoginRunning {
                            Button("Cancel") {
                                store.cancelRyuNetDeviceLogin()
                            }
                        } else {
                            Button("Sign in / Recover…") {
                                store.startRyuNetDeviceLogin()
                            }
                        }
                    }

                    if !store.deviceLoginStatus.isEmpty {
                        HStack(alignment: .top, spacing: 8) {
                            if store.isDeviceLoginRunning {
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
            }
        }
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
                Text("Available on \(host) — will be claimed automatically for this Mac when you launch online.")
                    .font(.caption)
                    .foregroundStyle(Color.green)
            }
        case .yours(let host, let linked, let discord, let keySwitched):
            HStack(alignment: .top, spacing: 8) {
                Image(systemName: "checkmark.seal.fill")
                    .foregroundStyle(Color.green)
                let recovered = keySwitched ? " (recovered from another saved key on this Mac)" : ""
                let linkNote = linked ? (discord.isEmpty ? " • linked to account" : " • Discord: \(discord)") : ""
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
                             ? "Pit Stop and Online Multiplayer will fail with HTTP 403 until you pick a different nickname, import your original ryunet_online.key, or use 'Sign in / Recover…' below."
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
