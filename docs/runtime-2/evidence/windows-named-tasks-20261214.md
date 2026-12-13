# Windows native named-task certification — 2026-12-14

Candidate branch: `runtime-2-diff-cert`.
Native Windows run: `49172139511`, job `151265167054`, head `58bcf6ba`
(`Kill Windows task trees and test exact argument boundaries`).
Workflow: `.github/workflows/runtime2-cross-platform.yml`, step
`Windows named task certification` (`tests/commands_windows.ps1`).

Result: **step PASS** (`✓ Windows named task certification`).

## What the previous run actually failed on

Run `49156018889` (head `7f003896`) failed the step with:

```
FAIL quote argument refused : code=0 out=[qx][][]
FAIL cancellation cleans child : left=1
```

Two distinct causes:

1. **Harness, not product.** `Invoke-Task` used PowerShell's native
   `& $Nift @taskArgs` invocation, which re-marshals arguments and dropped the
   embedded quote: nift received `qx`, not `q"x`, so the deliberate refusal was
   never exercised. The harness now builds the Windows command line itself
   (backslash-doubled quoting) and launches nift through
   `System.Diagnostics.Process` with `UseShellExecute = false`, so argument
   boundaries and embedded characters reach nift exactly. Ordinary quoted
   arguments (spaces), empty strings, and literal `&` continue to be
   forwarded; embedded quotes, `%`, `!` and line breaks are deterministically
   refused (they cannot be carried safely through `cmd.exe`). Spaces and empty
   strings are supported; the refusal is documented in `README.md` rather than
   silently rewriting the argument.

2. **Product.** Force-killing Nift (`TerminateProcess`, as `Stop-Process
   -Force` does) orphaned the `cmd.exe` task wrapper and its descendants: the
   legacy Windows spawn path had no job object, so no OS cleanup ran. `nift run`
   children now belong to a process-lifetime job object with
   `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`; each child is created suspended,
   assigned before it can start descendants, then resumed. When Nift terminates
   for any reason the job handle closes and Windows kills the whole task tree.
   Assignment is best effort so a host that forbids nested jobs still runs the
   child (only the die-with-Nift guarantee is lost).

## Coverage the passing step exercises

`tests/commands_windows.ps1` on the native runner: ordinary command; forwarded
arguments with spaces, metacharacters and empty strings; deterministic
refusal of `%PATH%` and `q"x`; pipeline; `&&` conditional; inherited
environment; project-root working directory; exit-code propagation; interactive
stdin; recursive-task refusal; unknown-task diagnostic; cancellation of the
whole child tree after force-killing Nift.

## Related recurring gates

The same run also passed `Build Nift and the subset's unit binaries on
Windows`, `Source-map retry gate on Windows` and `Capture Windows invocation
contract`, so the job-object change did not regress normal Windows process
launch, capture or the invocation contract.

## VM subset follow-up

The same run still used head `58bcf6ba`, which did not include the VM
differential harness fixes (`de909d30`). Those Windows-only harness defects are
recorded in the cross-platform evidence: CRLF-written pinned sources, a
drive-colon-blind diagnostic regex, and literal-bytes temp-path replacement.
They are verified locally with a Windows-like colon path and must be confirmed
by a run at or after `de909d30`.
