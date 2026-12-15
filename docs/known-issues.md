# Open checks and limitations

| Area | Remaining risk | Next useful check |
|---|---|---|
| Device performance | FIXED playback and high-pitched VARIABLE playback cost more than native playback. Snapshot allocation and copying still hold the sequencer lock briefly. | Compare maximum render duration and skips on the device during project saves and MIDI overdub. |
| USB | The host checks sample conversion and indexing. They do not simulate USB scheduling, reconnects or clock drift. | Run continuous capture through the former 27-hour rollover point and inspect fill and gap counters. |
| Card recovery | Power loss between folder renames may leave the backup under a recovery name. | Exercise [recovery](storage.md) with disposable media. |
| Native compatibility | Optional sections have no final checksum. A file cut exactly at an older format boundary can look complete. Staging requires enough RAM for the old and new projects. | Round-trip older projects and measure peak memory on large sessions. |
| External file formats | Explicit Clear all can precede third-party parsing. Multi-file interchange saves and exports can finish only some files. | Save the active project first and validate each destination after an error. |
| Offline rendering | Events are frozen at export. Sounds are borrowed and effect settings are read per file. Routing changes at song boundaries are applied at render-block granularity. | Compare adjacent sequences with different EQ, sends, shared instruments and long tails. |
| Documentation | Upstream ASR-10 material describes an optional build. Release PDFs and videos can predate changes in this fork. | Generate a local manual from the same revision as the package. |
