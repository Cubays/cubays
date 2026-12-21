# Proposal for batch MIDI insertion

Can the core own insertion into one existing MIDI part and the corresponding undo group?
The [draft C11 adapter](service_midi_insert.h) and [offline test](contract_test.c) live
outside the SDK. No service is registered and no build or runtime file changes.

## Shared need

- [Cuantify](https://github.com/Cubays/cubays-cuantify) stamps a group of notes in the editor.
  Its [published touchpoints](../../MOD-TOUCHPOINTS.md) include the midi_insert category.
- [Cubase Codex Bridge](https://github.com/CartersofBarbel/cubase-codex-bridge)
  inserts articulation switches around existing playing notes. Its native adapter uses
  [part validation and readback](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/cubase/midi.inc)
  and [grouped undo](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/cubase/timeline.inc).
  See the entries tagged midi_insert in its [touchpoint table](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/classic/cubase.json).

The two paths share a use case and the MMidiNote class. They reach insertion through
different host operations. Cuantify may need an editor-supplied target for a gesture that
does not have one selected part. Is a selected-part entry point useful, or should the
first API accept an opaque editor target too?

## Behaviour to preserve

1. A mod decides what notes to insert. Core resolves a single editable part. Refuse
   ambiguous selection, linked copies, unsupported time mappings and unavailable undo.
   The proposed 480 PPQ grid is a portable input convention. Refuse lossy conversions.
2. Preview checks the full batch before any mutation. Copy the notes into an owner-bound
   plan. Bind it to the project, destination, selection, content and time mapping. Keep at
   most one plan per owner. Discard on owner teardown, project change or shutdown.
3. The caller controls confirmation and timeout. A commit consumes the ticket even on
   failure. Recheck the binding immediately before opening one undo group. Decline stale
   or competing edits. Never redirect to the currently selected replacement part.
4. Verify the resulting note multiset, including pre-existing notes. On mismatch abort
   and verify the original state. Distinguish verified rollback from an uncertain outcome.
   Never retry an uncertain commit. A successful batch should undo in one step.
5. No playback, recording, project save, note export or external communication. Keep
   articulation maps, editor gestures and client permissions in the consuming mod.

## Verification

The legacy bridge targeted Cubase 16.0.5.174. Its SDK-only build does not enable native
insertion. The proposed provider still needs implementation and validation on 16.0.10.208.
Cuantify's published build is independent of bridge testing.

From the repository root in an x64 MSVC developer shell, run either test below.
The fixture exercises table discovery, bounds, copying, owner isolation, cancellation,
revision changes, one-shot commit and simulated readback failures. It cannot verify the
host's undo stack or editor context.

~~~powershell
cl /nologo /utf-8 /W4 /WX /TC /std:c11 /I sdk/include docs/proposals/midi-insert/contract_test.c /Fe:mi-c.exe
.\mi-c.exe
cl /nologo /utf-8 /W4 /WX /TP /std:c++20 /EHsc /I sdk/include docs/proposals/midi-insert/contract_test.c /Fe:mi-cpp.exe
.\mi-cpp.exe
~~~
