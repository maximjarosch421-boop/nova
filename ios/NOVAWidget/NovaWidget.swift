import WidgetKit
import SwiftUI
import ActivityKit

private let blue = Color(red: 0.30, green: 0.55, blue: 1.0)
private let orange = Color(red: 1.0, green: 0.48, blue: 0.0)

@main
struct NovaWidgetBundle: WidgetBundle {
    var body: some Widget { NovaLive() }
}

struct NovaLive: Widget {
    var body: some WidgetConfiguration {
        ActivityConfiguration(for: NovaAttributes.self) { ctx in
            // Sperrbildschirm
            HStack(spacing: 14) {
                Image(systemName: NovaSymbols.symbol(ctx.state.modeId, alarm: ctx.state.alarm))
                    .font(.system(size: 26, weight: .semibold))
                    .foregroundColor(tint(ctx.state))
                    .frame(width: 44, height: 44)
                    .background(RoundedRectangle(cornerRadius: 10).fill(Color.white.opacity(0.08)))
                VStack(alignment: .leading, spacing: 2) {
                    Text(ctx.state.alarm ? "Alarm!" : ctx.state.mode).font(.headline).foregroundColor(.white)
                    Text("NOVA · " + ctx.attributes.name).font(.caption).foregroundColor(.gray)
                }
                Spacer()
                VStack(alignment: .trailing, spacing: 2) {
                    Text("\(ctx.state.battery) %").font(.title3.weight(.semibold)).foregroundColor(.white)
                    Text(ctx.attributes.start, style: .timer).font(.caption.monospacedDigit()).foregroundColor(.gray)
                }
            }
            .padding(16)
            .activityBackgroundTint(Color.black.opacity(0.85))
            .activitySystemActionForegroundColor(.white)
        } dynamicIsland: { ctx in
            DynamicIsland {
                DynamicIslandExpandedRegion(.leading) {
                    Image(systemName: NovaSymbols.symbol(ctx.state.modeId, alarm: ctx.state.alarm))
                        .font(.system(size: 24, weight: .semibold)).foregroundColor(tint(ctx.state)).padding(.leading, 4)
                }
                DynamicIslandExpandedRegion(.trailing) {
                    Text("\(ctx.state.battery) %").font(.title3.weight(.semibold)).padding(.trailing, 4)
                }
                DynamicIslandExpandedRegion(.center) {
                    Text(ctx.state.alarm ? "Alarm!" : ctx.state.mode).font(.headline).lineLimit(1)
                }
                DynamicIslandExpandedRegion(.bottom) {
                    HStack {
                        Text(String(format: "%.1f V", ctx.state.volt)).foregroundColor(.gray)
                        Spacer()
                        Text(ctx.attributes.start, style: .timer).monospacedDigit().foregroundColor(.gray)
                    }.font(.caption).padding(.horizontal, 6)
                }
            } compactLeading: {
                Image(systemName: NovaSymbols.symbol(ctx.state.modeId, alarm: ctx.state.alarm)).foregroundColor(tint(ctx.state))
            } compactTrailing: {
                Text("\(ctx.state.battery)%").font(.caption.weight(.semibold)).foregroundColor(blue)
            } minimal: {
                Image(systemName: NovaSymbols.symbol(ctx.state.modeId, alarm: ctx.state.alarm)).foregroundColor(tint(ctx.state))
            }
            .keylineTint(blue)
        }
    }

    private func tint(_ s: NovaAttributes.ContentState) -> Color {
        if s.alarm { return .red }
        switch s.modeId { case 1, 2, 3: return orange; case 0: return .gray; default: return blue }
    }
}
