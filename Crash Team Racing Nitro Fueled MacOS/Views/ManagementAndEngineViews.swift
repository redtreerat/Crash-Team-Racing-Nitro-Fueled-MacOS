import SwiftUI

// MARK: - Controls Tab

struct ControlsSectionView: View {
    @Bindable var store: LauncherStore

    var body: some View {
        Form {
            Section("Split-Screen & Controller Assignment (SDL3)") {
                HStack {
                    Text(store.connectedGamepads.isEmpty
                         ? "Controllers are auto-detected via SDL3 (DualSense, DualShock 4, Xbox, Switch Pro, MFi)."
                         : "\(store.connectedGamepads.count) controller(s) detected.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button("Refresh Controllers") {
                        Task { await store.probeEnvironment() }
                    }
                    .controlSize(.small)
                }

                ForEach(1...4, id: \.self) { port in
                    let key = "port.\(port)"
                    HStack {
                        Text(port == 1 ? "Player 1 (Primary + Keyboard)" : "Player \(port) (Split-Screen)")
                        Spacer()
                        if !store.connectedGamepads.isEmpty {
                            Picker("", selection: Binding(
                                get: { store.gameIni.string(key) },
                                set: {
                                    if $0.isEmpty {
                                        store.gameIni.erase(key)
                                    } else {
                                        store.gameIni.set(key, $0)
                                    }
                                    store.saveGameIni()
                                }
                            )) {
                                Text("Automatic").tag("")
                                ForEach(store.connectedGamepads) { pad in
                                    Text(pad.label).tag(pad.value)
                                }
                            }
                            .frame(width: 240)
                        } else {
                            TextField("Automatic (or name/GUID substring)", text: Binding(
                                get: { store.gameIni.string(key) },
                                set: {
                                    if $0.trimmingCharacters(in: .whitespaces).isEmpty {
                                        store.gameIni.erase(key)
                                    } else {
                                        store.gameIni.set(key, $0.trimmingCharacters(in: .whitespaces))
                                    }
                                    store.saveGameIni()
                                }
                            ))
                            .frame(width: 260)
                        }
                    }
                }
            }

            Section("Analog Stick Calibration") {
                HStack {
                    Text("Inner Deadzone")
                    Spacer()
                    Slider(
                        value: Binding(
                            get: { store.launcherIni.double("pad_deadzone", default: 0.06) },
                            set: {
                                store.launcherIni.set("pad_deadzone", String(format: "%.2f", $0))
                                store.saveLauncherIni()
                            }
                        ),
                        in: 0.0...0.40,
                        step: 0.01
                    )
                    .frame(width: 200)
                    Text(String(format: "%.0f%%", store.launcherIni.double("pad_deadzone", default: 0.06) * 100))
                        .font(.caption.monospacedDigit())
                        .frame(width: 44, alignment: .trailing)
                }

                HStack {
                    Text("Outer Deadzone")
                    Spacer()
                    Slider(
                        value: Binding(
                            get: { store.launcherIni.double("pad_deadzone_outer", default: 0.95) },
                            set: {
                                store.launcherIni.set("pad_deadzone_outer", String(format: "%.2f", $0))
                                store.saveLauncherIni()
                            }
                        ),
                        in: 0.70...1.00,
                        step: 0.01
                    )
                    .frame(width: 200)
                    Text(String(format: "%.0f%%", store.launcherIni.double("pad_deadzone_outer", default: 0.95) * 100))
                        .font(.caption.monospacedDigit())
                        .frame(width: 44, alignment: .trailing)
                }

                Toggle("Automatic Stick Center Calibration", isOn: Binding(
                    get: { store.launcherIni.bool("pad_center_cal", default: true) },
                    set: {
                        store.launcherIni.setBool("pad_center_cal", $0)
                        store.saveLauncherIni()
                    }
                ))

                Toggle("Controller Vibration (Rumble)", isOn: Binding(
                    get: { store.launcherIni.bool("pad_rumble", default: true) },
                    set: {
                        store.launcherIni.setBool("pad_rumble", $0)
                        store.saveLauncherIni()
                    }
                ))
                Text("Dispatched asynchronously with rate-limiting to prevent DualSense Bluetooth input lag; turn off to eliminate rumble HID traffic completely.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Section("Keyboard & Overlay Shortcuts") {
                LabeledContent("In-Game Settings Overlay", value: "Shift + W, F1, Insert, or L3 + R3")
                LabeledContent("Toggle Fullscreen", value: "F11 or Option + Return")
                LabeledContent("Custom Key Bindings", value: "key.<action> in bbport.ini")
            }
        }
        .formStyle(.grouped)
    }
}

// MARK: - Save Data Tab

struct SavesSectionView: View {
    @Bindable var store: LauncherStore
    @State private var pendingCloudRestore: CloudSaveVersion?

