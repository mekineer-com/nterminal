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
