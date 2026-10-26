# Native-Drag Runtime

The compose source-engine deletion requires Qt6.10.3 with
[the lifecycle patch](qt6-native-drag.patch). With unpatched Qt6.10.3, a first
drag movement outside the editor can re-arm another drag after release. Verify
the correction for other Qt versions rather than assuming a version fixes it.

The patch consumes stale source readiness and ends invalid selection timers.
Qt still owns MIME lifetime, negotiated Move/Copy and source deletion. Its new
internal press-state query is used inside Qt, not by NTerminal. Double-click
selection bookkeeping and incoming-hover scrolling are preserved.

The host uses a separate, matching Qt Widgets runtime through the terminal's
build RPATH, without exporting a library path to programs launched inside it.
System Qt is not replaced. Configure with
`-DCMAKE_BUILD_RPATH=/path/to/patched/qt-libs` for this arrangement. The runtime
must match the system Qt Core/Gui version; rebuild/reassess before Qt upgrades.
Normal selection auto-scrolling is restored; the former stay-put compromise is
not a hard requirement. The isolated regression suite and real-desktop
cross-window trial passed before host deployment was authorized. Upstream
proposals and runtime packaging remain separate work.

## Causal Recheck: October 26

Marcos asked whether our stay-put workaround caused the repeated-paste problem,
making the Qt contribution unnecessary. Fresh isolated tests used direct native
QPlainTextEdit/QTextEdit instances with no NTerminal, subclass or input filter.
Stock Qt6.10.3 produced three drag starts from one gesture in both editors.
In the plain-text Copy case, the subsequent focus click left two payload copies.
The deployed plain-text correction produced one copy and passed all eleven
lifecycle checks, including held-outside selection scrolling. Runtime paths
were checked: system Widgets for stock, private Widgets for the correction.

Thus the reproduced Qt defect does not require stay-put. This does not prove
the exact cause of the first historical incident or clear our patch of every
possible selection regression. The upstream change also covers QTextEdit;
the deployed runtime is the earlier plain-text repair, not that complete change.

Marcos now reports selection freezing at every compose edge, even while held
outside, including newer windows. Current isolated NTerminal tests have not
reproduced that freeze, including a run with a private copy of Marcos's settings.
Aster/Tycho still map an older executable; other windows
map the deployed build, so mixed versions alone do not resolve the report.
No production code or runtime was changed during this recheck. Evidence:
`~/gemini-cli/_debug/nterminal-selection-20261026/causal-check/`.

Follow-up: Marcos tested the current build in a disposable window on the real
desktop and confirmed fluent selection in every direction without waiting.
He then identified the missed restart: only three agent windows had been
replaced. Aster/Tycho retained the old stay-put build. No new code fix needed;
leave replacement of those live agent windows to Marcos. The disposable test
has exited; no agent window was closed.