    var body: some View {
        let cleanHost = RyuNetPortal.cleanHost(store.effectiveOnlineServer)

        Form {
            Section {
                HStack(spacing: 10) {
                    Button {
                        store.createSaveBackup()
                    } label: {
                        Label("Back Up Saves Now", systemImage: "plus.square.on.square")
                    }
                    .disabled(store.saveSlots.isEmpty)

                    Button {
                        store.importSaveFolder()
                    } label: {
                        Label("Import PS4 / PC Save…", systemImage: "square.and.arrow.down")
                    }

                    Spacer()

                    Button {
                        store.revealInFinder(store.activeSaveRootURL)
                    } label: {
                        Label("Open Save Folder", systemImage: "folder")
                    }

                    Button {
                        store.reloadSaves()
                    } label: {
                        Image(systemName: "arrow.clockwise")
                    }
                }
            } header: {
                Text("Save Actions (\(store.activeTitleID))")
            } footer: {
                Text("Supports decrypted PS4 saves exported by Apollo Save Tool / Save Wizard (containing sce_sys/param.sfo) as well as CTR-NitroFueled-PC user/savedata folders.")
            }

            Section {
                if store.onlineNicknameValidation.isValid {
                    HStack(spacing: 10) {
                        Button {
                            store.refreshCloudSaves()
                        } label: {
                            if store.isLoadingCloudSaves {
                                HStack(spacing: 6) {
                                    ProgressView()
                                        .controlSize(.small)
                                    Text("Loading…")
                                }
                            } else {
                                Label(
                                    store.cloudSavesLoaded ? "Refresh Cloud Saves" : "Load Cloud Saves",
                                    systemImage: "icloud.and.arrow.down"
                                )
                            }
                        }
                        .disabled(store.isLoadingCloudSaves || store.isSyncingCloudSave)

                        Button {
                            store.uploadCloudSaveNow()
                        } label: {
                            if store.isSyncingCloudSave {
                                HStack(spacing: 6) {
                                    ProgressView()
                                        .controlSize(.small)
                                    Text("Syncing…")
                                }
                            } else {
                                Label("Upload Current Save", systemImage: "icloud.and.arrow.up")
                            }
                        }
                        .disabled(store.isSyncingCloudSave || store.isGameRunning || store.saveSlots.isEmpty)

                        Spacer()

                        Toggle("Auto-Sync", isOn: Binding(
                            get: { store.isCloudSyncEnabled },
                            set: { store.setCloudSyncEnabled($0) }
                        ))
                        .toggleStyle(.checkbox)
                        .help("Automatically sync trophies before/after online play and upload changed saves on exit")
                    }

                    if !store.cloudSaveStatus.isEmpty {
                        HStack(spacing: 8) {
                            Image(systemName: store.cloudSaveError ? "exclamationmark.triangle.fill" : "info.circle")
                                .foregroundStyle(store.cloudSaveError ? Color.orange : Color.secondary)
                            Text(store.cloudSaveStatus)
                                .font(.caption)
                                .foregroundStyle(store.cloudSaveError ? Color.orange : Color.secondary)
                                .textSelection(.enabled)
                        }
                    }

                    ForEach(store.cloudSaves) { version in
                        HStack {
                            VStack(alignment: .leading, spacing: 2) {
                                Text("\(version.regionLabel) • \(version.formattedDate)")
                                    .font(.body.weight(.medium))
                                Text("Version #\(version.id) • \(version.formattedSize)\(version.source.isEmpty ? "" : " • \(version.source)")")
                                    .font(.caption)
                                    .foregroundStyle(.secondary)
                            }
                            Spacer()
                            Button("Bring to This Mac…") {
                                pendingCloudRestore = version
                            }
                            .controlSize(.small)
                            .disabled(store.isSyncingCloudSave || store.isGameRunning)
                        }
                    }
                } else {
                    HStack {
                        VStack(alignment: .leading, spacing: 2) {
                            Text("Sign in to \(cleanHost) to sync saves and trophies across devices.")
                                .font(.callout)
                            Text("After playing online, your last 5 save versions are stored on your OCTR account.")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        Spacer()
                        Button("Open Online Tab") {
                            store.selectedSection = .online
                        }
                        .controlSize(.small)
                    }
                }
            } header: {
                Text("OCTR Cloud Saves (\(cleanHost))")
            } footer: {
                Text("Restoring a cloud save automatically backs up your current local save to user/cloud/backup-<TitleID>.zip first.")
            }

            Section("Active Save Slots") {
                if store.saveSlots.isEmpty {
                    Text("No save slots found yet in \(store.activeSaveRootURL.path).")
                        .foregroundStyle(.secondary)
                } else {
                    ForEach(store.saveSlots) { slot in
                        HStack {
                            VStack(alignment: .leading, spacing: 3) {
                                Text(slot.title)
                                    .font(.body.weight(.semibold))
                                if !slot.subtitle.isEmpty {
                                    Text(slot.subtitle)
                                        .font(.caption)
                                        .foregroundStyle(.secondary)
                                }
                                Text("\(slot.directoryName) • \(slot.formattedSize) • \(slot.modifiedDate)")
                                    .font(.caption2)
                                    .foregroundStyle(.tertiary)
                            }
                            Spacer()
                            Button("Reveal") {
                                store.revealInFinder(slot.path)
                            }
                            .controlSize(.small)
                        }
                    }
                }
            }

            Section("Local Save Backups") {
                if store.saveBackups.isEmpty {
                    Text("No backups created yet.")
                        .foregroundStyle(.secondary)
                } else {
                    ForEach(store.saveBackups) { backup in
                        HStack {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(backup.name)
                                    .font(.body.weight(.medium))
                                Text("\(backup.formattedSize) • \(backup.modifiedDate)")
                                    .font(.caption)
                                    .foregroundStyle(.secondary)
                            }
                            Spacer()
                            Button("Restore") {
                                store.restoreSaveBackup(backup)
                            }
                            .controlSize(.small)

                            Button(role: .destructive) {
                                store.deleteSaveBackup(backup)
                            } label: {
                                Image(systemName: "trash")
                            }
                            .controlSize(.small)
                        }
                    }
                }
            }
        }
        .formStyle(.grouped)
        .alert(
            "Restore Cloud Save?",
            isPresented: Binding(
                get: { pendingCloudRestore != nil },
                set: { if !$0 { pendingCloudRestore = nil } }
            ),
            presenting: pendingCloudRestore
        ) { version in
            Button("Restore", role: .destructive) {
                store.restoreCloudSave(version)
                pendingCloudRestore = nil
            }
            Button("Cancel", role: .cancel) {
                pendingCloudRestore = nil
            }
        } message: { version in
            Text("This will replace your local save for \(version.regionLabel) with cloud version #\(version.id) (\(version.formattedDate)). Your current local save will be backed up to user/cloud/backup-\(version.title.isEmpty ? store.activeTitleID : version.title).zip first.")
        }
    }
}

// MARK: - DLC Tab

struct DlcSectionView: View {
    @Bindable var store: LauncherStore

