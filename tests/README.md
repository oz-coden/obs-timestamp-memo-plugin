# Tests

Three layers test behavior without launching OBS:

|Target|Dependencies|Coverage|
|---|---|---|
|domain_tests|C++20 only|FPS/timecode, exact marker frames, document CRUD/IDs, timeline transitions and segments, shared export text|
|application_tests|Qt6 Core/Gui, FakeGateway|Recording commands, delayed path, split rejection, edits/history, serialization/recovery, settings conversion and failed writes, repeated initialization|
|regressions|Qt6 Core/Gui/Widgets, OBS stubs|All eight exporters, dialog snapshots, clipboard, model edits/reentrancy, worker events, hotkeys, registration/EXIT/unload|

These suites use temporary directories for documents, settings and hotkeys.
Ubuntu CI additionally opens the packaged module using libobs 33 under Xvfb
and checks both bundled catalogs, including placeholders and the locale switch.
To repeat that check on Ubuntu 26.04 with OBS installed, run

    xvfb-run -a python3 tests/packaged-locales.py release/*-ubuntu-26.04-x86_64.tar.xz

Requirements: CMake 3.28+ (4.2+ for Visual Studio 2026), C++20 compiler, and (for the full suite) Qt6 with the
minimal platform plugin. CTest selects minimal and adds the Qt DLL directory to
PATH. For the reported standalone regressions GUI platform initialization error,
run through CTest with this environment. The exact cause of that earlier error
has not been reproduced.

Windows, after the plugin dependencies have been downloaded:

    cmake -S tests -B build_tests -A x64 -DCMAKE_PREFIX_PATH="$PWD/.deps/obs-deps-qt6-2026-10-23-x64"
    cmake --build build_tests --config RelWithDebInfo --parallel
    ctest --test-dir build_tests -C RelWithDebInfo --output-on-failure

Linux/macOS (set CMAKE_PREFIX_PATH when necessary):

    cmake -S tests -B build_tests -DCMAKE_BUILD_TYPE=RelWithDebInfo
    cmake --build build_tests --parallel
    ctest --test-dir build_tests --output-on-failure

Pure logic alone, without installing Qt or OBS:

    cmake -S tests -B build_domain -DENABLE_INTEGRATION_TESTS=OFF
    cmake --build build_domain --config RelWithDebInfo --parallel
    ctest --test-dir build_domain -C RelWithDebInfo --output-on-failure

Warnings are errors (/W4 /WX on MSVC, -Wall -Wextra -Werror otherwise).
Clipboard success is checked without a timer dismissing modal dialogs, so a
reintroduced success modal fails by test timeout. Model edits verify propagation
through the controller instead of duplicating state changes in the widget.
The unload stub deliberately defers outer dock deletion to exercise service/view
lifetime ordering. Verify muxer timing, dock placement, global hotkeys and NLE
interoperability in the target application.

See the [changelog](../CHANGELOG.md) for user-facing changes and limitations.

Distribution tooling is tested separately with
`python3 .github/scripts/test-release.py`. It checks version validation,
installation layouts, required files, resolved Linux libraries, executable
permissions, complete asset collection and checksums. Pull-request CI builds the
Release archives on all three platforms and validates the assembled set without
publishing it. See [the release guide](../docs/RELEASING.md).

Regression coverage includes rendered-video/packet-PTS calibration, delayed/B-frame
anchors, pause/resume, fractional FPS, Undo/Redo limits and persistence, unsaved
discard, collision-safe auto exports, isolated settings and global hotkeys,
notification severity, Markdown privacy/escaping, CSV text/formula protection,
empty segments, auto JSON OFF edits, detailed transactional validation and actual locale tests.
Real encoder/muxer accuracy and native keyboard/clipboard behavior still need the
actual OBS validation.

Document safety regressions cover all three stale Unsaved menu actions while
recording events replace the current document, automatic JSON OFF across normal
restarts, delayed split boundaries with fractional FPS and paused markers, and
split partition retention when every recovery destination fails at the memory
limit. Carried markers form the new document's initial state; subsequent edits
retain ordinary Undo/Redo behavior.
