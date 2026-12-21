# Read a project tree and selected event counts

A mod needs to list the contents of a collapsed folder and tell which MIDI
part has a selection. Expanding folders or changing the selection would
disturb the user's view. The [existing trackList call](../../../sdk/include/cubays/cubays.h#L1288-L1299)
covers listed tracks. The proposed [read-only table](service_project_tree.h)
adds hierarchy and aggregate counts. It leaves the SDK and loader unchanged.

## Reading a consistent view

1. Guard every slot with `CU_SVC_HAS_FN`. On the UI thread zero the output
   structs and set structSize to their byte size. Take one snapshot for the
   active project. It reports the total track count and an opaque revision.
2. Call trackAt in project order, from zero up to the count exclusive. A
   parent precedes its descendants. A root has parent zero. A track key is
   unique within the snapshot. Use the revision and key together, never
   a name, row number, pointer or a presumed CuTrack conversion.
3. A hidden flag describes the track's own visibility setting. An ancestor's
   collapsed flag is independent. Include both hidden and nested tracks.
   Query names only when needed for local display. The optional name call
   reports the required UTF-8 bytes including the trailing NUL on SHORT.
4. With HAS_PART_COUNT, request MIDI parts in ascending start order, breaking
   ties by project order. Report selection, total and selected note counts
   and controller event counts. With HAS_LANES, query volume, pan or mute.
   Distinguish unavailable data, absent lanes and existing empty lanes.
   No note payloads, timestamps, automation values or audio are returned.

Use outputs only on OK, except for size reporting. Discard the view on
STALE. A missing capability or exceeded resource limit must never look like
a zero count or complete tree. A listed-only fallback may be shown if
explicitly identified as partial.

## Provider requirements and evidence

Bind the revision to the caller, active project and observed data. Invalidate
on hierarchy, visibility, naming, selection or counted content changes,
owner teardown and project switch. Avoid large UI-thread walks on every
request. Bound work and return BUSY or UNAVAILABLE when a coherent answer
cannot be produced. No focus, selection, visibility, transport or edit calls.

The [bridge traversal](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/cubase/project_api.h#L115-L121),
[count queries](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/cubase/timeline.inc#L173-L220) and
[manifest](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/classic/cubase.json) motivate this proposal.
The offline fixture checks two nested folders, duplicate names, hidden
tracks, part and lane summaries and stale reads. Actual visibility flags,
hierarchy completeness and revision tracking still need host verification.
Could hierarchy and counts be enabled independently on each verified build?

## Run the offline test

From the repository root in an x64 MSVC developer shell, use either command pair.

~~~powershell
cl /nologo /utf-8 /W4 /WX /TC /std:c11 /I sdk/include docs/proposals/project-tree/contract_test.c /Fe:project-tree-c.exe
.\project-tree-c.exe
cl /nologo /utf-8 /W4 /WX /TP /std:c++20 /EHsc /I sdk/include docs/proposals/project-tree/contract_test.c /Fe:project-tree-cpp.exe
.\project-tree-cpp.exe
~~~