    var body: some View {
        Form {
            Section {
                Toggle("Report Installed DLC Entitlements to Game", isOn: Binding(
                    get: { store.launcherIni.bool("dlc", default: true) },
                    set: {
                        store.launcherIni.setBool("dlc", $0)
                        store.saveLauncherIni()
                    }
                ))

                HStack {
                    Button {
                        store.addDlcPackages()
                    } label: {
                        Label("Add DLC .pkg Files…", systemImage: "plus")
                    }

                    Button {
                        store.revealInFinder(store.dlcRootURL)
                    } label: {
                        Label("Open dlc/ Folder", systemImage: "folder")
                    }

                    Spacer()

                    Button {
                        store.reloadDLC()
                    } label: {
                        Image(systemName: "arrow.clockwise")
                    }
                }
            } header: {
                Text("Add-On Entitlements")
            } footer: {
                Text("CTR Nitro-Fueled v01.21 already contains all add-on karts, skins, and editions in its data files; add-on .pkg files supply the 16-character entitlement labels read by scripts/content_profile.py.")
            }

            Section("Installed Add-On Packages (\(store.dlcPackages.count))") {
                if store.dlcPackages.isEmpty {
                    Text("No .pkg license files placed in \(store.dlcRootURL.path).")
                        .foregroundStyle(.secondary)
                } else {
                    ForEach(store.dlcPackages) { pkg in
                        HStack {
                            Toggle(isOn: Binding(
                                get: { pkg.isEnabled },
                                set: { store.setDlcPackageEnabled(pkg, enabled: $0) }
                            )) {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(pkg.fileName)
                                        .font(.body.weight(.medium))
                                    Text(pkg.isValid ? "Entitlement: \(pkg.contentLabel) (\(pkg.statusNote))" : pkg.statusNote)
                                        .font(.caption)
                                        .foregroundStyle(pkg.isValid ? AnyShapeStyle(.secondary) : AnyShapeStyle(.red))
                                }
                            }
                            Spacer()
                            Button(role: .destructive) {
                                store.removeDlcPackage(pkg)
                            } label: {
                                Image(systemName: "trash")
                            }
                            .controlSize(.small)
                        }
                    }
                }
            }
        }
        .formStyle(.grouped)
    }
}

