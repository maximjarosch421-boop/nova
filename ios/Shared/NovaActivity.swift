import Foundation
#if canImport(ActivityKit)
import ActivityKit

/// Daten für Dynamic Island und Sperrbildschirm (von App und Widget gemeinsam benutzt)
@available(iOS 16.1, *)
struct NovaAttributes: ActivityAttributes {
    public struct ContentState: Codable, Hashable {
        var mode: String
        var modeId: Int
        var battery: Int
        var volt: Double
        var alarm: Bool
    }
    var name: String
    var start: Date
}
#endif

enum NovaSymbols {
    static func symbol(_ m: Int, alarm: Bool) -> String {
        if alarm { return "light.beacon.max.fill" }
        switch m {
        case 0: return "lightbulb.slash"
        case 1: return "arrowshape.left.fill"
        case 2: return "arrowshape.right.fill"
        case 3: return "exclamationmark.triangle.fill"
        case 8, 9, 10: return "lightbulb.fill"
        case 16: return "music.note"
        default: return "sparkles"
        }
    }
}
