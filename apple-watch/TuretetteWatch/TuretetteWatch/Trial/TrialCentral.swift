import Foundation
import CoreBluetooth
import WatchKit
import Combine

/// 試作 1 の接続側。登録したタグすべてに接続を求め、数は制限しない（上限は OS のエラーで知る）。
final class TrialCentral: NSObject, ObservableObject {

    static let shared = TrialCentral()

    /// 通信の形式は `docs/tag-design.md` §7、命令は `tag/src/link.h`。
    private enum UUIDs {
        static func tag(_ n: String) -> CBUUID { CBUUID(string: "C176\(n)-C9D7-454C-B74F-E46CA7928946") }
        static let service = tag("0001")
        static let info = tag("0003")
        static let control = tag("0004")
        static let event = tag("0005")
        static let alertService = CBUUID(string: "1802")
        static let alertLevel = CBUUID(string: "2A06")
    }

    private enum Op {
        static let guardStart: UInt8 = 0x01, rest: UInt8 = 0x02, ack: UInt8 = 0x03, found: UInt8 = 0x04
        static let trialEvent: UInt8 = 0x10, trialTx: UInt8 = 0x11
    }

    enum State: String {
        case resting = "休み", waiting = "接続待ち", connected = "接続中", ready = "見守り中"
        case unwatched = "見守れていません", away = "離れています"
    }

    struct Tag: Identifiable {
        let id: UUID
        var name: String
        var resting = false
        var state: State = .waiting
        var info = ""
        var rssi: Int?
    }

    /// 起床の試験 1 回分。途中でアプリが終了しても続けられるよう保存する。
    private struct Cycle: Codable {
        let tag: UUID
        var remaining: Int
        var dueAt: Date
        var counted = false
    }

    @Published private(set) var tags: [Tag] = []
    @Published private(set) var found: [CBPeripheral] = []
    @Published private(set) var isScanning = false
    @Published private(set) var cycleRemaining = 0

    private var central: CBCentralManager?
    private var peripherals: [UUID: CBPeripheral] = [:]
    /// 切断の時刻。再接続までの間にアプリが終了しても、時間を測れるよう保存する。
    private var lostAt: [UUID: Date] = [:] {
        didSet {
            store.set(Dictionary(uniqueKeysWithValues: lostAt.map { ($0.key.uuidString, $0.value) }), forKey: "trial.lostAt")
        }
    }
    private var eventReads: Set<UUID> = []
    private var slotFreedAt: Date?
    private var rssiTimer: Timer?
    private let store = UserDefaults.standard

    private var cycle: Cycle? {
        didSet {
            store.set(cycle.flatMap { try? JSONEncoder().encode($0) }, forKey: "trial.cycle")
            cycleRemaining = cycle?.remaining ?? 0
        }
    }

    // MARK: - 開始

    /// 背景で起こされたときも接続を受け取れるよう、アプリの起動時に必ず呼ぶ。
    func start() {
        guard central == nil else { return }
        let saved = store.dictionary(forKey: "trial.tags") as? [String: String] ?? [:]
        let resting = Set(store.stringArray(forKey: "trial.resting") ?? [])
        tags = saved.compactMap { key, name in
            UUID(uuidString: key).map {
                Tag(id: $0, name: name, resting: resting.contains(key),
                    state: resting.contains(key) ? .resting : .waiting)
            }
        }.sorted { $0.name < $1.name }
        let lost = store.dictionary(forKey: "trial.lostAt") as? [String: Date] ?? [:]
        lostAt = Dictionary(uniqueKeysWithValues: lost.compactMap { key, at in UUID(uuidString: key).map { ($0, at) } })
        cycle = store.data(forKey: "trial.cycle").flatMap { try? JSONDecoder().decode(Cycle.self, from: $0) }

        central = CBCentralManager(delegate: self, queue: .main, options: [
            CBCentralManagerOptionRestoreIdentifierKey: TrialConfig.restoreIdentifier,
        ])
        TrialLog.shared.add(.note, "起動 \(Self.machine) watchOS \(WKInterfaceDevice.current().systemVersion)")
    }