// MARK: - Mac Port & Build Tab

struct MacEngineBuildView: View {
    @Bindable var store: LauncherStore

    var body: some View {
        Form {
            Section("Port Repository & User Data Directories") {
                HStack {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Engine Source / Runtime Root")
                            .font(.body.weight(.medium))
                        Text(store.engineRootURL.path)
                            .font(.caption.monospaced())
                            .foregroundStyle(.secondary)
                            .textSelection(.enabled)
                    }
                    Spacer()
                    Button("Change…") {
                        store.selectEngineRoot()
                    }
                    Button("Reveal") {
                        store.revealInFinder(store.engineRootURL)
                    }
                }

                HStack {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("User Data & Config Directory (BB_DATA_DIR)")
                            .font(.body.weight(.medium))
                        Text(store.dataRootURL.path)
                            .font(.caption.monospaced())
                            .foregroundStyle(.secondary)
                            .textSelection(.enabled)
                    }
                    Spacer()
                    Button("Reveal") {
                        store.revealInFinder(store.dataRootURL)
                    }
                }
            }

            Section("Apple Silicon Runtime & Bundled Dependencies") {
                LabeledContent(
                    "Runtime Mode",
                    value: store.envStatus.isFullySelfContained
                        ? "Self-Contained App Bundle (All Dependencies Built-In)"
                        : (store.envStatus.isBundledRuntime ? "Bundled Engine" : "External Source Checkout")
                )
                LabeledContent(
                    "Host OS",
                    value: "macOS \(store.envStatus.macOSVersionString) (\(store.envStatus.isSupportedNativeHost ? "Apple Silicon arm64 — Native" : "Unsupported — Requires Native Apple Silicon"))"
                )
                LabeledContent(
                    "Unified Memory",
                    value: store.envStatus.physicalMemoryGB > 0
                        ? "\(store.envStatus.physicalMemoryGB) GB (\(store.isEffectiveLowMemoryMode ? "Low-Memory Mode Active" : "Standard Mode"))"
                        : "Unknown"
                )
                LabeledContent("CPU Execution Backend", value: "Native Apple Silicon (arm64 MAP_JIT — Zero Rosetta 2)")
                LabeledContent(
                    "sacredfire Runtime (Native arm64)",
                    value: (store.envStatus.isBundledRuntime && store.envStatus.arm64SacredfireBinaryPath != nil)
                        ? "Built Into App (Native arm64 + SDL3/FFmpeg/Vulkan/Zydis)"
                        : (store.envStatus.arm64SacredfireBinaryPath ?? "Not built yet")
                )
                if !store.envStatus.arm64CpuFeaturesReport.isEmpty {
                    LabeledContent("Native arm64 JIT Check", value: "\(store.envStatus.arm64CpuFeaturesReport) (Zero Rosetta 2)")
                }
                LabeledContent(
                    "KosmicKrisp Vulkan 1.4 (arm64)",
                    value: store.envStatus.isBundledKosmicKrisp
                        ? "Built Into App (Mesa KosmicKrisp arm64)"
                        : (store.envStatus.arm64KosmicKrispICDPath ?? "Install with: brew install mesa")
                )
                if !store.envStatus.isBundledKosmicKrisp {
                    LabeledContent("MoltenVK Fallback ICD (arm64)", value: store.envStatus.moltenVKICDPath ?? "Not detected")
                }
                LabeledContent(
                    "Python 3 Runtime",
                    value: store.envStatus.isBundledPython
                        ? "Built Into App (\(store.envStatus.pythonVersionString.isEmpty ? "Python 3.12 arm64" : store.envStatus.pythonVersionString))"
                        : (store.envStatus.pythonPath ?? "Not found")
                )
                LabeledContent(
                    "PS4 Symbol Table (aerolib)",
                    value: store.envStatus.hasBundledAerolib ? "Built Into App (Offline Ready)" : "Fetched on First Launch"
                )
                if store.envStatus.hasBuildSources {
                    LabeledContent("CMake / Ninja", value: "\(store.envStatus.cmakePath ?? "missing") / \(store.envStatus.ninjaPath ?? "missing")")
                }
            }

