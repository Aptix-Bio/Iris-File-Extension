# Pipeline

How a change to Iris-File-Extension moves from the specification to a tested,
reviewed commit, and what CI checks on the way. The code rules a pull
request is held to are in [CONTRIBUTING.md](../CONTRIBUTING.md); the family's
general CI and code conventions are kept privately, and the review bot's
findings name the rule they apply. These are the rules specific to this
repository, numbered so a commit or a comment can cite one ("PIPELINE.md,
rule 3"). Collected on 2026-11-24 from the rules the retired root documents
carried (the migration phases, the cross-pollination and release work orders,
CONTRIBUTING.md and the design notes), restated for the current workflow.

```mermaid
flowchart LR
    S["spec/*.json"] -->|"--validate<br/>against the witness"| G["generate_IFE.py<br/>at configure"]
    G --> GS["build tree:<br/>generated_source/<br/>generated_docs/"]
    GS -->|"--check"| B["CMake or Bazel build"]
    H[".deps/irisheaders-src<br/>FetchContent"] --> B
    C[".deps/corpus/<br/>manifest digests"] --> B
    B --> T["ctest / bazel test"]
    T --> CI["ci.yml on Blacksmith"]
    CI --> PR["pull request<br/>review.yml, rubric.toml"]
    G --> RA["release.yml: the<br/>generated-source archive"]
```

## Rules

1. **The specification first.** A wire change is an edit to `spec/*.json`;
   `python3 generate_IFE.py --validate` passes before anything is generated.
   Narrative goes in `spec/ife_spec.adoc`, and normative clauses live in the
   JSON so a diagnostic and the document cite one source (D1).
2. **Generated output is never edited or committed.** `generate_IFE.py`, the
   generator's one entry point, writes `generated_source/` and
   `generated_docs/` into the build directory at every configure, never into
   the source tree (R-7); the spec, the witness and the generator are
   configure dependencies, so a build after an edit regenerates first. A fix
   goes into `generator/emit/`. After a schema or emitter change, `touch
   <build>/generated_source/*.hpp` before rebuilding if the last link was in
   the same second, since Make compares modification times at one-second
   resolution and misses a header regenerated in it.
3. **Append-only, and the witness moves with the spec.** A shipped fact is
   never moved, resized, retyped, renamed or removed; retirement is
   `deprecated` with `{version, reason}` (D2). A change that adds a fact
   refreshes `tests/wire/witness.json` with `tools/refresh_witness.py` in the
   same commit; `--check` fails until it does. A fixed-location block may grow by
   an appended group; a block whose payload follows its header gains no header
   field after its first version, since that moves every older reader's
   payload (D33). A task that seems to need
   breaking a shipped fact is a task written wrong; the four owner decisions
   that broke one are recorded in `tests/wire/README.md` (the latest, R-10.20.28,
   which made the reserved 1.0 `CIPHER` the codec cipher's entries array).
4. **Every test is registered in both build systems**, `tests/tests.cmake` and
   `tests/tests.bzl`. A defect reachable through only one build system is
   invisible; FastFHIR shipped a recovery engine Bazel was not compiling.
5. **The gate run**, chained with `&&` so that a failed build cannot report a
   pass from stale binaries:
   `cmake . -B build && cmake --build build --config Release -j && ctest --test-dir build -C Release --output-on-failure && python3 generate_IFE.py --check && python3 tools/portability_lint.py` (both read `build/generated_source/`, where this configure wrote it).
   Recovery and read-path work also runs `cmake --build --preset asan && ctest --preset asan`.
6. **Measure reads against a Release build.** Costs are about ten times higher
   at `-O0`, so a decision taken on a Debug build is taken on inflated numbers
   (D14).
7. **Never construct a block handle over a file with `b::VERSION_WRITTEN`.**
   Read major and minor from the file and construct with those, as
   `IFE_Runtime::versioned_root` does; otherwise `TILE_SIZE` on a 1.0 file
   returns the neighbouring block's VALIDATION word instead of reporting it
   absent, with no error.
8. **The corpus is hosted and pinned** (D16). `tests/corpus/manifest.json`
   names each fixture's URL, size, SHA-256, IFE version and block coverage;
   `tools/fetch_corpus.py` fetches into `.deps/corpus/` at configure and a
   failure is `FATAL_ERROR`. A manifest entry never names an object that is not
   yet hosted, since it breaks every configure, and a regenerated fixture is
   hosted under a new object name, so the bytes an earlier commit pins stay at
   the URL it names. The fetch sends the user agent
   `ife-corpus-fetch/1.0`, because the host's bot protection refuses Python's
   default. CI caches the corpus by the manifest's digest.
9. **Iris-Headers is the one dependency**, fetched by CMake FetchContent into
   `.deps/irisheaders-src` at `IFE_IRIS_HEADERS_GIT_TAG` (default `main`,
   BL-7), and resolved by Bazel from the sibling checkout (`MODULE.bazel`).
   `-DFETCHCONTENT_SOURCE_DIR_IRISHEADERS=<path>` builds against a local
   checkout.
10. **CI on Blacksmith** (D23). Every job runs on a label Blacksmith documents,
    checked by `tools/runner_labels_lint.py` in the `spec` job, and has
    `timeout-minutes`; `CMAKE_BUILD_PARALLEL_LEVEL` sets the runner's vCPU
    count. Every action is pinned by its commit with its version in a comment,
    every workflow starts from `permissions: {}` with grants per job, and every
    checkout sets `persist-credentials: false`; `cmake -P
    cmake/workflow_pins.cmake` in the `spec` job holds the three
    (`tools/workflow_pins_lint.py`, CI-4.3).
11. **Byte order is proved on a big-endian host.** The `big-endian (s390x)` job
    cross-compiles with `g++-s390x-linux-gnu` and runs every test under
    `qemu-s390x` (`cmake --workflow --preset big-endian`), without Docker (D4).
12. **The consumer builds against every change.** The `downstream` job clones
    Iris-Slide and builds it against this checkout through an overlay port
    written by Iris-Slide's `scripts/local_ports.cmake`
    (`cmake/downstream_iris_slide.cmake`, D5). A change that breaks Iris-Slide
    is made in both repositories on a branch of the same name, and the job
    clones Iris-Slide at that branch when it exists, else `main`. A red build
    is this change's fault only if the same build is green against the base
    (a control checkout of the base). After a green paired build the job builds
    Iris-Slide `main` too, and a change that is green only on the paired
    branch fails as a coordinated change, naming Iris-Slide's pull request,
    until both merge (decided 2026-11-26, as Iris-Headers' downstream verdict
    judges its consumers; `cmake/tests/downstream_iris_slide_test.cmake` in the
    spec job holds the verdict). The two pull requests name each other and their
    merge order, this one first, since Iris-Slide's port then pins its commit
    (R-8).
13. **Portability lint before pushing.** `python3 tools/portability_lint.py`
    catches in a second the failures that otherwise first appear on MSVC or
    under Bazel's sandbox.
14. **The review bot** (D24). `.github/workflows/review.yml` runs on
    `pull_request_target`, checks out only the default branch's commit and the
    bot's pinned commit, runs nothing from the head, and holds least privilege;
    `GOVERNANCE_READ_TOKEN` reaches the governance checkout and, as
    `planning-token`, the bot's action, which fetches the private plans and
    conventions read-only, and no other step;
    `cmake -P cmake/check_review_configuration.cmake` in the `spec` job holds
    those properties, that each `run:` step is one `cmake -P` of a script in
    the base checkout (`cmake/require_settings.cmake`, or
    `cmake/review_bot.cmake` for a command of the bot), that every file of
    this repository the rubric names exists, and that the rubric names the
    private plan and convention files by bare file name, since the bot's
    action resolves them in its own read-only checkout and a public rubric
    carries no path into it. A change to the rubric, CODEOWNERS or
    `review.yml` needs the maintainer's explicit attention.
15. **The release** (R-3). `release.yml` runs `verify` → `package`,
    `document` and `generated` → `publish` on a tag; `generated` archives the
    C++ layer as `IrisFileExtension-<version>-generated-source.tar.gz` (R-7); `tools/release_guard.py` requires the tag,
    the declared version and the revision's ratification to agree before a
    compiler runs, and refuses a draft. `workflow_dispatch` runs everything but
    `publish`.
16. **Traceability.** A commit that changes code completes WBS items and
    touches RTM rows. The WBS and RTM are kept privately (D25, amended
    2026-11-27): each tick and each row moved to Implemented or Verified is
    written there once the work commit is pushed to the pull request's branch,
    linking that commit, and the pull request's description names the items
    and rows. The review bot checks, without the model, that each named item
    exists and that each tick and row links a commit of the pull request or of
    `main` ([README.md](README.md)).
17. **Settings.** The review bot (`.github/workflows/review.yml`, CI-3) needs
    two secrets: `ANTHROPIC_KEY` (the model key) and `GOVERNANCE_READ_TOKEN`
    (read access to the contents of Aptix-Bio/governance, where the bot lives,
    and to the private plans and conventions it reviews against). Both are
    Aptix-Bio organization secrets; an administrator adds or rotates them under
    the organization's or this repository's Settings, Secrets and variables,
    Actions. A repository secret of the same name takes precedence over the
    organization's ("the secret at the lowest level takes precedence":
    https://docs.github.com/en/actions/reference/security/secrets, read
    2026-11-24); this repository holds its own `GOVERNANCE_READ_TOKEN`. Each
    review job's settings check, the step after its base checkout, names any
    that is missing (`cmake/require_settings.cmake`) without printing a value,
    before an action fails without saying which setting to create.
18. **The document's toolchain is pinned**, outside the library and its one
    dependency. `cmake/build_document.cmake` builds the document, the same
    command locally, in CI and in the release, and installs Asciidoctor,
    Asciidoctor PDF and asciidoctor-pdf-mathjax from
    `spec/document_tools/Gemfile.lock`, and MathJax from its
    `package-lock.json`, each with its checksum, into
    `.deps/document`, so nothing lands in a system or home location. The CI and
    release `document` jobs supply only Ruby, with the Bundler the lock records,
    and Node, at pinned versions. A version enters a lock once it is two weeks
    old: npm's `--before` enforces that for MathJax, and a re-lock of the gems
    checks each gem's release date, since Bundler has no such option.
    `cmake/document_toolchain.cmake` does the install, naming a missing
    lockfile, Bundler or npm before it fetches anything
    (`cmake/tests/document_toolchain_test.cmake`, run by the `spec` job). The
    toolchain's licences are permissive: MIT, Apache-2.0, BSD-2-Clause and
    Ruby's for most of it, BlueOak-1.0.0 for eight of MathJax's npm packages,
    and Prawn's Ruby-style licence (offered beside GPL-2.0 and GPL-3.0) for the
    Prawn gems, taken under the former. The last two are outside the licences
    a dependency of the library may carry; they are accepted for the document
    build alone, since nothing it installs is linked into the library or
    shipped in its packages, and a package of that toolchain entering the
    library is held to the library's list. An
    equation MathJax cannot typeset fails the PDF (`--failure-level WARN`).
    `spec/document_tools/mathjax_fill_only.rb` drops the zero-width stroke
    MathJax puts on its glyphs, which prawn-svg 0.34.2 draws as a hairline that
    makes every equation read as bold; it refuses to load beside any other
    version of either gem, so an upgrade rechecks the fix. Both jobs restore
    `.deps/document` from a cache keyed by the two lockfiles and the Ruby
    version, so a run installs the toolchain only when a lock moves; a cache
    from an earlier lock is restored by the key's prefix, and the install's
    `bundle check` and lockfile comparison install what that lock moved. The
    cache is saved by its own step after the document's, whether or not the
    render passed, since the install precedes the render.
19. **A draft pull request runs no CI.** Every job in `ci.yml` is skipped while
    the pull request is a draft, and the `ready_for_review` event starts its
    first run, since runner time is spent only where a result is wanted; the
    review bot skips drafts already (rule 14).

## CI jobs

| Workflow | Job | Checks |
|---|---|---|
| `ci.yml` | `spec documents and drift` | runner labels, the action pins and grants, the review configuration, the document toolchain's and gates' tests, `--validate`, generate, `--check`, generator determinism under two hash seeds, `-d`, deprecation, the portability lint |
| `ci.yml` | `build and test` (GCC, Clang, MSVC, AppleClang, Xcode) | CMake build and `ctest` per compiler |
| `ci.yml` | `bazel build and test` (Linux, Windows) | `bazel test //...` |
| `ci.yml` | `Iris-Slide builds against this branch` | the consumer's build against this checkout |
| `ci.yml` | `address and undefined behaviour` | the suite under ASan and UBSan |
| `ci.yml` | `specification document` | `cmake/build_document.cmake` and its three gates (`cmake/document_gates.cmake`, tested by `cmake/tests/document_gates_test.cmake` in the `spec` job), on the pinned toolchain, with every equation typeset |
| `ci.yml` | `emscripten (wasm32 library)` | `cmake --workflow --preset wasm32`: the static library compiled by Emscripten for wasm32, where `std::size_t` is 32 bits |
| `ci.yml` | `big-endian (s390x)` | the suite on a big-endian host under emulation |
| `review.yml` | `1. Aptix Review Agent`, `2. Update PR from Agent` | the rubric's items, the commit trace |
| `release.yml` | `verify`, `package`, `document`, `generated`, `publish` | a tagged release |
