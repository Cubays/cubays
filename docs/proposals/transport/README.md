# Proposal for transport state and scoped playback

An automation take can start with Cubase stopped or already playing. Only the
first case should give the caller permission to stop playback. If the user
stops and restarts while the mod is busy, the new run belongs to the user.

[Named commands](../../../ROADMAP.md) could supply the underlying Start and
Stop actions. The missing information is a coherent transport snapshot and
a way to tell which playback run a mod started. The proposed
[C11 table](service_transport.h) lives outside the SDK. It adds no commands,
hooks or runtime registration.

## Provider rules

1. Publish the table only when initialization and observation are reliable.
   A closed project, ambiguous playback indicators or missing recording state
   cannot be interpreted as a safe stopped state. No keyboard injection.
2. The caller previews a snapshot and gets confirmation separately. On the UI
   thread compare its revision immediately before dispatch. Refuse recording,
   punch-in, uncertain transitions and conflicting ownership.
3. Return a zero lease for borrowed playback. The client keeps observing it and
   aborts on any external change. A nonzero lease binds a single mod generation,
   project and uninterrupted run. Wait for positive confirmation before editing.
4. On timeout or cancellation release once. Only cancel an identifiable pending
   start or stop an uninterrupted owned run. If a delayed start cannot be
   cancelled reliably, report CHECK. Do not guess from the current Play lamp.
5. Observe external changes even between client polls. Invalidate on takeover,
   project switch, recording or lost observation. During owner disconnect or
   before-stop, release while the binding can still be verified. On shutdown
   invalidate all state. Do not dispatch into another project.

## Evidence and open question

The legacy [bridge reader](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/cubase/transport.inc) and
[automation cleanup](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/automation.inc) motivate this contract.
The [table](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/classic/cubase.json) lists the bridge_transport references,
controller value lookup and command slots. The legacy bridge targeted
16.0.5.174. It does not prove continuity between samples. Can the core
reliably detect outside takeovers on 16.0.10.208? If only observation is
possible, publish read alone and leave the other function slots null.

The fixture simulates ownership, cancellation, recording and restart races.
It cannot establish those host capabilities.

## Run the offline test

From the repository root in an x64 MSVC developer shell, use either command pair.

~~~powershell
cl /nologo /utf-8 /W4 /WX /TC /std:c11 /I sdk/include docs/proposals/transport/contract_test.c /Fe:transport-c.exe
.\transport-c.exe
cl /nologo /utf-8 /W4 /WX /TP /std:c++20 /EHsc /I sdk/include docs/proposals/transport/contract_test.c /Fe:transport-cpp.exe
.\transport-cpp.exe
~~~
