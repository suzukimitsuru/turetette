import Foundation
import UserNotifications
import WatchKit
import Combine

/// 停止するまで続くアラームの試作（T1-6）。拡張ランタイムセッションは使わない。
///
/// | 時期 | 手段 |
/// |---|---|
/// | 最初の約 4 分 | 5 秒ごとの通知を 48 発 |
/// | その後、停止まで | 繰り返す通知。60 秒ごと、または毎分 0・10・…・50 秒 |
/// | アプリを開いている間 | 2 秒ごとの振動 |
final class TrialAlarm: ObservableObject {

    static let shared = TrialAlarm()

    enum Repeat: String { case every60 = "60 秒", every10 = "10 秒" }

    @Published private(set) var startedAt: Date?

    private static let prefix = "com.turetette.watch.trial.alarm."
    private static let activeKey = "trial.alarm.startedAt"
    private static let burstCount = 48
    private static let ids = (0..<burstCount).map { "\(prefix)burst.\($0)" }
        + ["\(prefix)every60"] + (0..<6).map { "\(prefix)every10.\($0)" }

    private var hapticTimer: Timer?
    private var cancellables = Set<AnyCancellable>()

    private init() {
        startedAt = UserDefaults.standard.object(forKey: Self.activeKey) as? Date
        NotificationCenter.default.publisher(for: .alarmStopRequested)
            .receive(on: DispatchQueue.main)
            .sink { [weak self] _ in self?.stop() }
            .store(in: &cancellables)
        NotificationCenter.default.publisher(for: .appDidBecomeActive)
            .receive(on: DispatchQueue.main)
            .sink { [weak self] _ in self?.startHapticsIfNeeded() }
            .store(in: &cancellables)
    }

    func start(_ mode: Repeat) {
        stop()
        let now = Date()
        startedAt = now
        UserDefaults.standard.set(now, forKey: Self.activeKey)
        TrialLog.shared.add(.alarm, "開始 \(mode.rawValue)ごと")

        for i in 0..<Self.burstCount {
            add(Self.ids[i], UNTimeIntervalNotificationTrigger(timeInterval: 1 + Double(i) * 5, repeats: false))
        }
        switch mode {
        case .every60:
            add("\(Self.prefix)every60", UNTimeIntervalNotificationTrigger(timeInterval: 60, repeats: true))
        case .every10:
            // 秒だけを指定すると毎分その秒に出る。6 件で 10 秒ごとになる見込み（実機で確かめる）
            for i in 0..<6 {
                add("\(Self.prefix)every10.\(i)",
                    UNCalendarNotificationTrigger(dateMatching: DateComponents(second: i * 10), repeats: true))
            }
        }
        startHapticsIfNeeded()
    }

    func stop() {
        let center = UNUserNotificationCenter.current()
        center.removePendingNotificationRequests(withIdentifiers: Self.ids)
        center.removeDeliveredNotifications(withIdentifiers: Self.ids)
        hapticTimer?.invalidate()
        hapticTimer = nil
        if let startedAt {
            TrialLog.shared.add(.alarm, ms: Int(Date().timeIntervalSince(startedAt) * 1000), "停止")
        }
        startedAt = nil
        UserDefaults.standard.removeObject(forKey: Self.activeKey)
    }

    /// 出来事を 1 回だけ知らせる。切断で起きた背景の枠で通知を出せるかの確認を兼ねる。
    func notifyOnce(title: String, body: String) {
        let content = UNMutableNotificationContent()
        content.title = title
        content.body = body
        content.sound = .default
        UNUserNotificationCenter.current().add(
            UNNotificationRequest(identifier: UUID().uuidString, content: content, trigger: nil)
        ) { Self.report($0) }
    }

    private func add(_ id: String, _ trigger: UNNotificationTrigger) {
        let content = UNMutableNotificationContent()
        content.title = "試験のアラーム"
        content.body = "停止を押すまで続きます"
        content.sound = .default
        content.categoryIdentifier = AlarmManager.categoryIdentifier
        content.threadIdentifier = "turetette.trial.alarm"
        content.interruptionLevel = .timeSensitive
        UNUserNotificationCenter.current().add(
            UNNotificationRequest(identifier: id, content: content, trigger: trigger)
        ) { Self.report($0) }
    }

    private static func report(_ error: Error?) {
        guard let error else { return }
        DispatchQueue.main.async { TrialLog.shared.add(.error, "通知 \(error.localizedDescription)") }
    }

    private func startHapticsIfNeeded() {
        guard startedAt != nil, hapticTimer == nil else { return }
        // アプリが休止するとタイマーも止まり、通知だけになる
        hapticTimer = Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { _ in
            guard WKApplication.shared().applicationState == .active else { return }
            WKInterfaceDevice.current().play(.notification)
        }
    }
}
