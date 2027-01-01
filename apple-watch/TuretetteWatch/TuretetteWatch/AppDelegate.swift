import WatchKit
import UserNotifications

/// WKApplicationDelegate
///
/// バックグラウンドタスクの受け口として機能する。
/// Manager との結合は NotificationCenter 経由で疎結合に保ち、
/// Manager インスタンスを直接保持しない。
///
/// ## バックグラウンド処理の流れ
/// ```
/// OS (15分ごと)
///   └─ WKApplicationRefreshBackgroundTask
///        └─ NotificationCenter.post(.backgroundBLECheckRequested)
///             └─ BLEManager: RSSI 単発チェック
///                  └─ 圏外なら UNUserNotificationCenter で通知発火
///
/// BLE Characteristic 変化 (OS が自動トリガー, watchOS 9+, Series 6 以降)
///   └─ WKBluetoothAlertRefreshBackgroundTask
///        └─ NotificationCenter.post(.backgroundBLEAlertReceived)
///             └─ BLEManager: 切断状態を評価してローカル通知発火
/// ```
/// - Note: WKBluetoothAlertRefreshBackgroundTask は watchOS 9 以降かつ
///   Apple Watch Series 6 以降が必要。Apple Watch SE 系では受信できない場合がある。
///   切断検知は CBCentralManagerDelegate.didDisconnectPeripheral でも行われる。
final class AppDelegate: NSObject, WKApplicationDelegate {

    // MARK: - App Lifecycle

    func applicationDidFinishLaunching() {
        UNUserNotificationCenter.current().delegate = self
        registerAlarmCategory()
        requestNotificationPermission()
        scheduleBackgroundRefresh()
        // 背景で起こされたときは画面が出ないので、ここで始める
        if TrialConfig.enabled { TrialCentral.shared.start() }
    }

    func applicationWillResignActive() {
        // フォアグラウンドを離れる際に次回リフレッシュを確実に予約する
        scheduleBackgroundRefresh()
    }

    func applicationDidBecomeActive() {
        // フォアグラウンドに戻った際、AlarmManager にハプティクス再開を通知
        NotificationCenter.default.post(name: .appDidBecomeActive, object: nil)
    }

    // MARK: - Background Task Handler

    /// watchOS のバックグラウンドタスクをすべてここで受け取る。
    /// - Important: 受け取った全タスクで必ず setTaskCompleted() を呼ぶこと。
    ///   完了させないと以降のバックグラウンド起動が制限される。
    func handle(_ backgroundTasks: Set<WKRefreshBackgroundTask>) {
        for task in backgroundTasks {

            // 試作 1: 再接続とサービスの読み直しが済むまで、少し待ってから完了させる
            if TrialConfig.enabled, !(task is WKSnapshotRefreshBackgroundTask) {
                TrialCentral.shared.connectAll()
                if task is WKApplicationRefreshBackgroundTask { scheduleBackgroundRefresh() }
                DispatchQueue.main.asyncAfter(deadline: .now() + 8) { task.setTaskCompletedWithSnapshot(false) }
                continue
            }

            // G0 スパイク中は計測側がタスクの完了まで握る（実行枠の長さを測るため）。
            // 計測が終わったらこの 1 ブロックを削除する。
            if SpikeRunner.shared.handle(task) { continue }

            switch task {

            case let appRefreshTask as WKApplicationRefreshBackgroundTask:
                handleAppRefresh(appRefreshTask)

            case let bluetoothTask as WKBluetoothAlertRefreshBackgroundTask:
                handleBluetoothAlert(bluetoothTask)

            case let snapshotTask as WKSnapshotRefreshBackgroundTask:
                // コンプリケーション/スナップショットの更新
                snapshotTask.setTaskCompleted(
                    restoredDefaultState: true,
                    estimatedSnapshotExpiration: .distantFuture,
                    userInfo: nil
                )

            default:
                // 未知のタスクも必ず完了させる
                task.setTaskCompletedWithSnapshot(false)
            }
        }
    }

    // MARK: - Background Refresh Scheduling

