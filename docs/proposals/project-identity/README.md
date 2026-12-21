# Identify the active project file before an edit

A mod may have permission to edit a particular copy of a project. Two versions
can share one directory. The [public projectDir call](../../../sdk/include/cubays/cubays.h#L1179-L1183)
cannot distinguish them. The [bridge guard](https://github.com/CartersofBarbel/cubase-codex-bridge/blob/cf335f492c894f12b19e006d495a6feac93f5830/cubays-timeline/src/edits.inc#L52-L71)
therefore checks the directory for other project and backup files.

The proposed [read-only service](service_project_identity.h) would reuse
[the core's file lookup](../../../loader/src/cubase.cpp#L880-L891) and
[project tracking](../../../loader/src/projectdata.cpp). It adds no hook,
service registration or SDK slot. Could the first version ship just snapshot
and matches, leaving disclosure of the absolute path optional?

## Caller workflow

1. Guard each function with `CU_SVC_HAS_FN`. On the UI thread zero the
   snapshot, set structSize to its byte size and fetch it for the active
   saved project. Compare the authorized local path with `matches`.
2. Bind both fields to the preview. Immediately before applying it, repeat
   `matches` using the original snapshot. Continue only on OK and with
   independent approval and target checks. Recheck after yielding or reentry.
   A match grants no permission and cannot make separate calls atomic.
3. If a local UI needs a file name, query the optional `activeProjectFile`
   size and fill using the same snapshot. Only SHORT reports a required size
   on failure. Never consume a partial path. Keep paths local by default.

## Provider guarantees to discuss

- Scope opaque identities to the owner and open project lifetime. Reopening
  the same file issues a fresh identity. Advance the revision on changes to
  the active binding, including switching away and back, Save As and Save New
  Version. A regular save to the same binding need not change it.
- Recheck synchronously. File-change events are useful hints, but the
  [existing notification](../../../loader/src/projectdata.cpp#L569-L577)
  is deferred and scoped to project-data clients. Reading identity should
  require no project-data writes or persistent identifier.
- Reject unsaved planned destinations, backup files, in-progress saves,
  unavailable lookups and ambiguous paths. Require an absolute UTF-8 file
  path. Verify the canonical target and file identity where supported.
  Decline unresolved aliases and uncertain link targets. Never guess from
  a folder, window title or file extension. Refuse service on unverified builds.
- Invalidate on owner teardown, project close and lost observation. If
  intervening transitions cannot be tracked, return UNAVAILABLE.

The fixture uses synthetic canonical names and simulated generation changes.
It exercises stale previews, buffer sizing and failure handling. It does not
verify filesystem semantics or observation of Cubase saves.

## Run the offline test

From the repository root in an x64 MSVC developer shell, use either command pair.

~~~powershell
cl /nologo /utf-8 /W4 /WX /TC /std:c11 /I sdk/include docs/proposals/project-identity/contract_test.c /Fe:project-identity-c.exe
.\project-identity-c.exe
cl /nologo /utf-8 /W4 /WX /TP /std:c++20 /EHsc /I sdk/include docs/proposals/project-identity/contract_test.c /Fe:project-identity-cpp.exe
.\project-identity-cpp.exe
~~~
