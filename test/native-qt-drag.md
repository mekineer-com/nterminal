# Private Native-Drag Trial

Experimental branch only. The compose source-engine deletion requires Qt6.10.3
with [the lifecycle patch](qt6-native-drag.patch). Do not deploy this branch with
stock Qt: a first drag movement outside the editor can re-arm another drag after
release. No production launcher or system Qt change is part of this trial.

The patch consumes stale source readiness and ends invalid selection timers.
Qt still owns MIME lifetime, negotiated Move/Copy and source deletion. Its new
internal press-state query is used inside Qt, not by NTerminal. Double-click
selection bookkeeping and incoming-hover scrolling are preserved.

The private trial uses a separate Qt Widgets runtime through the test terminal's
build RPATH, without exporting a library path to programs launched inside it.
Normal selection auto-scrolling is restored; the former stay-put compromise is
not a hard requirement. Real-desktop usability acceptance is still required
before choosing deployment or proposing upstream changes.
