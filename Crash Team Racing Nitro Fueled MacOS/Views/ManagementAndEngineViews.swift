import SwiftUI

// MARK: - Custom Vector Icons for Every Supported Controller

struct ControllerIconView: View {
    let kind: SupportedControllerKind
    var size: CGFloat = 34

    var body: some View {
        Canvas { ctx, canvasSize in
            let w = canvasSize.width
            let h = canvasSize.height
            let s = min(w, h) / 48.0
            let ox = (w - 48.0 * s) / 2.0
            let oy = (h - 48.0 * s) / 2.0

            func pt(_ x: CGFloat, _ y: CGFloat) -> CGPoint {
                CGPoint(x: ox + x * s, y: oy + y * s)
            }
            func rect(_ x: CGFloat, _ y: CGFloat, _ rw: CGFloat, _ rh: CGFloat) -> CGRect {
                CGRect(x: ox + x * s, y: oy + y * s, width: rw * s, height: rh * s)
            }
            func fillCircle(_ cx: CGFloat, _ cy: CGFloat, _ r: CGFloat, _ color: Color) {
                let path = Path(ellipseIn: rect(cx - r, cy - r, r * 2, r * 2))
                ctx.fill(path, with: .color(color))
            }
            func strokeCircle(_ cx: CGFloat, _ cy: CGFloat, _ r: CGFloat, _ color: Color, _ lw: CGFloat = 1.2) {
                let path = Path(ellipseIn: rect(cx - r, cy - r, r * 2, r * 2))
                ctx.stroke(path, with: .color(color), lineWidth: lw * s)
            }
            func fillRoundRect(_ x: CGFloat, _ y: CGFloat, _ rw: CGFloat, _ rh: CGFloat, _ cr: CGFloat, _ color: Color) {
                let path = Path(roundedRect: rect(x, y, rw, rh), cornerRadius: cr * s)
                ctx.fill(path, with: .color(color))
            }
            func strokeRoundRect(_ x: CGFloat, _ y: CGFloat, _ rw: CGFloat, _ rh: CGFloat, _ cr: CGFloat, _ color: Color, _ lw: CGFloat = 1.1) {
                let path = Path(roundedRect: rect(x, y, rw, rh), cornerRadius: cr * s)
                ctx.stroke(path, with: .color(color), lineWidth: lw * s)
            }
            func drawDPad(_ cx: CGFloat, _ cy: CGFloat, _ arm: CGFloat, _ thick: CGFloat, _ color: Color) {
                fillRoundRect(cx - arm, cy - thick / 2, arm * 2, thick, 0.9, color)
                fillRoundRect(cx - thick / 2, cy - arm, thick, arm * 2, 0.9, color)
            }
            func drawBodySilhouette(topY: CGFloat, bodyFill: Color, strokeColor: Color, shoulderColor: Color) {
                // Shoulder triggers L / R
                fillRoundRect(9.5, topY - 2.6, 8.5, 4.2, 2.0, shoulderColor)
                fillRoundRect(30.0, topY - 2.6, 8.5, 4.2, 2.0, shoulderColor)

                // Sculpted ergonomic controller shell
                var p = Path()
                p.move(to: pt(12, topY))
                p.addLine(to: pt(36, topY))
                p.addCurve(to: pt(44.5, topY + 12), control1: pt(42, topY), control2: pt(44.5, topY + 5))
                p.addCurve(to: pt(40.5, topY + 28.5), control1: pt(44.8, topY + 21), control2: pt(43.5, topY + 27))
                p.addCurve(to: pt(33.5, topY + 25), control1: pt(37.5, topY + 30), control2: pt(35.2, topY + 28))
                p.addCurve(to: pt(30.5, topY + 18.5), control1: pt(32.5, topY + 22), control2: pt(31.8, topY + 18.5))
                p.addLine(to: pt(17.5, topY + 18.5))
                p.addCurve(to: pt(14.5, topY + 25), control1: pt(16.2, topY + 18.5), control2: pt(15.5, topY + 22))
                p.addCurve(to: pt(7.5, topY + 28.5), control1: pt(12.8, topY + 28), control2: pt(10.5, topY + 30))
                p.addCurve(to: pt(3.5, topY + 12), control1: pt(4.5, topY + 27), control2: pt(3.2, topY + 21))
                p.addCurve(to: pt(12, topY), control1: pt(3.5, topY + 5), control2: pt(6, topY))
                p.closeSubpath()
                ctx.fill(p, with: .color(bodyFill))
                ctx.stroke(p, with: .color(strokeColor), lineWidth: 1.2 * s)
            }

            switch kind {
            case .gameCube, .nsoGameCube:
                let indigo = Color(red: 0.34, green: 0.30, blue: 0.72)
                let indigoStroke = Color(red: 0.56, green: 0.53, blue: 0.94)
                let triggerTone = Color(red: 0.68, green: 0.68, blue: 0.76)

                // Deep GameCube L / R analog triggers (prominently sculpted)
                fillRoundRect(8.5, 6.0, 9.5, 5.0, 2.2, triggerTone)
                fillRoundRect(30.0, 6.0, 9.5, 5.0, 2.2, triggerTone)
                // Purple Z trigger on top-right
                fillRoundRect(31.5, 9.6, 6.5, 2.4, 1.0, Color(red: 0.48, green: 0.36, blue: 0.88))

                // Iconic GameCube twin-wing body with lower-inner pods
                var gc = Path()
                gc.move(to: pt(12, 10.5))
                gc.addLine(to: pt(36, 10.5))
                gc.addCurve(to: pt(45, 21), control1: pt(42.5, 10.5), control2: pt(45, 14.5))
                gc.addCurve(to: pt(40, 39.5), control1: pt(45, 29.5), control2: pt(43, 38.5))
                gc.addCurve(to: pt(34.5, 34), control1: pt(37, 40.2), control2: pt(35.8, 37))
                gc.addCurve(to: pt(28, 34.5), control1: pt(33, 36.5), control2: pt(29.5, 36.8))
                gc.addCurve(to: pt(24, 29), control1: pt(26.2, 32), control2: pt(25.2, 29))
                gc.addCurve(to: pt(20, 34.5), control1: pt(22.8, 29), control2: pt(21.8, 32))
                gc.addCurve(to: pt(13.5, 34), control1: pt(18.5, 36.8), control2: pt(15, 36.5))
                gc.addCurve(to: pt(8, 39.5), control1: pt(12.2, 37), control2: pt(11, 40.2))
                gc.addCurve(to: pt(3, 21), control1: pt(5, 38.5), control2: pt(3, 29.5))
                gc.addCurve(to: pt(12, 10.5), control1: pt(3, 14.5), control2: pt(5.5, 10.5))
                gc.closeSubpath()
                ctx.fill(gc, with: .color(indigo))
                ctx.stroke(gc, with: .color(indigoStroke), lineWidth: 1.2 * s)

                // NSO Switch 2 top bar accent (C / Home / Capture bar)
                if kind == .nsoGameCube {
                    fillRoundRect(18.5, 11.4, 11.0, 2.4, 1.0, Color(red: 0.14, green: 0.82, blue: 0.96))
                }
                // Left grey octagonal thumbstick
                fillCircle(12.8, 19.5, 4.0, Color(white: 0.78))
                strokeCircle(12.8, 19.5, 4.0, Color(white: 0.45), 1.0)
                // Small lower-left D-pad
                drawDPad(17.5, 29.5, 2.7, 1.6, Color(white: 0.78))
                // Center Start button
                fillCircle(24.0, 21.5, 1.7, Color(white: 0.78))
                // Yellow C-stick
                fillCircle(30.5, 29.5, 3.1, Color(red: 0.98, green: 0.82, blue: 0.16))
                strokeCircle(30.5, 29.5, 3.1, Color(red: 0.72, green: 0.54, blue: 0.04), 0.9)
                // Iconic Big Green A, Red B, Grey X & Y
                fillCircle(35.8, 19.6, 3.3, Color(red: 0.12, green: 0.78, blue: 0.46))
                fillCircle(31.2, 22.8, 2.0, Color(red: 0.92, green: 0.24, blue: 0.24))
                fillRoundRect(39.4, 17.6, 2.2, 4.2, 1.1, Color(white: 0.80))
                fillRoundRect(33.6, 13.7, 4.4, 2.2, 1.1, Color(white: 0.80))

            case .joyCon:
                // Left Neon Blue Joy-Con
                fillRoundRect(6.5, 8.5, 15.0, 31.0, 7.0, Color(red: 0.05, green: 0.68, blue: 0.95))
                strokeRoundRect(6.5, 8.5, 15.0, 31.0, 7.0, Color(red: 0.45, green: 0.86, blue: 1.0), 1.1)
                fillCircle(14.0, 17.0, 3.4, Color(white: 0.14))
                fillCircle(14.0, 25.0, 1.3, Color(white: 0.16))
                fillCircle(14.0, 30.2, 1.3, Color(white: 0.16))
                fillCircle(11.4, 27.6, 1.3, Color(white: 0.16))
                fillCircle(16.6, 27.6, 1.3, Color(white: 0.16))
                fillRoundRect(16.2, 11.4, 2.8, 1.1, 0.4, Color(white: 0.15))

                // Right Neon Red Joy-Con
                fillRoundRect(26.5, 8.5, 15.0, 31.0, 7.0, Color(red: 0.96, green: 0.28, blue: 0.28))
                strokeRoundRect(26.5, 8.5, 15.0, 31.0, 7.0, Color(red: 1.0, green: 0.58, blue: 0.58), 1.1)
                fillCircle(34.0, 15.4, 1.3, Color(white: 0.16))
                fillCircle(34.0, 20.6, 1.3, Color(white: 0.16))
                fillCircle(31.4, 18.0, 1.3, Color(white: 0.16))
                fillCircle(36.6, 18.0, 1.3, Color(white: 0.16))
                fillCircle(34.0, 27.2, 3.4, Color(white: 0.14))
                fillCircle(30.4, 33.4, 1.3, Color(white: 0.16))

            case .joyCon2:
                let obsidian = Color(white: 0.17)
                let edge = Color(white: 0.36)
                // Left Joy-Con 2 (Matte Black + Cyan magnetic inner rail)
                fillRoundRect(6.0, 8.0, 15.5, 32.0, 7.2, obsidian)
                fillRoundRect(19.6, 12.0, 2.2, 24.0, 1.1, Color(red: 0.08, green: 0.84, blue: 0.96))
                strokeRoundRect(6.0, 8.0, 15.5, 32.0, 7.2, edge, 1.1)
                fillCircle(13.2, 17.0, 3.5, Color(white: 0.08))
                strokeCircle(13.2, 17.0, 3.5, Color(red: 0.08, green: 0.84, blue: 0.96), 0.9)
                fillCircle(13.2, 25.0, 1.3, Color(white: 0.65))
                fillCircle(13.2, 30.2, 1.3, Color(white: 0.65))
                fillCircle(10.6, 27.6, 1.3, Color(white: 0.65))
                fillCircle(15.8, 27.6, 1.3, Color(white: 0.65))

                // Right Joy-Con 2 (Matte Black + Coral Red magnetic inner rail + C button)
                fillRoundRect(26.5, 8.0, 15.5, 32.0, 7.2, obsidian)
                fillRoundRect(26.2, 12.0, 2.2, 24.0, 1.1, Color(red: 0.98, green: 0.38, blue: 0.36))
                strokeRoundRect(26.5, 8.0, 15.5, 32.0, 7.2, edge, 1.1)
                fillCircle(34.8, 15.2, 1.3, Color(white: 0.65))
                fillCircle(34.8, 20.4, 1.3, Color(white: 0.65))
                fillCircle(32.2, 17.8, 1.3, Color(white: 0.65))
                fillCircle(37.4, 17.8, 1.3, Color(white: 0.65))
                fillCircle(34.8, 27.2, 3.5, Color(white: 0.08))
                strokeCircle(34.8, 27.2, 3.5, Color(red: 0.98, green: 0.38, blue: 0.36), 0.9)
                // C button accent
                fillRoundRect(30.4, 33.2, 2.8, 2.8, 0.7, Color(red: 0.16, green: 0.84, blue: 0.98))

            case .switchPro, .switch2Pro:
                let isTwo = (kind == .switch2Pro)
                let body = isTwo ? Color(white: 0.15) : Color(white: 0.22)
                let rim = isTwo ? Color(red: 0.22, green: 0.82, blue: 0.96) : Color(white: 0.45)
                let shoulder = isTwo ? Color(white: 0.88) : Color(white: 0.34)
                drawBodySilhouette(topY: 10.5, bodyFill: body, strokeColor: rim, shoulderColor: shoulder)

                // Top grip highlight bar on Switch 2 Pro
                if isTwo {
                    fillRoundRect(16.0, 11.1, 16.0, 2.0, 1.0, Color(white: 0.86))
                }
                // Offset sticks (upper-left, lower-right)
                fillCircle(13.5, 19.0, 3.4, Color(white: 0.10))
                strokeCircle(13.5, 19.0, 3.4, Color(white: 0.55), 0.9)
                drawDPad(18.0, 26.8, 2.8, 1.7, Color(white: 0.55))
                fillCircle(29.8, 26.8, 3.4, Color(white: 0.10))
                strokeCircle(29.8, 26.8, 3.4, Color(white: 0.55), 0.9)
                // ABXY face cluster
                fillCircle(35.2, 16.2, 1.5, Color(white: 0.78))
                fillCircle(35.2, 21.8, 1.5, Color(white: 0.78))
                fillCircle(32.4, 19.0, 1.5, Color(white: 0.78))
                fillCircle(38.0, 19.0, 1.5, Color(white: 0.78))
                // Center cluster (+ / - / Home / Capture / Switch 2 C button)
                fillCircle(21.2, 17.8, 1.1, Color(white: 0.65))
                fillCircle(26.8, 17.8, 1.1, Color(white: 0.65))
                if isTwo {
                    fillRoundRect(22.6, 22.0, 2.8, 2.8, 0.7, Color(red: 0.14, green: 0.84, blue: 0.98))
                } else {
                    fillCircle(26.0, 21.6, 1.3, Color(white: 0.55))
                    fillRoundRect(20.6, 20.4, 2.4, 2.4, 0.5, Color(white: 0.55))
                }

            case .dualSense:
                // Iconic two-tone White & Black DualSense with PlayStation Blue touchpad glow
                drawBodySilhouette(topY: 10.5, bodyFill: Color(white: 0.92), strokeColor: Color(red: 0.18, green: 0.50, blue: 0.98), shoulderColor: Color(white: 0.20))
                // Lower black chin section
                fillRoundRect(15.5, 22.5, 17.0, 7.5, 3.0, Color(white: 0.14))
                // Touchpad + blue edge lightbars
                fillRoundRect(18.0, 11.5, 12.0, 7.2, 1.6, Color(white: 0.82))
                fillRoundRect(17.4, 12.0, 1.1, 6.0, 0.5, Color(red: 0.14, green: 0.54, blue: 1.0))
                fillRoundRect(29.5, 12.0, 1.1, 6.0, 0.5, Color(red: 0.14, green: 0.54, blue: 1.0))
                // Symmetrical lower sticks
                fillCircle(18.5, 26.2, 3.2, Color(white: 0.10))
                strokeCircle(18.5, 26.2, 3.2, Color(white: 0.50), 0.9)
                fillCircle(29.5, 26.2, 3.2, Color(white: 0.10))
                strokeCircle(29.5, 26.2, 3.2, Color(white: 0.50), 0.9)
                // D-Pad & PS face cluster
                drawDPad(12.2, 19.2, 2.8, 1.6, Color(white: 0.30))
                fillCircle(35.8, 16.4, 1.4, Color(white: 0.30))
                fillCircle(35.8, 22.0, 1.4, Color(white: 0.30))
                fillCircle(33.0, 19.2, 1.4, Color(white: 0.30))
                fillCircle(38.6, 19.2, 1.4, Color(white: 0.30))

            case .dualShock4:
                drawBodySilhouette(topY: 10.5, bodyFill: Color(white: 0.20), strokeColor: Color(red: 0.25, green: 0.55, blue: 0.96), shoulderColor: Color(white: 0.14))
                // Top PS4 lightbar + dark touchpad
                fillRoundRect(19.0, 10.7, 10.0, 1.6, 0.8, Color(red: 0.16, green: 0.62, blue: 1.0))
                fillRoundRect(18.2, 13.0, 11.6, 6.2, 1.2, Color(white: 0.12))
                // Symmetrical sticks
                fillCircle(18.5, 26.2, 3.2, Color(white: 0.08))
                strokeCircle(18.5, 26.2, 3.2, Color(white: 0.45), 0.9)
                fillCircle(29.5, 26.2, 3.2, Color(white: 0.08))
                strokeCircle(29.5, 26.2, 3.2, Color(white: 0.45), 0.9)
                drawDPad(12.2, 19.2, 2.8, 1.6, Color(white: 0.65))
                // Classic PS colored symbols
                fillCircle(35.8, 16.4, 1.4, Color(red: 0.24, green: 0.86, blue: 0.64)) // Triangle
                fillCircle(35.8, 22.0, 1.4, Color(red: 0.46, green: 0.68, blue: 1.0))  // Cross
                fillCircle(33.0, 19.2, 1.4, Color(red: 0.96, green: 0.54, blue: 0.82)) // Square
                fillCircle(38.6, 19.2, 1.4, Color(red: 0.98, green: 0.40, blue: 0.42)) // Circle

            case .xbox:
                drawBodySilhouette(topY: 10.5, bodyFill: Color(white: 0.16), strokeColor: Color(red: 0.18, green: 0.78, blue: 0.26), shoulderColor: Color(white: 0.28))
                fillCircle(24.0, 16.8, 2.6, Color(red: 0.18, green: 0.84, blue: 0.28))
                fillCircle(13.2, 19.2, 3.3, Color(white: 0.08))
                strokeCircle(13.2, 19.2, 3.3, Color(white: 0.46), 0.9)
                drawDPad(18.0, 26.8, 2.7, 1.6, Color(white: 0.52))
                fillCircle(29.8, 26.8, 3.3, Color(white: 0.08))
                strokeCircle(29.8, 26.8, 3.3, Color(white: 0.46), 0.9)
                fillCircle(35.5, 22.0, 1.5, Color(red: 0.16, green: 0.78, blue: 0.26))
                fillCircle(38.3, 19.2, 1.5, Color(red: 0.94, green: 0.24, blue: 0.24))
                fillCircle(32.7, 19.2, 1.5, Color(red: 0.16, green: 0.54, blue: 0.96))
                fillCircle(35.5, 16.4, 1.5, Color(red: 0.98, green: 0.80, blue: 0.14))

            case .generic:
                drawBodySilhouette(topY: 10.5, bodyFill: Color(white: 0.28), strokeColor: Color(white: 0.58), shoulderColor: Color(white: 0.40))
                drawDPad(13.2, 19.2, 2.8, 1.6, Color(white: 0.78))
                fillCircle(18.5, 26.4, 3.0, Color(white: 0.14))
                fillCircle(29.5, 26.4, 3.0, Color(white: 0.14))
                fillCircle(35.5, 16.4, 1.4, Color(white: 0.78))
                fillCircle(35.5, 22.0, 1.4, Color(white: 0.78))
                fillCircle(32.7, 19.2, 1.4, Color(white: 0.78))
                fillCircle(38.3, 19.2, 1.4, Color(white: 0.78))
            }
        }
        .frame(width: size, height: size)
        .accessibilityLabel(kind.title)
    }
}