    private static let machine: String = {
        var size = 0
        sysctlbyname("hw.machine", nil, &size, nil, 0)
        var bytes = [CChar](repeating: 0, count: max(size, 1))
        sysctlbyname("hw.machine", &bytes, &size, nil, 0)
        return String(cString: bytes)
    }()

    // MARK: - 操作

    func toggleScan() {
        guard let central, central.state == .poweredOn else { return }
        if isScanning {
            central.stopScan()
        } else {
            found = []
            central.scanForPeripherals(withServices: [UUIDs.service])
        }
        isScanning.toggle()
    }

    func register(_ peripheral: CBPeripheral) {
        if isScanning { toggleScan() }
        found.removeAll { $0.identifier == peripheral.identifier }
        if index(peripheral.identifier) == nil {
            tags.append(Tag(id: peripheral.identifier, name: peripheral.name ?? "名前なし"))
            saveTags()
        }
        peripherals[peripheral.identifier] = peripheral
        watchConnectionEvents()
        connect(peripheral)
    }

    /// アプリの中の登録だけを消す。タグ側の登録は残る。
    func remove(_ id: UUID) {
        if let p = peripherals.removeValue(forKey: id) { central?.cancelPeripheralConnection(p) }
        tags.removeAll { $0.id == id }
        saveTags()
    }

    /// 休み ⇄ 見守り。休ませる前にタグへ伝え、忘れ物と判断させない。
    func toggleRest(_ id: UUID) {
        guard let i = index(id), let p = peripherals[id] else { return }
        tags[i].resting.toggle()
        if tags[i].resting {
            if tags[i].state == .ready {
                write([Op.rest], to: p) // 書き込みの完了を待って切断する
            } else {
                central?.cancelPeripheralConnection(p)
            }
            tags[i].state = .resting
        } else {
            connect(p)
        }
        saveTags()
    }

    func setTxPower(_ dbm: Int8, for id: UUID) {
        guard let p = peripherals[id] else { return }
        write([Op.trialTx, UInt8(bitPattern: dbm)], to: p)
        TrialLog.shared.add(.note, tag: name(id), "送信電力 \(dbm) dBm を指示")
    }

    func sendFound(_ id: UUID) {
        if let p = peripherals[id] { write([Op.found], to: p) }
    }

    func setFinding(_ on: Bool, for id: UUID) {
        guard let p = peripherals[id],
              let c = characteristic(UUIDs.alertLevel, in: UUIDs.alertService, of: p) else { return }
        p.writeValue(Data([on ? 2 : 0]), for: c, type: .withoutResponse)
    }

    /// 起床の試験（T1-1・T1-2）を始める。始めたらアプリを閉じて待つ。
    func startCycle(_ id: UUID) {
        cycle = Cycle(tag: id, remaining: TrialConfig.cycleCount, dueAt: .distantFuture)
        TrialLog.shared.add(.note, tag: name(id), "起床の試験を開始 \(TrialConfig.cycleCount) 回")
        armCycle()
    }

    func stopCycle() {
        cycle = nil
        TrialLog.shared.add(.note, "起床の試験を中止")
    }

