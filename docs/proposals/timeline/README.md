# Proposal for editing existing lanes and MIDI parts

The [experimental table](service_timeline.h) gives a caller one way to
preview and verify a bounded edit on one existing target. It lives outside
the SDK and registers nothing. New notes, articulation mappings, plug-in
gestures, playback, audio access and project saves are outside its scope.

## Three edit types

| Target | Input | Refuse when |
| --- | --- | --- |
| Existing track volume, pan or mute lane | 2–32 points in absolute project milliseconds or ticks. Values are normalized in billionths. Mute accepts only the endpoints. | The lane is absent, a converted time exceeds 24 h or spacing after conversion is under 1 ms. |
| Selected notes in one MIDI part | Signed shift, length change in ticks and velocity change, applied together. | Empty selection, nonpositive duration, velocity outside 1–127, a note leaves the part or a new overlap occurs on the same pitch and channel. |
| One MIDI CC on one channel in one part | 2–32 explicit points at absolute project ticks. Controller allowlist in the header, channel 0–15 and value 0–127. | There are no notes on that channel, a point falls outside the part or the controller is unsupported. |

One quarter note equals 480 ticks. The provider must bind the preview to
the project's tempo map and verify all conversions. No implicit interpolation
of CC events. The caller supplies every event. For lanes and CC, default to
rejecting a timestamp collision after host conversion. With explicit replace,
remove only the matching points in the closed interval from the first to the
last input point. Preserve all unrelated events, including adjacent points,
other controllers and other channels. Reject ambiguous rounding.

## Provider contract

1. Initialize only on verified builds. Guard every slot with `CU_SVC_HAS_FN`.
   Set each caller-owned structSize to its byte size and zero unused fields.
   Only use outputs on OK. Refuse unsafe transport, undo or conflicting edits.
2. Resolve exactly one editable target from the current selection. The opaque
   key and revision identify the owner generation, active project, target,
   selection, clock and original content. Never expose pointers as keys.
3. Prepare validates the whole change, copies inputs, retains the expected
   before/after state and returns counts plus an expiring ticket. No mutation.
   The client displays the exact target, units, range, counts, replacement
   policy and mode for approval. A preview alone never authorizes a commit.
4. Consume a matching ticket once, including a failed attempt. Revalidate
   immediately before the first mutation. One undo group covers one edit.
   Compare the complete result with the expected state, including unchanged
   events. Only reverse a group provably owned by that operation. Report
   ROLLED_BACK after verified recovery from failure or CHECK on any doubt.
   Never issue an unqualified global undo or automatically retry.
5. APPLY_THEN_UNDO is a separate, real write followed by verified restoration,
   for disposable test projects only. It can affect redo history. Reject
   unsupported modes before writing. Discard unused plans on cancellation,
   timeout, project switch, owner disconnect, before-stop and shutdown.

## Scope of evidence

The legacy bridge's [lane edits](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/cubase/timeline.inc),
[MIDI edits](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/cubase/midi.inc) and
[touchpoint manifest](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/classic/cubase.json) motivate this narrower
interface. Its native target was Cubase 16.0.5.174. The fixture models a
single track with a volume lane and one MIDI part, integer times and a fixed
neighbouring note. It tests stale tickets, conflicts, copied plans, CC scope,
undo and verification failures. It cannot verify actual timing, undo
isolation or host compatibility. Would separate providers for track lanes
and MIDI parts be easier to maintain while sharing the preview lifecycle?

## Run the offline test

From the repository root in an x64 MSVC developer shell, use either command pair.

~~~powershell
cl /nologo /utf-8 /W4 /WX /TC /std:c11 /I sdk/include docs/proposals/timeline/contract_test.c /Fe:timeline-c.exe
.\timeline-c.exe
cl /nologo /utf-8 /W4 /WX /TP /std:c++20 /EHsc /I sdk/include docs/proposals/timeline/contract_test.c /Fe:timeline-cpp.exe
.\timeline-cpp.exe
~~~