            if store.envStatus.hasBuildSources {
                Section {
                    HStack(alignment: .center, spacing: 10) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text("OCTR Content Key File (Optional — SACREDFIRE_CONTENT_KEY_FILE)")
                                .font(.callout.weight(.medium))
                            Text(store.hasConfiguredContentKeyFile
                                 ? store.contentKeyFilePath
                                 : "Not set — unencrypted custom tracks work without a key; select a key file before building to enable OCTRENC1 server tracks.")
                                .font(.caption.monospaced())
                                .foregroundStyle(store.hasConfiguredContentKeyFile ? .primary : .secondary)
                                .lineLimit(2)
                                .textSelection(.enabled)
                        }
                        Spacer()
                        Button("Choose Key…") {
                            store.chooseContentKeyFile()
                        }
                        .controlSize(.small)
                        .disabled(store.isBuildingEngine || store.isGameRunning)
                        if !store.contentKeyFilePath.isEmpty {
                            Button("Clear") {
                                store.clearContentKeyFile()
                            }
                            .controlSize(.small)
                            .disabled(store.isBuildingEngine || store.isGameRunning)
                        }
                    }

                    HStack(spacing: 12) {
                        Button {
                            store.buildMacRuntime(installDepsFirst: false)
                        } label: {
                            Label("Build Native arm64 Runtime", systemImage: "cpu.fill")
                        }
                        .buttonStyle(.borderedProminent)
                        .disabled(store.isBuildingEngine || store.isGameRunning || !store.envStatus.isSupportedNativeHost)

                        Button {
                            store.buildMacRuntime(installDepsFirst: true)
                        } label: {
                            Label("Bootstrap arm64 Deps", systemImage: "arrow.down.circle")
                        }
                        .disabled(store.isBuildingEngine || store.isGameRunning || !store.envStatus.isSupportedNativeHost)

                        Spacer()

                        Button("Re-Probe System") {
                            Task { await store.probeEnvironment() }
                        }
                    }
                } header: {
                    Text("Compile Native Apple Silicon Runtime")
                } footer: {
                    Text("Builds native arm64 libbbgpu.dylib (with ARM64 SRT walker), Mesa KosmicKrisp Vulkan 1.4, SDL3, runtime shims, and the Zydis-to-ARM64 MAP_JIT CPU backend into out/arm64/ — zero Rosetta 2.")
                }
            } else {
                Section {
                    HStack {
                        Text("All runtime binaries, Vulkan drivers, dynamic libraries, and Python 3 are built directly into this app bundle. No Homebrew or Xcode Command Line Tools are required.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                        Spacer()
                        Button("Re-Probe System") {
                            Task { await store.probeEnvironment() }
                        }
                    }
                } header: {
                    Text("Self-Contained Runtime")
                }
            }
        }
        .formStyle(.grouped)
    }
}