    /// 前面にいる間だけ、1 秒ごとに電波強度を読む（T1-7）。
    func setRSSIPolling(_ on: Bool) {
        rssiTimer?.invalidate()
        rssiTimer = on ? Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in
            self?.peripherals.values.filter { $0.state == .connected }.forEach { $0.readRSSI() }
        } : nil
    }

    // MARK: - 接続

    /// 背景の更新でも呼ぶ。上限で入れなかったタグも含め、つながっていない全部に求め直す。
    func connectAll() {
        for tag in tags where !tag.resting {
            if let p = peripherals[tag.id], p.state == .disconnected { connect(p) }
        }
    }

    private func connect(_ p: CBPeripheral) {
        guard let central, central.state == .poweredOn else { return }
        p.delegate = self
        var options: [String: Any] = [:]
        if #available(watchOS 10.0, *) {
            // 付けないと、切断時刻の付いたデリゲートが呼ばれない（docs/watch-alarm-design.md §19.5-2）
            options[CBConnectPeripheralOptionEnableAutoReconnect] = true
        }
        central.connect(p, options: options)

        DispatchQueue.main.asyncAfter(deadline: .now() + TrialConfig.unwatchedAfter) { [weak self] in
            self?.markUnwatched(p.identifier, reason: "\(Int(TrialConfig.unwatchedAfter)) 秒つながらない")
        }
    }

    private func markUnwatched(_ id: UUID, reason: String) {
        guard let i = index(id), tags[i].state == .waiting else { return }
        tags[i].state = .unwatched
        TrialLog.shared.add(.unwatched, tag: tags[i].name, reason)
        TrialAlarm.shared.notifyOnce(title: tags[i].name, body: "見守れていません")
    }

    private func watchConnectionEvents() {
        guard !peripherals.isEmpty else { return }
        central?.registerForConnectionEvents(options: [.peripheralUUIDs: Array(peripherals.keys)])
    }

    private func handleDisconnect(_ p: CBPeripheral, at: Date, source: String, reconnecting: Bool, error: Error?) {
        let now = Date()
        let code = (error as? CBError)?.code
        let id = p.identifier
        let delay = Int(now.timeIntervalSince(at) * 1000)
        let why = code == .peripheralDisconnected ? "タグが切断"
            : code == .connectionTimeout ? "電波が届かない" : error?.localizedDescription ?? "こちらから切断"

        slotFreedAt = now
        guard let i = index(id) else { return }
        TrialLog.shared.add(.disconnect, tag: tags[i].name, ms: source == "時刻あり" ? delay : nil,
                            "\(why) code=\(code?.rawValue ?? -1) \(source) 最後の電波 \(tags[i].rssi.map(String.init) ?? "-")")
        guard !tags[i].resting else {
            connectAll() // 空いた枠を、待っているタグに回す
            return
        }

        tags[i].state = .away
        lostAt[id] = at
        // 起床の試験: 予定した切断の時刻から、起きるまでの時間
        if var c = cycle, c.tag == id, !c.counted, now >= c.dueAt {
            let expected = c.dueAt.addingTimeInterval(TrialConfig.ackTimeout)
            TrialLog.shared.add(.wakeByDisconnect, tag: tags[i].name,
                                ms: max(0, Int(now.timeIntervalSince(expected) * 1000)), why)
            c.counted = true
            cycle = c
        }
        TrialAlarm.shared.notifyOnce(title: tags[i].name, body: "離れました（\(why)）")
        if !reconnecting { connect(p) }
        connectAll()
    }

    // MARK: - 起床の試験

    private func armCycle() {
        guard var c = cycle, let p = peripherals[c.tag], index(c.tag).map({ tags[$0].state }) == .ready else { return }
        guard c.remaining > 0 else {
            cycle = nil
            TrialLog.shared.add(.note, tag: name(c.tag), "起床の試験が終了")
            TrialAlarm.shared.notifyOnce(title: "起床の試験", body: "終わりました")
            return
        }
        c.remaining -= 1
        c.counted = false
        c.dueAt = Date().addingTimeInterval(TimeInterval(TrialConfig.cycleDelay))
        cycle = c
        write([Op.trialEvent, TrialConfig.cycleDelay], to: p)
    }

    private func handleEvent(_ value: Data, from p: CBPeripheral) {
        let id = p.identifier
        let byRead = eventReads.remove(id) != nil
        guard value.count >= 4 else { return }
        let type = value[0], low = value[1], high = value[2], acked = value[3] != 0

        if type != 0, !acked {
            write([Op.ack, low, high], to: p)
            TrialLog.shared.add(.event, tag: name(id),
                                "種類 \(type) 番号 \(UInt16(high) << 8 | UInt16(low)) \(byRead ? "読み出し" : "通知")")
        }
        guard let c = cycle, c.tag == id else { return }
        if !byRead, !c.counted, Date() >= c.dueAt.addingTimeInterval(-1) {
            TrialLog.shared.add(.wakeByNotify, tag: name(id), ms: max(0, Int(Date().timeIntervalSince(c.dueAt) * 1000)))
            armCycle()
        } else if byRead, c.counted || Date() > c.dueAt || c.dueAt == .distantFuture {
            armCycle()
        }
    }

    // MARK: - 補助

    private func index(_ id: UUID) -> Int? { tags.firstIndex { $0.id == id } }
    private func name(_ id: UUID) -> String { index(id).map { tags[$0].name } ?? "-" }

    private func saveTags() {
        store.set(Dictionary(uniqueKeysWithValues: tags.map { ($0.id.uuidString, $0.name) }), forKey: "trial.tags")
        store.set(tags.filter(\.resting).map(\.id.uuidString), forKey: "trial.resting")
    }

    private func characteristic(_ uuid: CBUUID, in service: CBUUID, of p: CBPeripheral) -> CBCharacteristic? {
        p.services?.first { $0.uuid == service }?.characteristics?.first { $0.uuid == uuid }
    }

    private func write(_ bytes: [UInt8], to p: CBPeripheral) {
        guard let c = characteristic(UUIDs.control, in: UUIDs.service, of: p) else { return }
        p.writeValue(Data(bytes), for: c, type: .withResponse)
    }

    private func report(_ error: Error, _ p: CBPeripheral, _ what: String) {
        let text = "\(what): \(error.localizedDescription)"
        switch (error as? CBError)?.code {
        case .leGattNearBackgroundNotificationLimit, .leGattExceededBackgroundNotificationLimit:
            TrialLog.shared.add(.budget, tag: name(p.identifier), text)
        default:
            TrialLog.shared.add(.error, tag: name(p.identifier), text)
        }
    }
}

