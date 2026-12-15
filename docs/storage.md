# Storage and recovery

The normal card root is `MPC600S/`. Locations can change in Save/Load. Follow `type_dir` and `item_path` in [disk.c](../os/disk.c) when investigating an unexpected destination.

| Native type | Contents |
|---|---|
| Project and autoload | `project.bin` with M6P1 signature, programs, memory, sequences, songs, settings, mute state and effects. Audio lives in `samples/NNN.wav`. |
| Program | `program.bin` with M6G1 signature plus its samples folder |
| Sequence | M6S1 file with track data and an optional master settings line |
| Sound | Float WAV inside native saves, PCM WAV or SND for interchange |

## Saving

The disk page calls `save_folder` for native project, autoload and program saves. It builds a sibling folder, writes each shared sound once, then moves an existing destination aside and promotes the finished folder. The low-level serializers write inside a supplied directory. Use the page transaction for replacement. Existing recovery copies are preserved under their old names. The swap requires space for both versions.

`save_open` and `save_close` stage audio files next to the destination. Check writes, flush, sync, close and rename. A failed write removes only the staged file. Progress reports synchronized sound bytes, independent of the final folder rename. Wait for the saved message before removing a card.

After power loss, preserve the card contents before recovery. Look for the original folder, a sibling ending in `.old` or `.old.N`, and unfinished `.tmp.*` entries. Keep each descriptor with its sample folder. Validate a copy on another card before deleting anything. The folder swap has two renames and cannot guarantee recovery from a physical card fault.

## Loading

The native project reader prepares programs, sample references and event arrays before replacing live state. It accepts older files ending at optional section boundaries. A short read within a metadata section fails the load. Native projects and programs keep each WAV index in place even when decoding fails. Affected pads stay empty and unavailable memory entries are skipped. The load message counts unavailable WAVs once per file. Save recovered work under a new name until you have restored the originals. Native program and sequence readers also stage their data. Explicit Clear all on external imports can clear memory before conversion starts.

Both browsers list up to 2,048 entries. Sample Select hands non-audio files to LOAD and returns after the operation. For a Clear all prompt, B2 skips the preliminary clear. Loading a project still replaces the current project. XPM imports prepare all available pads before replacing the chosen program. If none can play, the current program, undo history and track assignment stay intact. A partially playable kit still loads and reports missing audio.

LOAD preserves directory entries up to 255 bytes, including the extension and its original case. Both browser modes use the same path for preview, load, rename and delete. The LCD shows both ends of long names. Entries exceeding the filename or path buffers are omitted.

## Export

The disk worker chooses files from a private sequence snapshot. Each [render](../os/export.c) owns playback state. Each stem keeps the initial mute and solo state and other tracks’ shared automation, including track solo and pad mute and solo. The renderer removes other tracks’ notes and track mute events. WAV output streams in 128-frame blocks matching live note release timing with a two-second tail. The previous twenty-minute cutoff is gone. Standard RIFF sizes and available card space still limit output. A failed file leaves its previous version in place. A multi-file export can keep completed files and report an incomplete export.

A successful sequence or song folder export records output names, sizes and modification times in `.mpc600s-export`. After all requested WAVs render successfully, a renamed track replaces its earlier file if the old size and modification time still match. Unwritten slots retain their files and manifest entries, including a previous mix or stems omitted on this pass. Older exports without this list keep unrecognized files. Files at the exact new output names are replaced as usual. The list uses the same synced save helper as the WAVs. The folder as a whole is not an atomic transaction.

See [testing](testing.md) for recovery checks and [known limitations](known-issues.md) for unverified hardware behavior.


## FX chain files

Version 2 of `.fxc` and `.tfx` stores the kind followed by nine rows. Each row holds an effect ID, its control count and the values in their native ranges. Version 1 has three values per row and uses defaults for any additional controls. The loader validates all rows before applying a chain. Unknown effects are counted and skipped. V2.2 routing accepts only the first three input slots and requires CLASSIC for track chains.
