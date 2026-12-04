# Conformance corpus

Real bytes on disk, pinned by digest. The corpus exists so the test suite
proves the stack reads **files that exist**, rather than re-deriving the format
from the same schema it was generated from.

> **`v1_0_witness.test_slide` is no longer an independent witness — read this
> before relying on it.** It was written by the shipped v1 encoder, which made
> it evidence about *another implementation's* bytes: the one check that cannot
> be fooled by a reader and a writer agreeing with each other about the wrong
> thing. That ended with the 1.0 correction that gave `ATTRIBUTE_SIZE` its
> `KIND` byte. The entry went from six bytes to seven, a stride of six stopped
> being conformant, and the array validator now rejects the original (2857 B,
> `658ead7c…`) — correctly. v1's writers were deleted in Phase 6, so nothing
> but the generated layer can produce a corrected file.
>
> The replacement is written by `tests/ife_snapshot_writer.cpp` against a
> **1.0-only** generated layer, derived from the committed spec by
> `tests/fixtures/build_baseline_spec.py`. That indirection is load-bearing:
> `store()` always lays out the newest version it knows, so a writer built from
> the committed spec emits 1.1, and the oracle's substance is a 1.1 reader over
> 1.0 bytes — `TILE_LENGTH` and `Z_PLANES` reading back absent, the layer
> extent stride at the 1.0 entry size. A 1.1 fixture proves none of that.
>
> The result is **3151 B** against v1's 2857. The root attributes structure
> holds three entries — a text value, a two-item sequence, and an empty
> sequence — so the file carries **three** `ATTRIBUTES` structures with their
> sizes and byte arrays; nesting is exercised against pinned bytes rather than
> only in memory. The sequence items are written before the byte run that names
> them, so blocks after the attribute region no longer sit at the offsets v1
> gave them.
>
> It also carries the two annotation-group blocks (added 2026-08-18 to make the
> 1.0 witness comprehensive — both are 1.0 fields, so they belong here rather
> than in a later version). Two groups, of different title lengths and member
> counts: one group cannot prove the byte run is sliced at all, and equal-sized
> groups cannot prove the slice moves with the entry rather than by a fixed
> stride.
>
> **What is kept:** the digest pin, so a schema edit that moves a shipped field
> breaks reading a file nobody regenerated. **What is lost:** the cross-check,
> until a second implementation exists to write a fixture. One assertion died
> outright rather than moving — v1 stored `METADATA_FREE_TEXT` as an alias of
> `METADATA_I2S`, and demonstrating that errata needs bytes a v1 encoder
> actually wrote.

## How the corpus is organised

**One witness per IFE version, each covering every block that version
defines.** The set grows; no entry is ever rewritten. A witness is mutable
while its version is draft and **frozen when that version ratifies**, which is
what makes the version trail immutable — and the trail is the point: a current
reader reading frozen 1.0 bytes is the only real-bytes proof of backward
compatibility, and `ife_v1_oracle_tests` is built on exactly that (it asserts
the file declares 1.0 and reads every field through a handle at that version).
A corpus regenerated at head would delete that evidence on its first
regeneration.

The newest witness doubles as the feature corpus while its version is draft,
so there is no separate "moving" fixture to keep in step.

```mermaid
graph TD
    subgraph W["Witnesses — one per version, frozen at ratification"]
        W10["v1_0_witness<br/>every 1.0 block but CIPHER"]
        W11["v1_1_witness<br/>every 1.1 block, the codec cipher included<br/>+ the tile frame"]
    end
    F["v1_tile_offsets_full_width.bin — fragment<br/>u40/u24 with every byte significant"]
    W10 -- "1.1 appends, never moves a field" --> W11
```

| Fixture | Role | Covers |
|---|---|---|
| `v1_0_witness.test_slide` | witness, frozen | every block 1.0 defines but `CIPHER` |
| `v1_1_witness.test_slide` | witness, draft | every block 1.1 defines, the codec cipher included, plus the tile frame |
| `v1_tile_offsets_full_width.bin` | fragment | a bare `TILE_OFFSETS` array whose `u40`/`u24` fields have every byte significant |

