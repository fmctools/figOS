// figOS Home: the HomeKit bridge for the figOS Home host (../README.md). An iOS app run on this Mac ("Designed for
// iPad"), because HomeKit is only open to an app signed with its entitlement; it loads HMHomeManager and serves a
// localhost-only API (Server.swift) that the Node host (../home.ts) turns into figOS Link messages.
import SwiftUI
import UIKit

@main
struct FigOSHomeApp: App {
    @StateObject private var home = HomeModel.shared
    @UIApplicationDelegateAdaptor private var delegate: AppDelegate

    var body: some Scene {
        WindowGroup {
            Text(home.status)
                .font(.system(size: 15))
                .padding(24)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .onAppear { sizeWindow() }
        }
    }

    private func sizeWindow() {
        for case let scene as UIWindowScene in UIApplication.shared.connectedScenes {
            scene.sizeRestrictions?.minimumSize = CGSize(width: 360, height: 120)
            scene.sizeRestrictions?.maximumSize = CGSize(width: 520, height: 160)
        }
    }
}

final class AppDelegate: NSObject, UIApplicationDelegate {
    private var task: UIBackgroundTaskIdentifier = .invalid

    func application(_ app: UIApplication, didFinishLaunchingWithOptions _: [UIApplication.LaunchOptionsKey: Any]? = nil) -> Bool {
        HomeModel.shared.start()
        Server.shared.start()
        // the bridge keeps serving while its window is behind others: ask for time when it's sent to the background
        NotificationCenter.default.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: .main) { [weak self] _ in
            guard let self, self.task == .invalid else { return }
            self.task = app.beginBackgroundTask(withName: "serve") { [weak self] in
                guard let self else { return }
                app.endBackgroundTask(self.task); self.task = .invalid
            }
        }
        NotificationCenter.default.addObserver(forName: UIApplication.willEnterForegroundNotification, object: nil, queue: .main) { [weak self] _ in
            guard let self, self.task != .invalid else { return }
            app.endBackgroundTask(self.task); self.task = .invalid
        }
        return true
    }
}