// MARK: - CBCentralManagerDelegate

extension TrialCentral: CBCentralManagerDelegate {

    func centralManager(_ central: CBCentralManager, willRestoreState dict: [String: Any]) {
        let restored = dict[CBCentralManagerRestoredStatePeripheralsKey] as? [CBPeripheral] ?? []
        for p in restored {
            p.delegate = self
            peripherals[p.identifier] = p
        }
        TrialLog.shared.add(.note, "復元 \(restored.count) 台")
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        guard central.state == .poweredOn else {
            isScanning = false
            TrialLog.shared.add(.note, "Bluetooth の状態 \(central.state.rawValue)")
            return
        }
        let missing = tags.map(\.id).filter { peripherals[$0] == nil }
        for p in central.retrievePeripherals(withIdentifiers: missing) { peripherals[p.identifier] = p }
        watchConnectionEvents()
        // 復元されて接続済みのものは、サービスを読み直して見守りに戻す
        for tag in tags where !tag.resting {
            guard let p = peripherals[tag.id] else { continue }
            p.state == .connected ? self.centralManager(central, didConnect: p) : connect(p)
        }
    }

    func centralManager(_ central: CBCentralManager, didDiscover p: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        if !found.contains(where: { $0.identifier == p.identifier }) { found.append(p) }
    }

    func centralManager(_ central: CBCentralManager, didConnect p: CBPeripheral) {
        guard let i = index(p.identifier), !tags[i].resting else {
            central.cancelPeripheralConnection(p)
            return
        }
        let wasUnwatched = tags[i].state == .unwatched
        tags[i].state = .connected
        p.delegate = self
        if let lost = lostAt.removeValue(forKey: p.identifier) {
            TrialLog.shared.add(.reconnect, tag: tags[i].name, ms: Int(Date().timeIntervalSince(lost) * 1000))
        } else {
            TrialLog.shared.add(.connect, tag: tags[i].name)
        }
        if wasUnwatched, let freed = slotFreedAt {
            TrialLog.shared.add(.slotFilled, tag: tags[i].name, ms: Int(Date().timeIntervalSince(freed) * 1000))
        }
        p.discoverServices([UUIDs.service, UUIDs.alertService])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect p: CBPeripheral, error: Error?) {
        let limited = (error as? CBError)?.code == .connectionLimitReached
        TrialLog.shared.add(limited ? .limit : .error, tag: name(p.identifier),
                            "接続失敗: \(error?.localizedDescription ?? "-")")
        if limited {
            if let i = index(p.identifier), tags[i].state == .away { tags[i].state = .waiting }
            markUnwatched(p.identifier, reason: "接続の上限") // 枠が空いたときに connectAll() で求め直す
        } else if let i = index(p.identifier), !tags[i].resting {
            DispatchQueue.main.asyncAfter(deadline: .now() + 5) { [weak self] in self?.connectAll() }
        }
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral p: CBPeripheral,
                        timestamp: CFAbsoluteTime, isReconnecting: Bool, error: Error?) {
        handleDisconnect(p, at: Date(timeIntervalSinceReferenceDate: timestamp), source: "時刻あり",
                         reconnecting: isReconnecting, error: error)
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral p: CBPeripheral, error: Error?) {
        handleDisconnect(p, at: Date(), source: "時刻なし", reconnecting: false, error: error)
    }

