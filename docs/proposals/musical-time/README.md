# Convert project time without editing the timeline

A mod wants a duration from bar 2 to bar 4. The tempo changes at bar 3
and that bar has three beats. Converting each endpoint using one clock
revision keeps the answer independent of the tempo at the playhead.

The proposed [C11 table](service_musical_time.h) is read-only. It represents
positions without exposing notes, a tempo event list or private host handles.
No registration or installed SDK change. It is independent of any editor.

## Coordinates

- Origin is project zero, independent of display offsets. Bar 1, beat 1,
  tick 0 coincides with zero seconds in this version. Reject incompatible
  origins or pickup conventions. Reject negative and nonfinite values.
- One quarter note is 480 interchange ticks. Retain fractional ticks.
  In bar coordinates, a beat is one denominator unit of the local meter.
  The within-beat tick range is half open, from zero up to 1920 divided
  by that denominator. In 6/8 each of six beats has 240 ticks.
- At a tempo or meter boundary the new segment applies. Reject invalid beat
  numbers and ticks instead of carrying them into another bar. Use the
  host's verified conversion for ramps or report UNAVAILABLE. Never silently
  flatten a ramp. Unsupported bar mappings can leave seconds/ticks available.

## Provider and caller

On the UI thread, guard slots with `CU_SVC_HAS_FN`. Zero structs and set
structSize to their byte size. Take one clock snapshot. Use it for both
endpoints, then subtract their converted values. Discard the whole result
if either call fails. For an edit, revalidate before use. A time conversion
cannot authorize a write.

Bind the generation to the mod, active project, time origin, tempo and meter.
Invalidate on changes, including switches away and back, teardown or loss of
observation. A revision is a consistency check, never a retained host pointer.
Return STALE on mismatch. Leave the destination untouched on failure.

## Reference and test coverage

The [bridge clock](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/score_time.h) and
[project adapter](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/cubase/project_api.h#L145-L165) supply the use
case. The [manifest](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/classic/cubase.json) includes the tempo and
signature touchpoints. The bridge declines unsupported ramps.

The fixture uses a synthetic map. At 120 BPM in 4/4, bar 2 starts at 2 s.
At 4 s, bar 3 starts at 60 BPM in 3/4. Bar 4 starts at 7 s in 6/8.
The requested duration is 5 s. The test checks boundaries, invalid input,
a stale revision and 19,201 round trips in half-tick increments. Its range
limits and numeric tolerance are fixture details. It does not validate
Cubase's rounding, ramp interpolation or origin conventions.

## Run the offline test

From the repository root in an x64 MSVC developer shell, use either command pair.

~~~powershell
cl /nologo /utf-8 /W4 /WX /TC /std:c11 /I sdk/include docs/proposals/musical-time/contract_test.c /Fe:musical-time-c.exe
.\musical-time-c.exe
cl /nologo /utf-8 /W4 /WX /TP /std:c++20 /EHsc /I sdk/include docs/proposals/musical-time/contract_test.c /Fe:musical-time-cpp.exe
.\musical-time-cpp.exe
~~~