// MARK: - Console Log Tab

struct ConsoleLogView: View {
    @Bindable var store: LauncherStore
    @State private var filterText: String = ""

    private var filteredLines: [ConsoleLogLine] {
        guard !filterText.isEmpty else { return store.consoleLines }
        return store.consoleLines.filter { $0.text.localizedCaseInsensitiveContains(filterText) }
    }

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 12) {
                TextField("Filter console output…", text: $filterText)
                    .textFieldStyle(.roundedBorder)
                    .frame(maxWidth: 280)

                Toggle("Save Frame Stats & Detailed Logs", isOn: Binding(
                    get: { store.launcherIni.bool("save_log", default: false) },
                    set: {
                        store.launcherIni.setBool("save_log", $0)
                        store.saveLauncherIni()
                    }
                ))
                .toggleStyle(.checkbox)

                Spacer()

                Button("Copy All") {
                    NSPasteboard.general.clearContents()
                    let fullLog = store.consoleLines.map(\.text).joined(separator: "\n")
                    NSPasteboard.general.setString(fullLog, forType: .string)
                }

                Button("Reveal last_run.log") {
                    let logURL = store.dataRootURL.appendingPathComponent("last_run.log")
                    if FileManager.default.fileExists(atPath: logURL.path) {
                        store.revealInFinder(logURL)
                    } else {
                        store.revealInFinder(store.dataRootURL)
                    }
                }

                Button("Clear") {
                    store.clearConsole()
                }
            }
            .padding(12)
            .background(.bar)

            Divider()

            ScrollViewReader { proxy in
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 3) {
                        if filteredLines.isEmpty {
                            Text("Console output from run.py, sacredfire, and build.sh appears here in real time.")
                                .font(.callout)
                                .foregroundStyle(.secondary)
                                .padding(16)
                        } else {
                            ForEach(filteredLines) { entry in
                                Text(entry.text)
                                    .font(.system(.caption, design: .monospaced))
                                    .textSelection(.enabled)
                                    .frame(maxWidth: .infinity, alignment: .leading)
                                    .id(entry.id)
                            }
                        }
                    }
                    .padding(12)
                }
                .background(.black.opacity(0.85))
                .foregroundStyle(.white.opacity(0.92))
                .onChange(of: store.consoleLines.last?.id) { _, lastID in
                    if filterText.isEmpty, let lastID {
                        proxy.scrollTo(lastID, anchor: .bottom)
                    }
                }
            }
        }
    }
}
