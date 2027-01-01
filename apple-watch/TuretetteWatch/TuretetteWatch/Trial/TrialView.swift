import SwiftUI
import CoreBluetooth

/// 試作 1 の操作と結果の画面。手順は `docs/trial-1.md`。
struct TrialView: View {

    @ObservedObject private var central = TrialCentral.shared
    @ObservedObject private var alarm = TrialAlarm.shared
    @State private var showsLog = false

    var body: some View {
        NavigationStack {
            List {
                if alarm.startedAt != nil {
                    Button("アラームを停止", role: .destructive) { alarm.stop() }
                }
                Section("タグ") {
                    ForEach(central.tags) { tag in
                        NavigationLink { TrialTagView(id: tag.id) } label: {
                            VStack(alignment: .leading) {
                                Text(tag.name)
                                Text(tag.state.rawValue).font(.caption2)
                                    .foregroundStyle(tag.state == .ready ? .green : .orange)
                            }
                        }
                    }
                    Button(central.isScanning ? "探すのをやめる" : "タグを登録する") { central.toggleScan() }
                    ForEach(central.found, id: \.identifier) { p in
                        Button("登録: \(p.name ?? "名前なし")") { central.register(p) }
                    }
                }
                if central.cycleRemaining > 0 {
                    Section("起床の試験") {
                        Text("残り \(central.cycleRemaining) 回。アプリを閉じて待つ").font(.caption2)
                        Button("中止") { central.stopCycle() }
                    }
                }
                Section("停止まで続く通知") {
                    Button("60 秒ごとで開始") { alarm.start(.every60) }
                    Button("10 秒ごとで開始") { alarm.start(.every10) }
                }
                Section("結果") {
                    TimelineView(.periodic(from: .now, by: 5)) { _ in
                        VStack(alignment: .leading, spacing: 4) {
                            ForEach(TrialLog.shared.summaryLines(), id: \.self) { Text($0).font(.caption2) }
                        }
                    }
                    Button("記録を見る") { showsLog = true }
                    Button("記録を Mac へ") { TrialLog.shared.dumpToOSLog() }
                    Button("記録を消す", role: .destructive) { TrialLog.shared.clear() }
                }
            }
            .navigationTitle("試作 1")
            .onAppear { central.setRSSIPolling(true) }
            .sheet(isPresented: $showsLog) {
                List(TrialLog.shared.entries.suffix(100).reversed()) { Text(TrialLog.line($0)).font(.caption2) }
            }
        }
    }
}

private struct TrialTagView: View {

    let id: UUID
    @ObservedObject private var central = TrialCentral.shared
    @State private var dbm = -8
    @State private var finding = false

    var body: some View {
        List {
            if let tag = central.tags.first(where: { $0.id == id }) {
                Text("\(tag.state.rawValue)\n\(tag.info)\n電波 \(tag.rssi.map { "\($0) dBm" } ?? "-")").font(.caption2)
                Button("起床の試験を始める（\(TrialConfig.cycleCount) 回）") { central.startCycle(id) }
                    .disabled(tag.state != .ready)
                Button(tag.resting ? "見守りに戻す" : "休ませる") { central.toggleRest(id) }
                Toggle("LED で探す", isOn: $finding)
                    .onChange(of: finding) { central.setFinding($0, for: id) }
                Button("見つけた") { central.sendFound(id) }
                Stepper("\(dbm) dBm", value: $dbm, in: -40...8, step: 4)
                Button("送信電力を変える") { central.setTxPower(Int8(dbm), for: id) }
                Button("アプリから外す", role: .destructive) { central.remove(id) }
            }
        }
    }
}
