# Interface conventions

Keep the existing hardware vocabulary and two-color 26 × 15 character display. Preserve muscle memory when improving an implementation.

- Keep Play/Record as home. Preserve physical shortcuts, B1–B3 alignment and the existing help mechanism. A fast Shift chord should not incur a delay.
- Show the affected object before an edit. Use Pad for a program pad, Trk for a sequence track and Pgm for the selected program. Preserve these distinctions on the 2000XL layout.
- Use the wheel helpers for fields and values, including VALUE and FIELD preferences. Recheck control pickup when changing bank, target, effect or mode.
- Give questions priority over status messages. Show the item and consequence. Keep cancel and confirm distinct. Show a failure when an operation fails.
- Verify the longest label, largest legal value, empty state and a rapidly repeated action. Check pad lights and return focus after a temporary page. Compare [rendered frames](testing.md) before accepting a layout change.
- Use V2.2 and CLASSIC for routing in player-facing text. Keep optional effects out of the base build's help. Update the manual, related help and navigation map together.

For a usability check, ask a new player and an experienced MPC user to adjust one snare, change its track level, mute during playback, save and reload. Note unintended sounds, mistaken targets, manual lookups and how each person recovers. Use these observations to choose the smallest useful change.