    func centralManager(_ central: CBCentralManager, connectionEventDidOccur event: CBConnectionEvent,
                        for p: CBPeripheral) {
        TrialLog.shared.add(.note, tag: name(p.identifier),
                            "接続イベント \(event == .peerConnected ? "接続" : "切断")")
    }
}

// MARK: - CBPeripheralDelegate

extension TrialCentral: CBPeripheralDelegate {

    func peripheral(_ p: CBPeripheral, didDiscoverServices error: Error?) {
        if let error { report(error, p, "サービス"); return }
        p.services?.forEach { p.discoverCharacteristics(nil, for: $0) }
    }

    func peripheral(_ p: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        if let error { report(error, p, "特性"); return }
        guard service.uuid == UUIDs.service,
              let info = characteristic(UUIDs.info, in: UUIDs.service, of: p) else { return }
        // 暗号化が要る読み出し。未登録なら、ここで OS がペアリングの確認を出す
        p.readValue(for: info)
    }

    func peripheral(_ p: CBPeripheral, didUpdateValueFor c: CBCharacteristic, error: Error?) {
        if let error { report(error, p, "値 \(c.uuid.uuidString.prefix(8))"); return }
        guard let value = c.value, let i = index(p.identifier) else { return }

        switch c.uuid {
        case UUIDs.info where value.count >= 7:
            let modes = ["休み", "見守り", "離れた"]
            tags[i].info = "\(value[1] & 1 == 1 ? "動きセンサあり" : "動きセンサなし") / "
                + "\(Int(value[2]) < modes.count ? modes[Int(value[2])] : "?") / "
                + "\(Int8(bitPattern: value[3])) dBm / 登録 \(value[4])/\(value[5])"
            guard tags[i].state == .connected else { return }
            tags[i].state = .ready
            if let name = p.name, name != tags[i].name {
                tags[i].name = name
                saveTags()
            }
            TrialLog.shared.add(.ready, tag: tags[i].name, tags[i].info + " 切断理由 \(value[6])")
            write([Op.guardStart], to: p)
            if let event = characteristic(UUIDs.event, in: UUIDs.service, of: p) {
                p.setNotifyValue(true, for: event)
                eventReads.insert(p.identifier)
                p.readValue(for: event)
            }
        case UUIDs.event:
            handleEvent(value, from: p)
        default:
            break
        }
    }

    func peripheral(_ p: CBPeripheral, didUpdateNotificationStateFor c: CBCharacteristic, error: Error?) {
        if let error { report(error, p, "購読") }
    }

    func peripheral(_ p: CBPeripheral, didWriteValueFor c: CBCharacteristic, error: Error?) {
        if let error { report(error, p, "書き込み") }
        if let i = index(p.identifier), tags[i].resting, p.state == .connected {
            central?.cancelPeripheralConnection(p)
        }
    }

    func peripheral(_ p: CBPeripheral, didReadRSSI RSSI: NSNumber, error: Error?) {
        if error == nil, let i = index(p.identifier) { tags[i].rssi = RSSI.intValue }
    }
}
