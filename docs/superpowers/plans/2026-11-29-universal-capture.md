# Single audio capture hook

Goal: capture Ogg, FLAC, SpAC/AAC and MP3 at the already audited shared decoder dispatcher. Keep existing publication, validation, AAC tail handling, update blocking and playback identity behavior.

Use the dispatcher's consumed compressed-input span. Copy bounded chunks to the existing queue; identify the format and frame Ogg pages on the worker. Reuse the existing codec parsers and publication path. The dispatcher context is the decoder owner, avoiding codec-specific pointer offsets. Keep the playback identity hook separate; it does not capture audio.

The alternative vtable prototype does not prove its candidate's ABI and only logs. Extending it would add discovery uncertainty without reducing the capture-hook count compared with the existing dispatcher.

Implementation and checks:
- [x] Reproduce missing AAC/FLAC/Ogg capture through the shared hook in the Windows fixture.
- [x] Add bounded worker routing, split-header/page handling, direct ownership, format preferences and invalid-span/queue-loss handling.
- [x] Make the dispatcher the required capture hook; remove codec-specific hook installation and discovery dependencies.
- [x] Replay real diagnostic inputs; check complete output, truncation/corruption rejection, epochs and reused contexts.
- [x] Run native and relevant Windows suites, build, independently review, and report live-testing limits.

Constraints: local work only; preserve user checkouts and installed tested build. Do not control playback. Unknown layouts fail capture discovery rather than guessing. One capture hook does not imply one hook for the whole app or future-version compatibility.