**The codec cipher is in the 1.1 witness.** IFE 1.0 allowed `CIPHER` only
under `TILE_ENCODING_IRIS`, so the 1.0 witness carries none and a variant,
`cipher_iris`, once carried a bare one. 1.1 lets any encoding carry a cipher
(D37), so the 1.1 witness carries a full one under `TILE_ENCODING_JPEG` and the
variant is retired (its bytes stay at their `spec-validation/v3/` URL). The
cipher is one entry over the one layer with every slot filled: a stub ONNX
model, a codebook of K 4 and D 48, entropy tables of two rows of different
lengths, and stream offsets locating a two-lane and a one-lane VQ index stream
after the cipher run, the other two tiles `NULL_TILE`; `FILE_SUMMARY`'s
`CIPHER_RUN` pair spans the run. The lanes are real rANS runs, encoded by a
coder written from the specification and decoded to the same indices by
Iris-Slide's coder and by a second decoder written from the specification:
IFE checks only their framing, and a reader that decodes them can check its
coder against known bytes. Its values live in `tests/ife_v11_fixture.hpp`,
which both the writer and the witness test read.

**Not split by tile encoding.** Measured across the whole field schema, the
only thing that varies with encoding is the `ENCODING` byte; nothing else keys
off it. A `corpus_AV1` would differ from a `corpus_JPEG` by one enum byte in
a repository whose scope excludes compression. Real AV1 bytes are Iris-Slide's
evidence, not this layer's.

Files are **hosted, not committed**: `examples.iris.aptix.bio` (Cloudflare R2, Aptix,
since 2026-11-25; `iris.exampleslides.org` before) serves them, `manifest.json` pins each by SHA-256, and CMake fetches into the
gitignored `.deps/corpus/` at configure time. The digest is what makes a hosted
corpus reproducible.

## `manifest.json`

Per fixture: `url`, `size`, `sha256`, the IFE `version` it was written under,
`kind`, `role`, and the `blocks` it covers.

`role` is `"witness"` (the frozen per-version record), `"variant"` (a fixture
that exists to carry something a witness cannot; none at present, since the
1.1 witness took in the cipher), or `"fragment"`.

`kind` is `"slide"` (a whole file, walkable from its file header) or
`"fragment"` (a bare block, e.g. `v1_tile_offsets_full_width.bin`). It
defaults to `"slide"`. Only a slide can have its coverage checked
structurally, so a fragment is size-checked and left out of the coverage
count rather than credited on its word.

The coverage list is not documentation. `ife_corpus_tests` walks each slide
and compares what it reaches against what is declared, **in both
directions** — a declared block the walk cannot find is a degraded fixture,
and a block reached but undeclared is a manifest that has fallen behind its
own evidence. Both fail. (The second is not hypothetical: the gate's first
run found `TILE_PIXEL_DATA` present and undeclared.)

Adding a fixture is a manifest entry, an upload, **and a `data` entry in the
`ife_corpus_tests` target in `tests/tests.bzl`**. That third step is easy to
miss: CMake passes the corpus *directory*, so it picks up a new fixture with no
build change, while Bazel builds a runfiles tree from an explicit list and the
test fails to open a file that is not in it.

The corpus is a living set: it grows with coverage and with each new IFE
version.

## Coverage

The corpus reaches **23 of the 23 block types**, plus the optional tile frame
(`TILE_FRAME`, a prefix rather than one of the 23) and the cipher stream
(`CIPHER_STREAM`, a tile's headerless run that a `CIPHER_STREAM_OFFSETS` entry
names), each counted on its own line. That number is produced by
`ife_corpus_tests` from what it actually walked — never from what the manifest
claims, so a fixture that fails to load subtracts from it instead of being
credited with everything it declared.

`TILE_FRAME` is worth a note: it carries no recovery tag and is addressed
backward from the stream it precedes, so the offset graph has no edge leading
to it and `generate_file_map` cannot see it at all. Only the recovery census
found it, and that engine is being rebuilt, so the manifest still declares
TILE_FRAME and the gate skips it rather than fail on it. See `development/DESIGN_NOTES.md` for
why the frame grows backward.

