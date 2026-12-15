# Musical data and ownership

| Object | Stored in | Important distinction |
|---|---|---|
| Song | `seq.song` | A list of sequence numbers and repeat counts. Editing the referenced sequence changes every occurrence. |
| Sequence | `seq.sequence` | Holds timing, length, loop and 99 tracks. A project has 99 sequences. |
| Track | `seq_track` | Owns sorted note and automation arrays. A drum track selects a kit. A MIDI channel and program change have separate fields. |
| Program | `os.programs` | One of 24 sets of 128 pads. Type selects drums, S600 or MULTI. |
| Pad | `os_pad` | References audio and stores playback parameters, S600 settings and optional keygroups. Onsets and waveform peaks support editing. |
| Sound | `sample` | Shared interleaved floats, sample rate, channel count and frame count. Different pads can reference one sound. |

## Example

A01 in program 2 means bank A, pad 1 in the second program. Its zero-based drum engine slot is 128. The corresponding S600 slot adds `ENGINE_S600`. Two tracks referencing this program both use its pad settings. The track fader affects only that track. Pad and track send levels combine on V2.2 buses A–C.

`os_set_program` keeps the active program and the `pads` pointer together. Use `os_pad_push` after a parameter change to send the effective settings and refresh related layers. MULTI keygroups refer to one-based pad numbers, with zero for no zone. Inspect `build_keymap` if an instrument plays a different sound from a pad.

## Lifetimes

Pads, memory entries and undo snapshots can keep sounds alive. The UI retires a released sample through the engine so audio can finish with it. Never free a borrowed voice pointer. The snapshot helper in [seq_snapshot.c](../os/seq_snapshot.c) owns copied notes and automation. It deliberately starts without live transport, MIDI callbacks or an inherited mutex. The renderer borrows audio separately. See [storage](storage.md) for how shared sounds round-trip.
