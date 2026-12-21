# Writing one insert parameter with the public SDK

This [example](reviewed_gesture.h) uses CuHost and the existing
[cubays.exp.plugins service](../../../sdk/include/cubays/service_plugins.h).
It needs no private touchpoints, new service slots or loader changes. The
question for review is whether this sequence belongs in the SDK examples,
and what a mod can reliably observe about a completed write.

## Calling sequence

1. Watch the track for the whole operation. On the UI thread use
   `examplePreview` with a fresh plan and the exact slot, parameter index and
   ID. Show the target, R/W state and copied curve for review. Values are
   normalized, with 2–32 knots, zero start, at least 40 ms between knots and
   a 30 s limit. These are example policy limits. A missing SDK capability,
   changed mapping, inactive insert, active write, modulation or stepped
   parameter prevents starting.
2. After confirmation call `exampleArm` once. Pass a nonzero final argument
   only with permission to enable Write. The helper reads back W. If W was
   already on it leaves both switches under user control.
3. Confirm safe playback independently. Call `exampleTick` at zero and then
   with monotonic elapsed milliseconds on UI ticks. A positive result means
   continue. Zero means the last value was sent. A negative result means stop.
   After observing `writeActive`, a subsequent inactive tick stops the
   example before it sends more values. Flag a possible partial take and
   inspect the lane. If the indicator never appeared, the caller must treat
   the write as unconfirmed. A controller value alone can be misleading.
   Each take uses one Begin/Perform/End gesture. No playback command is sent.
4. Call `exampleFinish` once on completion, cancellation, timeout or failure,
   including a failed arm. End the gesture on the same live device. Pass
   `stillOwned = 1` only with positive evidence the switch changes remain
   yours. Restore W before R, then check both. A changed parameter generation
   blocks further values but permits switch cleanup on the same device.
   A zero result calls for manual inspection. Never retry a write.

## Responsibilities outside the helper

Keep the approved plan private and serialize calls, including reentrant host
events. Abort on project, track, transport or ownership changes. Do cleanup
before losing the track watch or unloading. Never pass a stale project handle.
On ambiguous ownership leave the switches alone and tell the user to check
them. Matching R/W values alone cannot establish ownership. If intervention
cannot be tracked, use the existing W state and disable automatic arming.

Timing follows UI callbacks. A long stall can skip intermediate values.
The void gesture calls give no proof of saved lane points. Inspect the actual
lane separately. The helper cannot offer atomic rollback, sample accuracy,
transport control or persistence guarantees.

The [bridge's live take](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/1e31a9d5607161ca806a5c9fdb67c72553b4d1e4/cubays-timeline/src/automation.inc) and
[parameter checks](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/1e31a9d5607161ca806a5c9fdb67c72553b4d1e4/cubays-timeline/src/edits.inc) motivate the example. Its
[SDK build](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/1e31a9d5607161ca806a5c9fdb67c72553b4d1e4/cubays-timeline/cubase.json) has no private touchpoints.
The offline fixture substitutes a fake CuHost and plug-in service, including
a remap, a replaced device, user W changes and restoration of coupled R/W.

## Playback observations

A separate SDK bridge on Cubase Pro 16.0.10.208 with Cubays 1.2.1
wrote a 3.1 s VST3 gain gesture. Reopening the saved copy and replaying
with R on and W off reproduced the three levels and the return. The
initial slope differed from the preview. No individual lane nodes were read.

A 6.2 s ramp replayed within the same session at a later project position.
Other trials lost write activity with W still enabled. Do not infer a
fixed time limit or claim long-take persistence from this observation.
The example itself is covered by the offline tests below.

## Run the offline test

From the repository root in an x64 MSVC developer shell, use either command pair.

~~~powershell
cl /nologo /utf-8 /W4 /WX /TC /std:c11 /I sdk/include docs/proposals/insert-automation/contract_test.c /Fe:insert-automation-c.exe
.\insert-automation-c.exe
cl /nologo /utf-8 /W4 /WX /TP /std:c++20 /EHsc /I sdk/include docs/proposals/insert-automation/contract_test.c /Fe:insert-automation-cpp.exe
.\insert-automation-cpp.exe
~~~