**Optional values, not just optional blocks.** All fifteen nullable offsets are
reached: `FILE_HEADER.SUMMARY_OFFSET`, `TILE_TABLE.CIPHER_OFFSET`, five on
`METADATA`, both `ANNOTATIONS` group offsets, `FILE_SUMMARY`'s ICC profile and
cipher run, and a cipher entry's four slots. The 1.1 witness also sets every
1.1 optional *value* to something a default cannot fake:

| Value | Setting | Why not the default |
|---|---|---|
| `TILE_TABLE.TILE_LENGTH` | 128 | zero *and* absence both mean 256, so an unset field cannot tell a decoder honouring it from one assuming the default |
| `LAYER_EXTENT.Z_PLANES` | 3 | distinguishes "one plane" from "absent" |
| `TILE_PIXEL_DATA.Z_PLANES` | 3, 0, 0 | a tile may carry fewer planes than its layer's maximum; only differing siblings expose a reader that takes the layer's value for the tile's |
| `METADATA.MICRONS_PLANE` | 0.5 | — |
| `TILE_OFFSETS` entry | one `NULL_TILE` | a sparse layer is the only thing that exercises the sentinel |
| `FILE_REVISION` | 7 | not confirmed only at 0 |

Reading the same fields on the 1.0 witness returns **absent** for every one of
them, which is the version gate working on real bytes rather than on the
synthetic 200.0 fixture.

Still uncovered: tile encodings other than JPEG, and `clinical_encodings`
values beyond `CLINICAL_HL7_V2`.

The 1.1 witness is 1828 bytes, hosted under `spec-validation/v5/` since
2026-12-03, when the codec cipher became its entries array (R-10.20.28), 18
bytes fewer than the 1846 it was under `spec-validation/v4/` from
2026-12-02, when it took in the codec cipher and `cipher_iris` was retired.
Before that the two 1.1 fixtures were 930 and 940 bytes under
`spec-validation/v3/` (2026-11-29). Their history, superseded at each step: appending `TILE_TABLE.MIP_LEVELS` to the draft 1.1 group lengthened
TILE_TABLE from 46 to 48 bytes, so both were regenerated with
`ife_corpus_writer_11` (834 and 844 bytes). Appending
`FILE_HEADER.SUMMARY_OFFSET` lengthened the header from 38 to 46 bytes, and
the witness gained a `FILE_SUMMARY` block right after it (D32), so both were
regenerated again (932 and 942 bytes, `spec-validation/v2/`, 2026-11-28).
`TILE_TABLE.MIP_LEVELS` then left the draft 1.1 group, shortening TILE_TABLE
to 46 bytes, so both were regenerated a third time. Each regeneration takes a
new object prefix, and the replaced bytes stay at their old URLs, so the
digest every earlier commit pins keeps resolving.

Two things need no fixture. Slides over 4 GiB are covered by
`ife_large_file_tests` (a 4.00 GiB sparse file, 28 KiB actually allocated), and
both byte orders are unnecessary — IFE is little-endian at every version, and
the s390x CI leg exercises the reader.

## Rules that are easy to get wrong

* **Unreachable corpus fails; it does not skip.** `-DIFE_CORPUS=OFF` is the
  explicit opt-out, and it disables only the corpus test — never the fetch,
  which the oracle, the runtime tests and the >4 GiB test all depend on.
* **The zone's bot protection rejects `Python-urllib`** (Cloudflare error
  1010). `tools/fetch_corpus.py` sends `ife-corpus-fetch/1.0`. Keep a
  non-default user agent if the host ever changes.
* **The published [Iris-Example-Files](https://github.com/IrisDigitalPathology/Iris-Example-Files)
  do not serve as a corpus.** Both are the same specimen with empty metadata
  and reach 6 of 18 block types; building on them would narrow real-byte
  coverage rather than replace it. Fixtures are purpose-built and small — a
  valid pyramid with real JPEG tiles is under 5 MB.
