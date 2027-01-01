import Foundation
import WatchKit
import os

/// 試作 1（`docs/trial-1.md`）の設定。計測が終わったら `Trial/` ごと削除する。
enum TrialConfig {

    /// true にすると、本体ではなく試作の画面が出る。G0 のスパイクより優先する。
    static let enabled = true

    /// わざとした切断を待つ秒数。タグの `CONFIG_TAG_ACK_TIMEOUT_S` と合わせる。
    static let ackTimeout: TimeInterval = 5
    /// これを過ぎてもつながらなければ「見守れていません」とする。
    static let unwatchedAfter: TimeInterval = 30
    /// 起床の試験で、次の Event までの秒数。アプリが休止する時間を取る。
    static let cycleDelay: UInt8 = 60
    static let cycleCount = 20

    static let maxLines = 4000
    static let restoreIdentifier = "com.turetette.watch.trial.central"
    static let logSubsystem = "com.turetette.watch.trial"
}

/// 試作 1 の記録。アプリが終了しても残るよう、その場でファイルに書き足す。
final class TrialLog {

    static let shared = TrialLog()

    enum Kind: String, Codable {
        case note, connect, ready, disconnect, event, wakeByNotify, wakeByDisconnect
        case reconnect, limit, unwatched, slotFilled, budget, alarm, error
    }

    struct Entry: Codable, Identifiable {
        var id = UUID()
        let at: Date
        let kind: Kind
        let tag: String
        /// 測った時間（ミリ秒）。無い項目は nil。
        let ms: Int?
        let background: Bool
        let detail: String
    }

    private static let osLog = Logger(subsystem: TrialConfig.logSubsystem, category: "trial1")

    private(set) var entries: [Entry] = []
    private let url: URL

    private init() {
        url = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("trial1.jsonl")
        if let text = try? String(contentsOf: url, encoding: .utf8) {
            let decoder = JSONDecoder()
            entries = text.split(separator: "\n").suffix(TrialConfig.maxLines)
                .compactMap { try? decoder.decode(Entry.self, from: Data($0.utf8)) }
        }
    }

    /// メインスレッドから呼ぶ（CoreBluetooth のデリゲートもメインで動かしている）。
    func add(_ kind: Kind, tag: String = "-", ms: Int? = nil, _ detail: String = "") {
        let background = WKApplication.shared().applicationState != .active
        let entry = Entry(at: Date(), kind: kind, tag: tag, ms: ms, background: background, detail: detail)
        entries.append(entry)
        if entries.count > TrialConfig.maxLines {
            entries.removeFirst(entries.count - TrialConfig.maxLines)
        }
        append(entry)
        Self.osLog.notice("\(Self.line(entry), privacy: .public)")
    }

    func clear() {
        entries = []
        try? FileManager.default.removeItem(at: url)
        add(.note, "記録を消去")
    }

    /// Mac の `log` コマンドや Console で読めるよう、全件を流し直す。
    func dumpToOSLog() {
        Self.osLog.notice("---- 記録 \(self.entries.count) 件ここから ----")
        for line in summaryLines() { Self.osLog.notice("\(line, privacy: .public)") }
        for entry in entries { Self.osLog.notice("\(Self.line(entry), privacy: .public)") }
        Self.osLog.notice("---- 記録ここまで ----")
    }

    // MARK: 集計

    /// 仕様書 §9.1 の番号ごとの、いまの結果。背景で起きたものだけを数える。
    func summaryLines() -> [String] {
        let background = entries.filter { $0.background }
        let byDisconnect = background.filter { $0.kind == .wakeByDisconnect }
        let byNotify = background.filter { $0.kind == .wakeByNotify }
        let reconnects = background.filter { $0.kind == .reconnect }
        let slots = entries.filter { $0.kind == .slotFilled }

        var out = [
            "T1-1 切断で起きた \(Self.stat(byDisconnect, within: 10_000))",
            "T1-1 通知で起きた \(byNotify.count) 回",
        ]
        for tag in Set(reconnects.map(\.tag)).sorted() {
            out.append("T1-2 再接続 \(tag) \(Self.stat(reconnects.filter { $0.tag == tag }, within: 30_000))")
        }
        out.append("T1-4 上限エラー \(entries.filter { $0.kind == .limit }.count) 回 / "
                   + "見守れていません \(entries.filter { $0.kind == .unwatched }.count) 回")
        out.append("T1-5 空いた枠へ接続 \(Self.stat(slots, within: 60_000))")
        out.append("背景の回数の警告 \(entries.filter { $0.kind == .budget }.count) 回")
        return out
    }

    private static func stat(_ list: [Entry], within limit: Int) -> String {
        let ms = list.compactMap(\.ms).sorted()
        guard let worst = ms.last else { return "0 回" }
        let ok = ms.filter { $0 <= limit }.count
        return "\(ms.count) 回（\(limit / 1000) 秒以内 \(ok)）中央 \(ms[ms.count / 2]) ms 最大 \(worst) ms"
    }

    static func line(_ e: Entry) -> String {
        let f = DateFormatter()
        f.dateFormat = "MM-dd HH:mm:ss.SSS"
        let ms = e.ms.map { " \($0)ms" } ?? ""
        return "\(f.string(from: e.at)) \(e.background ? "背景" : "前面") \(e.kind.rawValue) [\(e.tag)]\(ms) \(e.detail)"
    }

    private func append(_ entry: Entry) {
        guard var data = try? JSONEncoder().encode(entry) else { return }
        data.append(0x0A)
        if let handle = try? FileHandle(forWritingTo: url) {
            defer { try? handle.close() }
            _ = try? handle.seekToEnd()
            try? handle.write(contentsOf: data)
        } else {
            // 画面がロックされていても背景から書けるようにする
            try? data.write(to: url, options: .completeFileProtectionUntilFirstUserAuthentication)
        }
    }
}