    /// 次回 Background App Refresh を 15 分後にスケジュールする。
    /// - Note: OS は battery・activity の状態により実際の起動時刻を調整する。
    ///   希望した通りの間隔で起動されるとは限らない。
    func scheduleBackgroundRefresh() {
        let preferredDate = Date(timeIntervalSinceNow: 15 * 60)
        WKApplication.shared().scheduleBackgroundRefresh(
            withPreferredDate: preferredDate,
            userInfo: nil
        ) { error in
            if let error = error {
                print("[AppDelegate] Background refresh schedule failed: \(error.localizedDescription)")
            }
        }
    }

    // MARK: - Private Task Handlers

    private func handleAppRefresh(_ task: WKApplicationRefreshBackgroundTask) {
        // BLEManager に RSSI の単発チェックを依頼
        NotificationCenter.default.post(name: .backgroundBLECheckRequested, object: nil)

        // アラーム中なら通知の連投を補充する（1 バッチは約 4 分で尽きる、§7 段階2）
        NotificationCenter.default.post(name: .alarmRefillRequested, object: nil)

        // 次回リフレッシュをスケジュールしてからタスクを完了
        scheduleBackgroundRefresh()
        task.setTaskCompletedWithSnapshot(false)
    }

    private func handleBluetoothAlert(_ task: WKBluetoothAlertRefreshBackgroundTask) {
        // BLE Characteristic 変化 / アラート発生 → BLEManager に状態評価を依頼
        // watchOS 9+、Apple Watch Series 6 以降でのみトリガーされる
        NotificationCenter.default.post(name: .backgroundBLEAlertReceived, object: nil)
        task.setTaskCompletedWithSnapshot(false)
    }

    // MARK: - Notification Permission

    private func requestNotificationPermission() {
        UNUserNotificationCenter.current().requestAuthorization(
            options: [.alert, .sound, .badge]
        ) { granted, error in
            if let error = error {
                print("[AppDelegate] Notification permission error: \(error.localizedDescription)")
            }
            print("[AppDelegate] Notification permission granted: \(granted)")
        }
    }

    // MARK: - Alarm Notification Category

    /// 通知から直接「停止」を押せるようにする（§2.4）。
    /// アプリを開かなくても止められるので、鳴りっぱなしを確実に終わらせられる。
    private func registerAlarmCategory() {
        let stop = UNNotificationAction(
            identifier: AlarmManager.stopActionIdentifier,
            title: "停止",
            options: [.destructive, .authenticationRequired]
        )
        let category = UNNotificationCategory(
            identifier: AlarmManager.categoryIdentifier,
            actions: [stop],
            intentIdentifiers: [],
            options: [.customDismissAction]
        )
        UNUserNotificationCenter.current().setNotificationCategories([category])
    }
}

// MARK: - UNUserNotificationCenterDelegate

extension AppDelegate: UNUserNotificationCenterDelegate {

    /// 前面にいる間も通知を出す。出さないと、前面でアラームが鳴っていることが分からない。
    func userNotificationCenter(
        _ center: UNUserNotificationCenter,
        willPresent notification: UNNotification,
        withCompletionHandler completionHandler: @escaping (UNNotificationPresentationOptions) -> Void
    ) {
        completionHandler([.banner, .sound])
    }

    /// 通知への操作を受け取る。
    /// - 「停止」アクション → アラームを止める
    /// - 通知本体をタップ → アプリが前面化し、`appDidBecomeActive` 経由で §7 段階3 が始まる
    func userNotificationCenter(
        _ center: UNUserNotificationCenter,
        didReceive response: UNNotificationResponse,
        withCompletionHandler completionHandler: @escaping () -> Void
    ) {
        switch response.actionIdentifier {
        case UNNotificationDismissActionIdentifier where TrialConfig.enabled:
            break // 通知を消しただけでは止めない（仕様書 §6）
        case AlarmManager.stopActionIdentifier, UNNotificationDismissActionIdentifier:
            NotificationCenter.default.post(name: .alarmStopRequested, object: nil)
        default:
            break
        }
        completionHandler()
    }
}
