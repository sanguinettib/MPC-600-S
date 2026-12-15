"""Compare deterministic 320x240 LCD renders with reviewed pixel hashes."""
import argparse
import hashlib
import json
from pathlib import Path

BASELINE = Path(__file__).with_name("ui-baseline.json")
# These pages have XL-specific geometry or labels close to the edge of a row.
ALIGNMENT = (
    "disk_browse", "disk_browse_shift", "disk_preview", "disk_preview_off",
    "disk_load_program", "disk_clear_ask", "disk_xpm_yes",
    "zones_assign", "zones_edit", "zones_zoom",
    "program", "rack", "rack_sends", "rack_sends_shift", "rename",
    "seq_ask_bars", "seq_ask_bpm", "song", "pad_notes", "multi_map",
    "effects_ask_clear", "disk_delete", "inserts_empty", "inserts_reverb",
    "step_edit", "step_grid", "step_grid_levels", "step_grid_midi",
    "step_grid_chord", "step_grid_play", "grid_8rows", "grid_nudge",
    "usb_outs", "usb_outs_tracks", "repeat_keys", "usb_data_ask",
)
SCREENS = (
    "main_playing", "xl_main", "timing_correct", "sample",
    "track_mute", "mixer_pads", "simple_mixer", "xl_mixer",
    "disk_save", "new_project_ask", "prefs6", "record",
) + ALIGNMENT


def fingerprint(path):
    image = path.read_bytes()
    header = b"P6\n320 240\n255\n"
    if not image.startswith(header) or len(image) != len(header) + 320 * 240 * 3:
        raise ValueError(f"Invalid LCD image: {path}")
    pixels = image[len(header):]
    # Save shows a randomly named temporary directory just above the bottom rule.
    if path.stem == "disk_save":
        pixels = pixels[:13 * 16 * 320 * 3]
    # LOAD shows a different temporary folder on row 3 on each run.
    if path.stem in ("disk_browse", "disk_browse_shift", "disk_preview", "disk_preview_off"):
        row = 16 * 320 * 3
        pixels = pixels[:3 * row] + pixels[4 * row:]
    # The CPU meter on Insert Effects varies with host load. Keep the keys, track and heading.
    if path.stem in ("inserts_empty", "inserts_reverb"):
        pixels = pixels[:48 * 320 * 3]
    return hashlib.sha256(pixels).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("shots", type=Path)
    parser.add_argument("--update", action="store_true", help="record reviewed renders")
    args = parser.parse_args()
    actual = {name: fingerprint(args.shots / (name + ".ppm")) for name in SCREENS}
    xl = args.shots.with_name(args.shots.name + "-xl")
    actual.update({"xl/" + name: fingerprint(xl / (name + ".ppm")) for name in ALIGNMENT})
    if args.update:
        BASELINE.write_text(json.dumps(actual, indent=2) + "\n")
        return
    expected = json.loads(BASELINE.read_text())
    changed = sorted(k for k in actual.keys() | expected.keys() if actual.get(k) != expected.get(k))
    if changed:
        raise SystemExit(f"Review changed screens in {args.shots}: {', '.join(changed)}")
    print(f"{len(actual)} LCD renders match the baseline")


if __name__ == "__main__":
    main()