// MARK: - Controls Tab

struct ControlsSectionView: View {
    @Bindable var store: LauncherStore

    private func triggerThresholdLabel(_ value: Double) -> String {
        switch value {
        case ..<0.20: return "Hair Trigger"
        case 0.20..<0.48: return "Light Pull (CTR Drift)"
        case 0.48..<0.78: return "Mid Pull"
        case 0.78..<0.90: return "Deep Pull"
        default: return "Full Click Only"
        }
    }

    private func assignedKind(for portKey: String) -> SupportedControllerKind? {
        let value = store.gameIni.string(portKey)
        guard !value.isEmpty else { return nil }
        if let matched = store.connectedGamepads.first(where: { $0.value == value }) {
            return SupportedControllerKind.detect(name: matched.label, guid: matched.value)
        }
        return SupportedControllerKind.detect(name: value, guid: value)
    }

    var body: some View {
        let trigThresh = store.launcherIni.double("pad_trigger_threshold", default: 0.35)
        let trigDeadzone = store.launcherIni.double("pad_trigger_deadzone", default: 0.05)

        Form {
            Section("Connected Controllers & Split-Screen Assignment (SDL3)") {
                HStack {
                    Text(store.connectedGamepads.isEmpty
                         ? "No controllers currently detected. Plug in USB or connect via Bluetooth, then click Refresh."
                         : "\(store.connectedGamepads.count) controller(s) detected and ready.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button("Refresh Controllers") {
                        Task { await store.probeEnvironment() }
                    }
                    .controlSize(.small)
                }

                if !store.connectedGamepads.isEmpty {
                    VStack(spacing: 6) {
                        ForEach(store.connectedGamepads) { pad in
                            let kind = SupportedControllerKind.detect(name: pad.label, guid: pad.value)
                            HStack(spacing: 10) {
                                ControllerIconView(kind: kind, size: 32)
                                    .padding(4)
                                    .background(Color.primary.opacity(0.06), in: RoundedRectangle(cornerRadius: 8))
                                VStack(alignment: .leading, spacing: 2) {
                                    HStack(spacing: 6) {
                                        Text(pad.label)
                                            .font(.subheadline.weight(.semibold))
                                        if kind.usesGameCubeDriftLayout {
                                            Text("GameCube Drift")
                                                .font(.caption2.weight(.semibold))
                                                .padding(.horizontal, 6)
                                                .padding(.vertical, 2)
                                                .background(Color.indigo.opacity(0.22), in: Capsule())
                                                .foregroundStyle(.indigo)
                                        }
                                    }
                                    Text("\(kind.title) · \(kind.connectionSummary) · GUID \(String(pad.value.prefix(8)))")
                                        .font(.caption2)
                                        .foregroundStyle(.secondary)
                                }
                                Spacer()
                            }
                            .padding(.vertical, 2)
                        }
                    }
                }

                ForEach(1...4, id: \.self) { port in
                    let key = "port.\(port)"
                    HStack(spacing: 8) {
                        if let kind = assignedKind(for: key) {
                            ControllerIconView(kind: kind, size: 22)
                        }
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
                                    let kind = SupportedControllerKind.detect(name: pad.label, guid: pad.value)
                                    Text("\(kind.title) — \(pad.label)").tag(pad.value)
                                }
                            }
                            .frame(width: 260)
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

            Section("Analog Trigger Sensitivity (GameCube & Drifting)") {
                Toggle("GameCube Analog Triggers → Hop / Drift (L1 / R1)", isOn: Binding(
                    get: { store.launcherIni.bool("pad_gc_drift_triggers", default: true) },
                    set: {
                        store.launcherIni.setBool("pad_gc_drift_triggers", $0)
                        store.saveLauncherIni()
                    }
                ))
                Text("Maps GameCube analog L/R triggers (and tactile bottom clicks) directly to Hop / Drift / Boost (L1 / R1) with anti-drop hysteresis, while Z activates Rear View (L2).")
                    .font(.caption)
                    .foregroundStyle(.secondary)

                HStack {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Trigger Drift Activation Point")
                        Text(triggerThresholdLabel(trigThresh))
                            .font(.caption2)
                            .foregroundStyle(.secondary)
                    }
                    Spacer()
                    Slider(
                        value: Binding(
                            get: { store.launcherIni.double("pad_trigger_threshold", default: 0.35) },
                            set: {
                                store.launcherIni.set("pad_trigger_threshold", String(format: "%.2f", $0))
                                store.saveLauncherIni()
                            }
                        ),
                        in: 0.05...0.95,
                        step: 0.05
                    )
                    .frame(width: 200)
                    Text(String(format: "%.0f%%", trigThresh * 100))
                        .font(.caption.monospacedDigit())
                        .frame(width: 44, alignment: .trailing)
                }

                HStack {
                    Text("Analog Trigger Resting Deadzone")
                    Spacer()
                    Slider(
                        value: Binding(
                            get: { store.launcherIni.double("pad_trigger_deadzone", default: 0.05) },
                            set: {
                                store.launcherIni.set("pad_trigger_deadzone", String(format: "%.2f", $0))
                                store.saveLauncherIni()
                            }
                        ),
                        in: 0.0...0.25,
                        step: 0.01
                    )
                    .frame(width: 200)
                    Text(String(format: "%.0f%%", trigDeadzone * 100))
                        .font(.caption.monospacedDigit())
                        .frame(width: 44, alignment: .trailing)
                }
            }

            Section("Analog Stick Calibration & Rumble") {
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
                Text("Dispatched asynchronously with rate-limiting to prevent Bluetooth input lag; turn off to eliminate rumble HID traffic completely.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Section("Supported Controllers (Native Apple Silicon)") {
                let columns = [GridItem(.adaptive(minimum: 175, maximum: 230), spacing: 10)]
                LazyVGrid(columns: columns, alignment: .leading, spacing: 10) {
                    ForEach(SupportedControllerKind.allCases) { kind in
                        let isConnected = store.connectedGamepads.contains {
                            SupportedControllerKind.detect(name: $0.label, guid: $0.value) == kind
                        }
                        HStack(spacing: 9) {
                            ControllerIconView(kind: kind, size: 32)
                            VStack(alignment: .leading, spacing: 2) {
                                Text(kind.title)
                                    .font(.caption.weight(.semibold))
                                    .lineLimit(1)
                                Text(isConnected ? "Connected" : kind.connectionSummary)
                                    .font(.caption2)
                                    .foregroundStyle(isConnected ? .green : .secondary)
                                    .lineLimit(1)
                            }
                            Spacer(minLength: 0)
                        }
                        .padding(8)
                        .background(
                            RoundedRectangle(cornerRadius: 9)
                                .fill(isConnected ? Color.green.opacity(0.10) : Color.primary.opacity(0.04))
                        )
                        .overlay(
                            RoundedRectangle(cornerRadius: 9)
                                .strokeBorder(isConnected ? Color.green.opacity(0.45) : Color.primary.opacity(0.08), lineWidth: 1)
                        )
                    }
                }
                .padding(.vertical, 4)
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
