# ARCHITECTURE.md — Iris-File-Extension: layering, block governance and decisions

**Status:** the design contract of the Iris File Extension (IFE) library and
specification. A decision is changed only by a dated amendment in the row it
changes (§1). · **Date:** 2026-11-24 · **Owner:** the maintainer
(`.github/CODEOWNERS`)

IFE is the public specification of the Iris slide file format (`spec/*.json`
and `spec/ife_spec.adoc`) and the C++20 library generated from it that reads,
writes, validates and recovers those files. The *format* (every block, field,
offset and constant) is specified in `spec/` and is not restated here. This
document records the machinery around those bytes: which layer owns which
fact, who governs each block, and the decisions the code follows. The dated
records the decisions were taken from are kept privately with the plans
(D25); a decision row names its record by title and date.

---

## 0. How to read this document

| Section | What it settles |
|---|---|
| §1 Decisions | the decisions the code and the specification follow, dated, and the ones still owed |
| §2 Layers | which layer owns which fact, the handles, and the split with an application (diagrams) |
| §3 Block governance | one row per block: shape, parent slot, writer, reader, identity class (diagram) |
| §4 The five primitives | the shapes every block instantiates (diagram) |
| §5 Recovery | the census that exists and the solver being rebuilt (diagram) |
| §6 Known gaps | behaviour that looks like a defect and is a recorded limit |

**Citations.** `spec/…`, `src/…`, `include/…` and `tests/…` are this
repository. A work item (`RB-5`, `RC-10.4`, `VL-1`) is an item of the work
breakdown, and a requirement (`Wire_01`) a row of the requirements
traceability matrix; both are kept privately (D25), and a pull request names
the ones it advances.
*(to confirm)* marks a statement not checked against its source while this
document was written.

---

## 1. Decisions

Each decision is a requirement the code follows, with the date it was taken
and the record it comes from.

| # | Decision | Why | Date · record |
|---|---|---|---|
| D1 | **The JSON documents in `spec/` are the one source of every wire fact.** Offsets, sizes, recovery tags and enumeration values are derived by the stdlib-only generator (`python3 generate_IFE.py`) into `generated_source/` and `generated_docs/`, which are rebuilt at configure and never edited; a fix goes into `generator/emit/`. *Amended 2026-11-25 (R-7):* both are build products, written into the build directory (CMake's binary directory, Bazel's `$(RULEDIR)`) and never into the source tree or committed; each release attaches the generated C++ as an archive. | A fact stated twice can disagree; the generator derives the layout so that parity with the shipped format is checked by a gate (`--check`) instead of maintained by hand. | 2026-08-06 · migration phases record, Phases 1–3 |
| D2 | **Append-only.** A fact already in a version group is never moved, resized, retyped, renamed or removed; additions arrive as new version groups, fields at a group's end, or new blocks with new recovery tags; retirement is a `deprecated` mark (`{version, reason}`). `tests/wire/witness.json` records every shipped fact, and `--validate` refuses a change that breaks it. *Amended 2026-12-03:* the code owner has sanctioned four exceptions, each recorded in `tests/wire/README.md` with its witness keys edited by hand: the 1.0 `ATTRIBUTE_SIZE` correction, tile encoding 3 reassigned to `TILE_ENCODING_AV1` (D26), tile encodings 4 and 5 removed from the draft 1.1 group (BL-11), and `CIPHER`'s 1.0 primitive made `ARRAY`, the codec cipher its entries array (R-10.20.28, D36 amended). | Every file written under an earlier revision stays readable by every later reader; the witness turns the rule into a gate. | 2026-08-18 · XP-1, cross-pollination record; amended 2026-11-25: D26 renames one shipped enumeration member, recorded in `tests/wire/README.md`; amended 2026-11-28: D28's retirement removes two members of the draft 1.1 group, recorded there too; amended 2026-11-29: D29's retirement removes the field `TILE_TABLE.MIP_LEVELS` from the same group |
| D3 | **Byte-for-byte parity with the shipped 1.0 format.** The schema describes the bytes 1.0 encoders wrote; 1.1 is additive (`TILE_LENGTH`, `Z_PLANES`, `MICRONS_PLANE`, tile frames' optional trailer, `CLINICAL_METADATA`). Real files exist, so a reader that disagrees with them is the defect. | Decisions 4.0-G and 4.0-H. | 2026-08-06 · migration phases record, §4.0 |
| D4 | **Little-endian on disk at every version, on every host.** File bytes are read and written only through `IFE_Bytes.hpp` or the generated handles. The `big-endian (s390x)` CI job runs the suite on a big-endian host under emulation. | A cast of a file pointer to a multi-byte type reads garbage on a big-endian host; the s390x job is the evidence. | 2026-11-24 · CI-2 |
| D5 | **IFE depends only on Iris-Headers.** Iris-Slide depends on IFE, and IFE on no consumer; IFE's handles are built first and the application is rewritten onto them. Generated types use Iris-Headers' vocabulary (`Iris::BYTE`, `Result`, `Iris::Memory`). | A format library that depends on its codec cannot be implemented independently. | 2026-08-06 (4.0-C), 2026-09-28 · handle layer record |
| D6 | **An application owns an IFE handle.** Iris-Slide's encoder holds an `Iris::File::Builder`, its slide reader an `Iris::File::Parser`. The Builder claims space and writes every block; the application does sources, codecs, threads, file names and moving files. | §2 states the split; each fact has one owner. | 2026-09-28 · handle layer record |
| D7 | **The layout belongs to the caller of the Builder.** `finalize` only seals (`BuilderFinalizeInfo{tileTable, metadata, revision}`); the caller composes every structure block through `claim` / `fill` / `append`, each landing at the head when called. Nothing is sorted. | The first `finalize` imposed its own order and the encoder in Iris-Slide could no longer write the layout it had always written (tiles → tile table → METADATA → ICC → images → attributes). | 2026-09-30 · handle layer record |
| D8 | **Arenas never remap.** A Builder reserves a sparse range (8 GiB by default); growth is pages touched inside it; exhausting it is terminal. On Windows each claim commits its range first. | A fixed base lets `append_tile` claim space lock-free from many threads. | 2026-09-28 |
| D9 | **NULL_TILE is a legitimate "no tile here".** A Builder refuses to finalize a tile nobody accounted for, and never publishes one as NULL_TILE. | An unaccounted tile is a writer defect; publishing it as absent would hide the defect in the file. | 2026-09-28 |
| D10 | **Tile frames** are optional on single-plane layers and required on every stream of a Z-stacked layer (1.1 draft, no version bump). The Builder frames every tile by default. | `TILE_INDEX` in the frame is the only identity witness a tile stream has (§5). | 2026-09-28 |
| D11 | **Namespaces.** IFE is `Iris::File::`; Iris-Headers' core stays `Iris::`. The `IFE_` prefixes (`IFE_EXPORT`, `IFE_*.hpp`) name the product and stay. `Iris::File` does not re-export `Iris::`. | Renamed from `IFE::` before that spelling was pushed. A codec namespace waits until the format vocabulary Iris-Headers declares in `namespace IrisSlide` moves to `Iris::`/`Iris::File::`, since renaming it in place would make File depend on the codec. | 2026-09-28 |
| D12 | **The read path refuses damaged files; it never repairs.** A generated handle's `operator bool` is `validate()` passing (both witnesses and every declared extent); `in_bounds()` is for code that reads damaged files on purpose (recovery, `generate_file_map`). Optional slots go through `present()`. | One flipped bit in an `ICC_PROFILE` COUNT made `abstract_file_structure()` read 1 GB past an 832-byte file; the bound `validate()` had was never called on the read path. | 2026-09-09 · RC-10.1 |
| D13 | **Recovery is rebuilt on FastFHIR's census → branch solver → transactional apply.** Eight rules carry over: nothing is written until the end; a proposed value is never evidence; each witness is compared with the value it should encode; hard constraints eliminate, everything else ranks; a match is admitted only where coincidence is improbable; the unit of decision is a branch; zero wrong writes; the result is deterministic. Density is not a rule (OD-R2, closed): exact adjacency is used only after a predecessor whose extent is exact. *Amended 2026-12-06 (SB-1.3):* placing streams, the scan blocks off each known block's fields whole, the header region its type has at the file's version, which no stamped count or length sets, as it was meant to; it had blocked off the 10-byte signature alone, a defect; an array's entries and a byte array's bytes stay a claim the census weighs. A stream entry damaged to point inside a block's fields is then not charged, and the stream the block abuts keeps the block as its neighbour. | The removed engine's lessons (RC-1 to RC-10) reappear as tests of the census engine. *Amended 2026-12-06:* a reader sizes a block's fields by its type and the file's version alone, so they are as certain as its signature once the signature holds. Counting only the signature let a stream entry flipped into the summary cut the summary short and leave an unframed stream behind it with neither neighbour; the census then opened that sound entry too, which the single-flip sweep found once the Builder wrote streams right after its summary. | 2026-09-28 · recovery rebuild record |
| D14 | **The read path is a const lens over resident memory.** Read-path metadata and entry access are `std::span<const T>` over static (generated) or in-place (block) storage; no `std::vector` is built per call. Builder-side vectors that own data being written are allowed. Measure reads against a Release build. | FastFHIR's same change cut a call from 856 µs to 36 µs at `-O3`; the read path is documented allocation-free. | 2026-08-19 · zero-copy record, ZC-1 to ZC-5 |
| D15 | **The release is gated on the corpus harness**, with full block coverage growing after the tag. Bindings follow the tag: Python first, then JavaScript/WebAssembly. The 1.1 `ATTRIBUTE_SIZE` 6→7 correction stays out of the published document; `tests/wire/README.md` is its record. | Holding the tag for full coverage would hold it indefinitely; the harness keeps coverage claims honest. | 2026-08-18 · release work orders record |
| D16 | **No binary blobs in the repository.** Conformance fixtures are hosted (`iris.exampleslides.org`), pinned by SHA-256 in the committed `tests/corpus/manifest.json`, fetched at configure into `.deps/corpus/`, and a fetch failure fails the configure loudly. **Amended 2026-11-25:** the fixtures moved to an Aptix-owned Cloudflare R2 bucket served at `examples.iris.aptix.bio`, same paths (`spec-validation/<file>`); every pinned digest is unchanged except the two 1.1 fixtures regenerated by D29, and the old host is no longer named by the manifest. **Amended 2026-11-28:** a regenerated fixture is hosted under a new object name, the two 1.1 fixtures regenerated by D32 under `spec-validation/v2/`, and the replaced bytes stay at their old URLs, so every digest an earlier commit pins keeps resolving; the two regenerated when `MIP_LEVELS` left (D29, retired 2026-11-29) are under `spec-validation/v3/`. | A digest makes a hosted corpus reproducible; a skipped corpus test would narrow the gate silently. | 2026-08-12 · Phase 6 |
| D17 | **`METADATA_FREE_TEXT` and `METADATA_I2S` are told apart by the attributes' version.** Free text carries version zero; I2S a nonzero I2S version; an unversioned I2S claim is free text. The schema gives `METADATA_FREE_TEXT` the value 3, with an errata on the member. | 1.0 aliased both to 1, and two conformance claims sharing a value cannot be distinguished. | 2026-08-18 · Phase 6; amended 2026-11-25: D27 fixes how the nonzero I2S version is packed |
| D18 | **Patient identity is carried only by the clinical stream (`CLINICAL_METADATA`).** `METADATA_I2S` attributes are acquisition facts that identify no individual; `Builder::append_clinical` writes the file's one clinical stream and METADATA names it. | Removing one block then de-identifies a file (`spec/ife_constants.json`, `metadata_formats`). | 2026-11-24 · [b413498](https://github.com/Aptix-Bio/Iris-File-Extension/commit/b413498c959ca30e8a9aac626e13029812a57d3e) |
| D19 | **`IMAGE_ENCODING_PNG` and `ANNOTATION_PNG` are deprecated at 1.1.** The values stay assigned and are never reused; a file that carries one still reads; the Builder refuses them by name through the generated `deprecated_since`. | No writer emits PNG and the open decoder drops it; append-only (D2) retires a value instead of removing it. | 2026-11-24 · [4556534](https://github.com/Aptix-Bio/Iris-File-Extension/commit/45565345674089be95b6277f4c3c9733b408c527) |
| D20 | **The validation layer's diagnostic sink becomes a parallel log** that writer threads append to concurrently, each claiming its range by compare-and-swap, with an atomic failure counter beside it. | The caller-owned `std::string*` sink is a data race under a multithreaded writer, and IFE writes with multiple threads. | 2026-09-15 · VL-1, validation sink race record |
| D21 | **Warnings on and non-fatal; `-Wswitch` over every enumeration switch.** `-Wall -Wextra -Wswitch` (`/W4` on MSVC) in both build systems; no `-Werror`, so a compiler upgrade cannot break the build. A `switch` over an enumeration has no `default:`, so a new enumerator fails at compile time. | A gap class assigned and counted by nobody was FastFHIR's defect of this shape. | 2026-09-09 · RC-10.5 |
| D22 | **The open-source library formerly named Iris-Codec is Iris-Slide**; its namespace is `IrisSlide` and IFE's entry point `is_iris_slide_file`. Dated records keep the old name. | Rename of the consumer, 2026-11-24. | 2026-11-24 |
| D23 | **CI runs on Blacksmith runners**, with labels checked by `tools/runner_labels_lint.py`; workflows stay simple and their steps call CMake. | GitHub-hosted jobs in the organization's private repositories stopped starting over billing on that date; one runner family for every repository. | 2026-11-24 · CI-1, Blacksmith CI and review bot record |
| D24 | **Every pull request from a branch of this repository is reviewed by the Aptix review bot** against `.github/review/rubric.toml`, which the bot reads with its reference files and CODEOWNERS from the default branch. | A pull request cannot change the rules it is judged by. | 2026-11-24 · CI-3 |
| D25 | **The plan lives in `development/`**: this document, WBS.md, RTM.md, [PIPELINE.md](PIPELINE.md) and analysis/. The root `MIGRATION.md`, `TASKS.md` and `architecture.md` were retired into them, with every work-item ID kept. *Amended 2026-11-27 (PlansPrivate_1):* `development/` keeps this document, [PIPELINE.md](PIPELINE.md) and [README.md](README.md), and the code rules a pull request is held to are in [CONTRIBUTING.md](../CONTRIBUTING.md); the work breakdown, the requirements traceability matrix and `analysis/` move to the family's private plans, with every ID, tick and commit link kept, and the style guide and CI-runner rules leave for the family's private conventions, which the review bot reads from its own checkout. A pull request names the items and rows it advances; their ticks are written in the private plans and link its commits. | One layout across the Aptix repositories, and a reference set the review bot can send whole. *Amended:* the design contract stays public, since the code's comments cite its decisions and the format's decisions are public by nature; the plans and the general conventions name private work, and every PublicRepository failure on a public Iris pull request since 2026-11-24 was planning text. | 2026-11-24 · CI-3.6; amended 2026-11-27 · PlansPrivate_1 |
| D26 | **Tile encoding value 3 is `TILE_ENCODING_AV1`**, reassigned in place from AVIF. The tile byte-stream is a bare AV1 sequence in the Low Overhead Bitstream Format (AV1 specification §5.2, https://aomediacodec.github.io/av1-spec/, read 2026-11-25), with no AVIF, ISOBMFF or IVF container: one temporal unit, so one shown frame, per focal plane, and a single-plane tile is one key frame. `IMAGE_ENCODING_AVIF`, for associated images, is unchanged. The witness key was renamed by hand, since `tools/refresh_witness.py` refuses a break. | No file in use carries the AVIF tile encoding, so the value is reassigned outright instead of deprecated beside a new value 4, an exception to D2. Amended 2026-11-25: the code owner sanctions the reassignment of this 1.0 member as an exception to D2 and to the rubric's SpecLedger item, since IFE has no deployed corpus and its hosted fixtures carry no AVIF tiles; the exception is recorded in `tests/wire/README.md`, the record the SpecLedger item names for a reviewed wire correction. Which plane is the key frame and how decode order maps to focal depth are owed (OD-T1). | 2026-11-25 · TE-1 |
| D27 | **Under `METADATA_I2S`, `ATTRIBUTES.VERSION` is the I2S version packed as `major << 8 \| minor`** in the u16: I2S 0.1 is 0x0001, I2S 1.0 is 0x0100; a reader unpacks the major as `VERSION >> 8` and the minor as `VERSION & 0xFF`. Zero stays unversioned, read as free text (D17). The schema (`spec/ife_fields.json`, `spec/ife_constants.json`) and the ife-attributes clause state it as a "shall". | VERSION had no stated encoding, so a writer and a reader could pack the two halves differently and each read the other's claim as another version. The rule is prose about a value and moves no wire fact, so the witness is unchanged. | 2026-11-25 · IV-1 |
| D28 | **Tile encodings 4 and 5 are the GPU block-compressed `TILE_ENCODING_UASTC` and `TILE_ENCODING_XUASTC`**, added in the 1.1 group. Each tile byte-stream is a bare codec stream with no KTX2, .basis or other container: under UASTC, exactly one Zstandard frame (RFC 8878 §3.1.1) whose content is the tile's 16-byte UASTC LDR 4x4 blocks in raster order, ceil(TILE_LENGTH / 4) to a row and as many rows; under XUASTC, exactly one XUASTC LDR bitstream (stream version 1, width and height TILE_LENGTH). Each stream carries one focal plane. Sources, read 2026-11-25: [UASTC LDR 4x4 specification](https://github.com/BinomialLLC/basis_universal/wiki/UASTC-LDR-4x4-Texture-Specification) (16-byte blocks; a transcode to ASTC 4x4 is lossless, to BC7 about 0.75–1.5 dB RGB PSNR lower), [XUASTC LDR specification v1.0](https://github.com/BinomialLLC/basis_universal/wiki/XUASTC-LDR-Specification-v1.0) (one bitstream is one mip level; marked preliminary and subject to change; all 14 ASTC footprints, 4x4 to 12x12), [Basis Universal README](https://github.com/BinomialLLC/basis_universal) (v2.5; Apache-2.0), [RFC 8878](https://www.rfc-editor.org/rfc/rfc8878). | The tile table records the encoding, pixel format and tile length once, so a per-tile container would only repeat them; a reader transcodes the blocks to the format its GPU samples instead of decoding them to pixels. No file in use carries either value. XUASTC's footprint and its bitstream's stability are owed (OD-T3). *Retired 2026-11-28 (BL-11):* no file stores a GPU block encoding, since neither UASTC nor XUASTC reaches JPEG's size at the same quality on tissue. Both members leave `tile_encodings`, and 4 and 5 are undefined, as 0 is, and stay free for a later encoding (amended 2026-11-29: every value `tile_encodings` does not list is undefined, an invalid encoding, so no value a reader meets is left without a meaning): a writer stores neither, which the conformance layer checks at `store()`, and a reader refuses a tile table that declares an undefined value in a file of a version it implements, naming it; in a newer file such a value may be one that version assigns, and is left to the decoder, as the specification's version gating reads a newer file to the extent of what the reader knows. They are removed instead of deprecated because no file carries either value for a `deprecated` mark to keep readable; the code owner sanctions the removal as an exception to D2 and to the rubric's SpecLedger item, recorded in `tests/wire/README.md`. Closes OD-T3 and OD-T4. | 2026-11-25 · TE-2; amended 2026-11-25: D29 sets the mip levels; retired 2026-11-28 · BL-11 |
| D29 | **A block-compressed slide records a fixed number of mip levels once, in `TILE_TABLE.MIP_LEVELS`** (u16, appended to the 1.1 group), instead of per-tile fields in the tile frame. Level n is `TILE_LENGTH >> n` pixels; 0, 1 and absence all mean level 0 alone, as with `Z_PLANES`. Under `TILE_ENCODING_UASTC` the levels sit back to back, finest first, in the stream's one Zstandard frame, level n being ceil(L/4)² 16-byte blocks for L = `TILE_LENGTH >> n`, so each level's offset is computed (a 256-pixel tile with 3 levels: 65,536 + 16,384 + 4,096 bytes); the coarsest level is at least 4 pixels, and a reader refuses a count that breaks it (`FileError::CONFORMANCE`). Under `TILE_ENCODING_XUASTC` the count is 0 or 1. Under every other encoding the field carries no meaning: writers write zero and readers ignore it. Resolves OD-T2. | Per-tile level sizes in the frame would add bytes to every tile and make the optional frame required. XUASTC stays at one level because a bitstream records no total length: the Full Arithmetic profile has no header after its profile byte ([XUASTC LDR Arithmetic Profile](https://github.com/BinomialLLC/basis_universal/wiki/XUASTC-LDR-Arithmetic-Profile), "Profile Header - Full Arithmetic"), and the Full Zstd profile allows unused data after its last section ([XUASTC LDR Specification v1.0](https://github.com/BinomialLLC/basis_universal/wiki/XUASTC-LDR-Specification-v1.0), "Zstd Profile Details"), both read 2026-11-25; concatenated levels could not be split without the per-tile sizes this decision excludes (OD-T4). The field was appended to the 1.1 group while 1.1 is a draft, so the two hosted 1.1 fixtures, whose TILE_TABLE predates it, are regenerated. *Retired 2026-11-29 (BL-11):* the two encodings this decision served leave the specification (D28, retired), and `TILE_TABLE.MIP_LEVELS` leaves the draft 1.1 group with them, so the 1.1 TILE_TABLE is 46 bytes, TILE_LENGTH its last field. The read path's mip-level check and `Abstraction::TileTable::mipLevels` leave too. Version 1.1 is a draft, so the field is removed instead of reserved, which would carry two bytes with no meaning in every file; the cost is that the two hosted 1.1 fixtures are regenerated once more (D16) and the decode goldens are rewritten. | 2026-11-25 · TE-2.4; retired 2026-11-29 · BL-11 |
| D30 | **No exception crosses the public read API.** `abstract_file_structure`, `generate_file_map`, `create_parser` and the Parser's `abstract_file_structure`, `abstraction`, `tile`, `tile_planes`, `image`, and `Recovery::scan`, `find_gaps` and `census`, are `noexcept` and return an `Iris::Result` under `Domain::IRIS_FILE_EXTENSION`; what each produces is written through its last, non-`const` reference argument, only on success. `abstraction` writes a `const Abstraction::File*` to the Parser's one cached lift; `create_parser(const ParserDesc&, Parser&)` writes the `Parser` handle (*amended 2026-11-26:* it replaces `Parser::open(path, parser)`, in the `create_<name>(const <Name>Desc&, <Name>&)` form an object made from a descriptor takes, CONTRIBUTING.md, "Types and names", adopted the same day). Inside the module the read path throws `Failure` (`src/IFE_Failure.hpp`), carrying its `FileError`, and `boundary()` returns it. `FileError` gains NO_SUCH_TILE, NO_SUCH_IMAGE, NOT_MAPPED, TOO_LARGE, UNEXPECTED_EXCEPTION and SYSTEM_ERROR, appended; a `std::system_error` (a thread the system would not start) is SYSTEM_ERROR. The Builder's API follows (R-9). **Amended 2026-11-30 (BL-14):** a `Failure` and the `Result` it becomes record where the failure was made as Iris-Headers' `Iris::Location`, the file and the line, with no function name, so no binary carries a function signature per failure site. **Amended 2026-12-03 (R-10.20.20):** `Builder::append_cipher` is the first Builder call to follow: `noexcept`, returning a `Result` and writing its `CipherRunPlacement` through its last argument, only on success. `FileError` gains BUILDER_FINALIZED and ARENA_EXHAUSTED, appended; input that would break the specification is CONFORMANCE, and a run past the 40-bit range VALUE_TOO_WIDE. The arena's exhaustion is thrown as a `Failure`, which is a `std::runtime_error`, so the Builder calls that still throw keep their type until R-9. *Amended 2026-12-03 (R-10.20.21):* `FileError` gains NO_SUCH_ROW, appended, for an entropy-table row or symbol the block does not hold. | A boundary returns a `Result` and writes its value through an output reference, with no value-carrying result type (CONTRIBUTING.md, "Errors at the public boundary"), so every boundary in the family has one failure mechanism. A throwing read path made each consumer wrap every call in its own `try`, and the `std::runtime_error` it caught had lost the `FileError` validation reports for the same fault. A pointer to the cached lift keeps the read path a copy-free lens (D14); a copy per call would rebuild every tile entry's vector. | 2026-11-25 · R-8 |
| D32 | **An optional `FILE_SUMMARY` block repeats the byte range of each block a reader needs before its first tiles**, so a reader that fetches byte ranges can open a slide in two requests: the file header with the summary, then the listed blocks. `FILE_HEADER` gains `SUMMARY_OFFSET` in the 1.1 group (the header grows from 38 to 46 bytes, the fields 1.0 defines unmoved), NULL_OFFSET in a file without one; the block (recovery tag 18, 90 bytes) holds an offset and a size for the tile table, the layer extents, the tile offsets, the metadata and the ICC profile. An encoder *should* place it immediately after the header and the listed blocks next to one another; IFE requires no block order, and a reader follows `SUMMARY_OFFSET` and each offset wherever they lead. The offset chain from the header is authoritative: a reader that uses the summary compares each offset with the chain's and discards the summary on any disagreement, and a writer that moves a listed block rewrites the summary or nulls `SUMMARY_OFFSET`. Recovery counts a summary slot that agrees with the chain as corroboration and a summary slot that claims a block alone as the block's link. Settles OD-S1 (1.1) and OD-S2 (the listed blocks only). *Amended 2026-12-02 (D36):* the summary also lists the codec cipher's run, `CIPHER_RUN_OFFSET` and `CIPHER_RUN_SIZE`, so it holds six pairs in 106 bytes and a reader fetches the cipher in the same second request. *Amended 2026-12-06 (SB-1.3):* the Builder reserves the summary right after the header before its first claim (`BuilderCreateInfo::summary`, on by default) and fills it at `finalize` from the blocks the caller placed: each pair the block's offset and its extent at the file's version, and the cipher run the placement `append_cipher` returned, passed as `BuilderFinalizeInfo::cipher`. A placement that disagrees with the tile table's CIPHER_OFFSET is refused, naming both, and so is a listed block whose handle does not validate (an offset holding another block), naming the block, its offset and the check that failed. The caller still places every block (D7), and `summary = false` writes the earlier layout. Placement after the header stays a recommendation: a reader follows SUMMARY_OFFSET wherever it leads. | Today a remote reader needs three dependent reads before it can locate a tile (header, tile table, then the tile offsets and extents), about 40 to 90 ms each from an object store *(an estimate, to measure)*; a file without the summary costs no more than it does now. A footer read with a suffix range was weighed and rejected, since a suffix range is not CORS-safelisted and a browser would pay a preflight on every slide; reserving the tables at the front would need the tile count before any tile is written. | 2026-11-26, amended 2026-11-27 and 2026-11-28 · SB-1 |
| D33 | **A parse at version V reads and requires exactly what versions up to V define.** Each version's fields are one block (`spec/ife_fields.json`, grouped by `ife_version`), and every size a reader uses is the size at the file's version: a block's bounds, where its entries or payload begin, an entry's width, recovery's widths and the root's bootstrap (`header_size_at`, `entry_size_at`, `read_width`; `FILE_HEADER::since` for the root). A block whose own fields arrived after the block has a size at its first version too, the primitive alone. A fixed-location block may grow by an appended group and may not shrink (`check_permanence`); a block whose payload follows its header may not gain header fields after its first version, since no field records the header's length (`--validate`, rule 6c). | A 1.0 block that ended where the file did was refused, because its bounds were checked against the newest size; a 1.0 file with one damaged magic bit was read as 1.1; every 1.1 file without a summary failed `generate_file_map`. An audit on 2026-11-28 found sixteen such sites, four reachable with today's specification and the rest at the next version step, using test specifications that grow every block. | 2026-11-28 · SB-1 |
| D34 | **A revision in `spec/ife_header.json` may carry `changes`, a list of non-empty sentences after its one-sentence summary, with the compatibility-affecting changes first.** The specification's Revision History renders the list as bullets under the summary, and `tools/release_guard.py` renders the same list in the release notes, so the two agree; `--validate` refuses a `changes` that is not a list of non-empty strings. *Amended 2026-12-02 (R-10.20):* each change is an object, its `text` and the `sections` it modifies (the anchors of the specification's sections); `--validate` refuses a change that names no section or one the narrative does not anchor, the Revision History renders the sections after the bullet as cross-references by title, and the release notes print their titles, so a reader knows where to look. | The 1.1 summary had grown to one paragraph that ran every change together, which made the revision hard to read. | 2026-11-28 · SB-1 |
| D36 | **The codec cipher is a set of slotted entries** (an array of them since R-10.20.28, amended below). *As first decided:* `CIPHER` (1.0 `BLOCK`) gains `ENTRIES_OFFSET` in the 1.1 group, addressing `CIPHER_ENTRIES`: one entry for each range of layers, each with a typed slot for the ONNX model, the codebook, its entropy tables and the cipher stream offsets (recovery tags 19 to 23). A codebook needs the entry's model, stream offsets need its entropy tables, and VQ index streams its codebook too; each layer is served by one entry at most, and one block may fill a slot in several entries. *Amended 2026-12-02:* the entropy tables are rows of symbol frequencies, each row its own length, that any stream format codes against, and they stand alone in an entry; a VQ index stream codes with row 0, whose symbol count is the codebook's K. One block then serves any stream format, including one whose rows differ in length. Every block is defined in the specification, and no entry carries a hash. An encoder *should* write the cipher's blocks back to back and record the run in `FILE_SUMMARY` (`CIPHER_RUN_OFFSET`, `CIPHER_RUN_SIZE`). A VQ index stream is rANS-coded in lanes against row 0 of its entry's tables; IFE slices the lanes and never decodes them. `Builder::append_cipher` lays the cipher down in place on the caller's memory (`BuilderCreateInfo::memory`, `head`), since the model and the indices exist only after the tiles are encoded. *Amended 2026-12-03 (R-10.20.20):* `CipherEntryView::EntropyTables` is a lens over the block's payload, its `row`, `symbols` and `frequency` accessors finding a row in place, so `Parser::cipher_entry` builds no vector (D14). *Amended 2026-12-03 (R-10.20.21):* each accessor returns a `Result` and writes its value through its last argument, only on success: NO_SUCH_ROW past the rows or a row's symbols, PAYLOAD_OVERRUN for a payload shorter than its counts, so an index past the table is refused with the index instead of answered with 0 or an empty span, since a caller cannot tell such an answer from a row that holds no symbols. *Amended 2026-12-03 (R-10.20.22):* the rANS coder's parameters are named constants of the 1.1 draft (`cipher_rans`: RANS_STATE_BITS, RANS_STATE_LOWER_BOUND, RANS_REFILL_BITS), so any rANS decoder configures itself from the specification alone; the validator, the Parser and the Builder check a VQ index stream's framing (LANES, LENGTHS, SIZE) and none of the coder's rules (a run's length against the state and its words, the initial state's bound), which are the coder's own, checked by a decoder configured from `cipher_rans`, so IFE defines the serialization and no one coder's implementation. *Amended 2026-12-03 (R-10.20.26):* `CIPHER_CODEBOOK`'s f32 field `SCALE` is named `MULTIPLIER` (`CipherCodebookInfo::multiplier`, `CipherEntryView::Codebook::multiplier`), so it is not read as the layer extents' `SCALE`, a layer's resolution; its type, offset and meaning are unchanged. The field is new in this draft and has reached no release or main, so the rename breaks no recorded fact; its witness key, added by this change, is renamed by hand because the refresh tool records no removal. *Amended 2026-12-03 (R-10.20.28):* the codec cipher is the entries array itself. `CIPHER` is an `ARRAY` whose entries are the ones above, addressed by `TILE_TABLE.CIPHER_OFFSET` with no block between, as `METADATA` addresses `IMAGES`; `CIPHER_ENTRIES` and `ENTRIES_OFFSET` are gone, and the cipher's recovery tags are 19 to 22. The code owner sanctioned changing `CIPHER`'s 1.0 primitive (2026-12-03), an exception to D2: 1.0 reserved the block and allowed it only under the reserved `TILE_ENCODING_IRIS`, the frozen 1.0 corpus witness carries none, and IFE is in alpha. A 1.0 file that carries the reserved header alone now fails validation. An array begins with the universal header a 1.0 reader checks, so a 1.0 reader of a 1.1 file is unaffected. | A table is coded against one codebook and a stream against one table, so the dependency belongs inside one entry, and typed slots let the generated walk, `generate_file_map` and recovery follow every edge. A licence covers making a codec's files; reading them stays open to every reader, since keeping a reader from a patient's slide would be information blocking. The footer block planned for a later version hashes the whole file, so a hash in each entry would repeat it. The run lets a reader that fetches byte ranges read the cipher in one request without IFE mandating a block order (D7). | 2026-12-02 · R-10.20 |
| D37 | **The 1.0 rule tying `TILE_TABLE.CIPHER_OFFSET` to `TILE_ENCODING_IRIS` is relaxed in 1.1**: the offset is a valid codec cipher or `NULL_OFFSET` under any tile encoding. An exception to a ratified requirement, as D26 and D28 record theirs. | JPEG and AV1 slides carry their post-filter model and codebook in the cipher. No reader has enforced the rule, and every reader to date ignores the block's contents, so a 1.0 reader of a 1.1 file is unaffected. | 2026-12-02 · R-10.20 |
| D38 | **The specification carries no development history.** Its narrative, its JSON descriptions and its revision history state what a revision requires, each change measured against the ratified revision before it; decision dates, changes between drafts, open questions and who sanctioned an exception live in this document, the plans and `tests/wire/README.md`. A date appears in the specification only as a revision's ratification date. `--validate` refuses a date anywhere else in the specification's text. | The specification is the product a reader implements against; a draft's history is development, and published beside the rules it reads as part of them. | 2026-12-02 · R-10.20 |
| D39 | **IFE reads only the bytes its caller holds; a remote slide is read through Iris-Slide's phantom.** The library parses, validates, recovers and builds over a mapping or buffer the caller provides, and fetches nothing: `Iris::File::Window` and its Emscripten transport `fetch_http_range`, which fetched a remote file's ranges on demand and kept each page for the window's life, are removed (WR-1). Iris-Slide's phantom asks its caller's transport for each byte range and reads the landed bytes with this library's Parser, Builder and generated readers, and each of its bindings brings its own transport (Python's `urllib`, the browser's `fetch()`). The `wasm` CI job compiles the static library for wasm32 in place of the window. | No IFE reader called the window: its one caller was Iris-Slide's JavaScript module, which the phantom replaces. A second remote reader here would keep a second cache of the same bytes and wait on each range, where the phantom plans windows of tiles and lands them into one arena without waiting; and a byte-structure library that also does I/O carries a transport its other consumers never use. | 2026-12-07 · WR-1 |

### 1.1 Decisions owed

Each has a default that lets work proceed; the maintainer decides. A closed
question keeps its row, with the date and the reason it closed.

| ID | Question | Default |
|---|---|---|
| OD-R1 | Where does recovery's `apply` write? FastFHIR copies the stream into a `std::vector`; a slide is gigabytes. | Into a writable mapping the caller supplies (a clone or copy of the file). Recovery never writes the source. |
| OD-R3 | One parent per block and per stream (H5). The spec does not forbid two tile entries sharing a stream, such as a deduplicated blank tile. | H5 is a hard constraint on the 16 declared edges and on tile entries, with a "shall not" for shared streams in the 1.1 draft. Nested attribute values are exempt: the format lets two share one structure (`test_shared_nested_structures_are_validated_once`). RB-0 found no sharing. *Amended 2026-11-28 (D32):* the declared edges are 22, and a `FILE_SUMMARY` slot repeats a chain link, so the census counts its agreeing claim as corroboration and its lone claim as the block's link, which keeps each block to one parent. *Amended 2026-12-02 (D36, R-10.20.7):* one block may fill a slot in several cipher entries, so a child only cipher-entry slots claim keeps its first claim, as a nested value's does. |
| OD-R4 | `FILE_REVISION` implies in-place edits, which leave superseded blocks with valid witnesses. | Treat them as orphans; RB-5 adds a test that a superseded block is never attached. No writer edits in place today. |
| OD-R5 | Recovery's public shape. | FastFHIR's: `Recovery(const FileAccessInfo&)` with `census` / `recover` / `apply`, in `IFE_Recovery.hpp` (advanced tier). `RepairClass` becomes FastFHIR's seven. |
| OD-T1 | Which focal plane a `TILE_ENCODING_AV1` stream codes as its key (in-focus) frame, and how the decode order of its shown frames maps to focal depth. | Unspecified: the specification says both are open, and no field (such as a key-plane index) or ordering rule is added until the maintainer decides. No writer emits AV1 tiles yet. |
| OD-T3 | XUASTC LDR's block footprint for tiles (4x4 is proposed), and whether a bitstream written today stays decodable by later Basis Universal versions: its specification v1.0 is marked preliminary and subject to change (read 2026-11-25). | ~~Unrestricted: the specification takes the footprint from the bitstream's ASTC Block Size Index and requires stream version 1; the NOTE under XUASTC Tile Byte-Streams marks both open.~~ **Closed 2026-11-28 (BL-11):** `TILE_ENCODING_XUASTC` left the specification (D28, retired), so neither its footprint nor its bitstream's stability is owed. |
| OD-T4 | How a `TILE_ENCODING_XUASTC` tile carries mip levels beyond level 0. An XUASTC LDR bitstream is one mip level and records no total length (D29), so levels concatenated in one tile byte-stream cannot be split without a size stored per tile, which D29 excludes. | ~~One level: `MIP_LEVELS` is 0 or 1 under XUASTC, and a reader refuses more. A reader that needs coarser levels transcodes level 0 and samples it, or the slide uses `TILE_ENCODING_UASTC`.~~ **Closed 2026-11-28 (BL-11):** `TILE_ENCODING_XUASTC` left the specification (D28, retired), and `MIP_LEVELS` left the specification (D29, retired). |

---

## 2. Layers

A field's offset exists in exactly one place, and every other place derives
from it.

```mermaid
flowchart TD
    J["spec/*.json<br/>the format's single source of truth"]
    G["generate_IFE.py → generator/<br/>emitters"]
    B["generated_source/IFE_Blocks.hpp/.cpp<br/>one typed handle per block,<br/>in the build tree"]
    V["generated_source/IFE_Validation.cpp<br/>validate() / validate_deep()"]
    M["generated_source/IFE_Map.hpp<br/>wire tag &lt;-&gt; MapEntryType,<br/>reference_fields_view"]
    P["include/IFE_Primitives.hpp<br/>the 5 primitive shapes + reader policy"]
    T["src/IFE_Runtime.cpp<br/>abstract_file_structure — the read path"]
    R["src/IFE_Recovery.cpp<br/>the recovery census"]
    BU["src/IFE_Builder.cpp<br/>Iris::File::Builder — the write handle"]
    PA["src/IFE_Parser.cpp<br/>Iris::File::Parser — the read handle"]
    MEM["Iris-Headers Iris::Memory<br/>the never-remapped arena"]
    A["include/IrisFileExtension.hpp<br/>public API + value types"]
    D["spec/ife_spec.adoc + generated_docs/<br/>the specification"]

    J --> G --> B & V & M
    J --> D
    B --> P
    P --> T & R
    M --> T & R
    A --> T
    T --> PA
    B --> BU
    MEM --> BU & PA
```

A schema edit needs a `cmake .` before it reaches a build directory, since
generation runs at configure.

### Who owns which fact

| Fact | Owner | Never |
|---|---|---|
| a field's offset and width | `spec/*.json` → generated handle | a literal in hand-written code |
| what type a slot must point at | the parent's generated accessor, and `reference_fields_view` for code that walks the graph generically (both compiled from `points_to`) | read from the wire |
| a block's extent | the block's own `extent()` | fabricated, or taken from the arena's capacity |
| an array's element shape | the parent's compiled handle | derived from the array's wire tag |
| how many entries an array has | its stamped `COUNT`, bounded by arena geometry (`readable_entries`) | a walk that stops at the first invalid entry |
| whether a block is the one it claims to be | `validate()`, a handle's bool (D12) | an offset that merely lands in range |
| how to repair a damaged block | the recovery engine, being rebuilt (§5) | the read path, which refuses |
| how the stream is mutated: claims, bounds, fills, tile placements and frames | `Builder` | the application calling it |
| the layout: which block goes where, in what order | the application, through the order of its `append_*` / `claim` + `fill` calls (D7) | the `Builder` |
| the file's name, and moving it | the application | the `Builder` |

### The handles, and the split with an application

| Layer | Owns | Leaves to the other side |
|---|---|---|
| application (an encoder) | sources, compression, threads and which thread encodes which tile, progress, the layout, file names and moving files | claim arithmetic, bounds, `base + offset` writes, `store` / `size_of` |
| `Builder` | the reservation, byte-space claims and fills, every block write, the tile placements, tile frames, the completeness check, the header, a closed file at `finalize` | threads, scheduling, codecs, the layout, choosing or moving files |
| application (a slide reader) | decompression, pixel formats, output buffers | mapping the file, `base + offset` |
| `Parser` | the read-only mapping (owned via `create_parser`), validation, the lifted structure, bounds-checked byte spans, each returned through a `Result` (D30) | decoding |

Writing to a temporary file and moving it into place is the application's
policy: it names the file, hands the path to `Builder::create`, and moves the
file once `finalize` returns. The Builder's contract is to leave the file
complete, truncated and closed. A new feature that decides *what or where*
belongs to the application; one that decides *how the bytes are laid down*
belongs to the Builder.

**The same verbs as FastFHIR.** The handles mirror FastFHIR's (`FF_Access.hpp`,
`FF_Builder.hpp` and its Python module), so a programmer who knows one reads
the other. IFE's Python bindings (R-4) follow FastFHIR's `ff.Memory` /
`ff.Builder` the same way.

| Concept | FastFHIR | IFE |
|---|---|---|
| make a writer | `FF_CreateBuilder({capacity, filepath, …})` | `Builder::create({capacity, filepath, tile_frames})` |
| write a block at the head, get its offset | `builder->append(T)` | `builder->append(XxxCreateInfo)`; `append_tile` / `append_image` / `append_clinical` for the streams |
| report what the writer placed | the offsets `append` returns | `tile_offsets()`, `image_entries()`; the caller composes TILE_OFFSETS and IMAGES from them |
| read the stream being built | `Builder_t::query()` → `Parser` | `query()` → `Parser` |
| reserve raw space | `claim_child_space(bytes)` | `builder->claim(bytes)` |
| write into space claimed earlier | `claim_child_space` + a four-argument `STORE_*` | `builder->fill(offset, XxxCreateInfo)` |
| name the root(s), then seal | `set_root(handle)`, then `finalize(algo)` | `finalize({tileTable, metadata, revision, cipher})`; the header has two roots, and the summary is filled from them (D32) |
| read | `Parser(buffer, size)`, `Parser(Memory)` | `Parser(FileAccessInfo)`, `create_parser({filepath}, parser)` |

---

## 3. Block governance

**Who governs a block.** Every block's layout, offsets, enumerations and
conformance clauses are governed by `spec/ife_fields.json` and
`spec/ife_constants.json` under D2; a change to a block is a change to those
files, reviewed as a wire change (`--validate` against the witness, the witness
refreshed in the same pull request). A revision is ratified in
`spec/ife_header.json` with an ISO date (R-3.1), and `tools/release_guard.py`
refuses to release a draft. `.github/CODEOWNERS` gives `spec/` and the
generator to the maintainer. A block whose content another specification
defines says so in its `specified_by` key; IFE then governs only where the
bytes are and how many.

**Identity classes.** *none*: structural or numeric fields only. *rule: none*:
can hold free text, and D18 forbids identifying content; the writer controls
it and a reader cannot verify it. *pixels may identify*: an image whose
pixels can show identity (a slide label). *identity*: the block exists to
carry identity.

| Block | Shape (§4) | Since | Reached from | Content governed by | Written by | Read by | Identity |
|---|---|---|---|---|---|---|---|
| `FILE_HEADER` | FILE_HEADER, byte 0 | 1.0 | — (the root) | IFE | `finalize` | `Parser`, `is_iris_slide_file`, `validate_file_structure` | none |
| `TILE_TABLE` | BLOCK | 1.0 | `FILE_HEADER.TILE_TABLE_OFFSET` | IFE | `set_tile_table`, then `append`/`fill` | `Parser` | none |
| `CIPHER` | ARRAY | 1.0, reserved; its entries 1.1 | `TILE_TABLE.CIPHER_OFFSET`, under any tile encoding (D37) | IFE (D36) | `Builder::append_cipher` | `validate_file_structure`, `Parser::cipher_entry`, `Parser::cipher_lanes` | none |
| `CIPHER_ONNX_MODEL` | BYTE_ARRAY, `external` | 1.1 | a cipher entry's `ONNX_MODEL_OFFSET` | ONNX; IFE governs `CONTRACT` | `append_cipher` | the validator, `Parser::cipher_entry`; the application runs it | none |
| `CIPHER_CODEBOOK` | BYTE_ARRAY | 1.1 | a cipher entry's `CODEBOOK_OFFSET` | IFE | `append_cipher` | the validator, `Parser::cipher_entry`; the application applies it | none |
| `CIPHER_ENTROPY_TABLES` | BYTE_ARRAY | 1.1 | a cipher entry's `ENTROPY_TABLES_OFFSET` | IFE; what a row codes is the stream format's | `append_cipher` | the validator, `Parser::cipher_entry` (each row sliced); the stream's decoder | none |
| `CIPHER_STREAM_OFFSETS` | ARRAY | 1.1 | a cipher entry's `STREAM_OFFSETS_OFFSET` | IFE | `append_cipher` | `Parser::cipher_lanes`; its format by `Parser::cipher_entry` | none |
| cipher streams | headerless byte runs | 1.1 | a `CIPHER_STREAM_OFFSETS` entry (OFFSET, SIZE) | the stream format (`cipher_streams`); IFE governs the lane framing | `append_cipher` | `Parser::cipher_lanes` | none |
| `LAYER_EXTENTS` | ARRAY | 1.0 | `TILE_TABLE.LAYER_EXTENTS_OFFSET` | IFE | `append`/`fill` from the tile table | `Parser` | none |
| `TILE_OFFSETS` | ARRAY | 1.0 | `TILE_TABLE.TILE_OFFSETS_OFFSET` | IFE | composed by the caller from `tile_offsets()` | `Parser::tile()` | none |
| `TILE_PIXEL_DATA` | TILE_FRAME (backward), optional | 1.0; frame trailer 1.1 | a `TILE_OFFSETS` entry (OFFSET, SIZE) | the tile encoding; IFE governs only the frame | `append_tile`, `append_null_tile` | `Parser::tile()`, `tile_planes()` | none *(inference: a tile holds compressed tissue pixels, and a label is an associated image)* |
| `METADATA` | BLOCK | 1.0 | `FILE_HEADER.METADATA_OFFSET` | IFE | `claim` early, `fill` last | `Parser` | none |
| `ATTRIBUTES` | BLOCK | 1.0 | `METADATA.ATTRIBUTES_OFFSET` | `metadata_formats`; I2S for `METADATA_I2S` | `append`/`fill` | `abstract_file_structure` | rule: none |
| `ATTRIBUTE_SIZES` | ARRAY | 1.0 | `ATTRIBUTES.SIZES_OFFSET` | IFE | from the caller's pairs | `abstract_file_structure` | none |
| `ATTRIBUTE_BYTES` | BYTE_ARRAY | 1.0 | `ATTRIBUTES.BYTES_OFFSET` | `metadata_formats` | from the caller's pairs | `abstract_file_structure` | rule: none |
| `IMAGES` | ARRAY | 1.0 | `METADATA.IMAGES_OFFSET` | IFE | composed from `image_entries()` | `Parser::image()` | none |
| `IMAGE_BYTES` | BLOCK | 1.0 | an `IMAGES` entry's `BYTES_OFFSET` | the image encoding | `append_image` | `Parser::image()` | pixels may identify (a label image) |
| `ICC_PROFILE` | BYTE_ARRAY, `external` | 1.0 | `METADATA.ICC_COLOR_OFFSET` | ICC.1 (International Color Consortium) | `append`/`fill` | `Parser` | none |
| `ANNOTATIONS` | ARRAY | 1.0 | `METADATA.ANNOTATIONS_OFFSET` | IFE | `append`/`fill` | `abstract_file_structure` | none |
| `ANNOTATION_BYTES` | BYTE_ARRAY, `external` | 1.0 | an `ANNOTATIONS` entry's `BYTES_OFFSET` | the entry's `annotation_types` value | `append`/`fill` | `abstract_file_structure` | rule: none |
| `ANNOTATION_GROUP_SIZES` | ARRAY | 1.0 | `ANNOTATIONS.GROUP_SIZES_OFFSET` | IFE | `append`/`fill` | `abstract_file_structure` | none |
| `ANNOTATION_GROUP_BYTES` | BYTE_ARRAY | 1.0 | `ANNOTATIONS.GROUP_BYTES_OFFSET` | IFE | `append`/`fill` | `abstract_file_structure` | rule: none |
| `CLINICAL_METADATA` | BYTE_ARRAY | 1.1 | `METADATA.CLINICAL_OFFSET` | `clinical_encodings`: HL7 v2, FHIR JSON, FastFHIR | `append_clinical`, one per file (D18) | `abstract_file_structure` | identity |
| `FILE_SUMMARY` | BLOCK, optional | 1.1 | `FILE_HEADER.SUMMARY_OFFSET` | IFE (D32) | the Builder: reserved after the header and filled at `finalize` (SB-1.3); with `summary = false` or on the caller's arena, the caller, with the generated `store` | the generated handle and validator | none |

```mermaid
flowchart LR
    FH["FILE_HEADER"] --> TT["TILE_TABLE"]
    FH --> MD["METADATA"]
    TT --> CI["CIPHER"]
    CI -->|"entry slots"| OM["CIPHER_ONNX_MODEL"]
    CI -->|"entry slots"| CB["CIPHER_CODEBOOK"]
    CI -->|"entry slots"| ET["CIPHER_ENTROPY_TABLES"]
    CI -->|"entry slots"| SO["CIPHER_STREAM_OFFSETS"]
    SO -->|"entry OFFSET, SIZE"| CS["cipher streams<br/>headerless"]
    TT --> LE["LAYER_EXTENTS"]
    TT --> TO["TILE_OFFSETS"]
    TO -->|"entry OFFSET, SIZE"| TP["TILE_PIXEL_DATA<br/>frame optional"]
    MD --> AT["ATTRIBUTES"]
    AT --> AS["ATTRIBUTE_SIZES"]
    AT --> AB["ATTRIBUTE_BYTES"]
    MD --> IM["IMAGES"]
    IM -->|"entry BYTES_OFFSET"| IB["IMAGE_BYTES"]
    MD --> IC["ICC_PROFILE"]
    MD --> AN["ANNOTATIONS"]
    AN --> GS["ANNOTATION_GROUP_SIZES"]
    AN --> GB["ANNOTATION_GROUP_BYTES"]
    AN -->|"entry BYTES_OFFSET"| ABY["ANNOTATION_BYTES"]
    MD --> CM["CLINICAL_METADATA<br/>1.1, identity"]
    FH -.->|"1.1, optional"| FS["FILE_SUMMARY<br/>repeats six ranges"]
    FS -.-> TT
    FS -.-> LE
    FS -.-> TO
    FS -.-> MD
    FS -.-> IC
    FS -.-> CI
```

The 27 `points_to` edges (21 in block headers; 6 in array entries, four of
them a cipher entry's slots; seven dashed above, `FILE_HEADER.SUMMARY_OFFSET`
and `FILE_SUMMARY`'s six, D32) are what `reference_fields_view` and the census
walk; the u40 OFFSET of a tile entry and of a cipher stream offset entry, and
nested attribute values, are read by hand (RB-2).

---

## 4. The five primitives

Every block instantiates exactly one shape (`include/IFE_Primitives.hpp`).
Recovery dispatches on the shape, since the three families are walked
differently.

```mermaid
classDiagram
    class BlockHeader {
        +VALIDATION u64 = own offset
        +RECOVERY u16 = 0x55xx
        +signature_matches(base, off, size) bool
        +validate_offset(...) Witness
    }
    class ArrayHeader {
        +STRIDE u16
        +COUNT u32
        +entries: fixed-width, inline
    }
    class ByteArrayHeader {
        +COUNT u32
        +payload: opaque run, no children
    }
    class FileHeader {
        +MAGIC 'Iris'
        +no VALIDATION: the root at byte 0
    }
    class FrameHeader {
        +VALIDATION u40 at anchor-5
        +TILE_INDEX u32 at anchor-9
        +grows BACKWARD from the stream
    }
    BlockHeader <|-- ArrayHeader
    BlockHeader <|-- ByteArrayHeader
```

* a **BLOCK** is a set of slots: walk its accessors;
* an **ARRAY** is a stride and a count over inline entries that carry no
  witnesses of their own, so the array's `VALIDATION`/`RECOVERY` cover all of
  them, and losing an array loses its whole contents;
* a **BYTE ARRAY** is an extent with no children: a leaf;
* the **FRAME** is the only structure laid out backward, and it is optional,
  so the offset that names a stream is the same with or without one
  ([DESIGN_NOTES.md](DESIGN_NOTES.md), "TILE_PIXEL_DATA grows backwards").

---

## 5. Recovery

**What exists.** The census (RB-3): `Recovery::scan()` finds blocks by their
u64 self-offset and `0x55xx` tag, and frames only by an exact u40 self-offset
with a plausible `TILE_INDEX` and `Z_PLANES`; `Recovery::census()` takes the
scan's blocks as anchors, chains each hole from where it starts, and opens a
question for every reference a flip damages. `generate_file_map` and the
census read references through one walk, `slots_of()`. A cipher stream is
charged to the `CIPHER_STREAM_OFFSETS` entry that names it and judged by its
place alone, as an unframed tile stream is; since a cipher run's streams lie
right after the entries naming them, a stream the array before it names counts
as that array's boundary however its stamp was damaged. The read-path damage
sweep (`ife_damage_sweep_tests`, RB-1) holds every public read entry point
inside the file for every single-bit flip of every fixture.

**What is being rebuilt.** The branch solver (RB-5), tile streams (RB-6), the
report and `apply` (RB-7), calibration (RB-8) and the documentation (RB-9),
on the design recorded in the recovery rebuild of 2026-09-28. The engine
removed on 2026-09-28 and its work orders of 2026-08-28 are recorded with it,
in the private plans (D25);
each of its lessons must reappear as a test of the census engine.

```mermaid
flowchart TD
    C["Recovery(FileAccessInfo)<br/>trusted extent + version"] --> S["scan(), on threads<br/>blocks: u64 self-offset + 0x55xx tag<br/>frames: exact u40 + a TILE_INDEX in range"]
    GM["generate_file_map()"] --> W["slots_of()<br/>the generated slot table"]
    W --> CE
    S --> CE["census()<br/>anchors, edges, islands, chained holes, open points"]
    CE --> CY{"solver cycle (RB-5)"}
    CY -->|"arrays"| AE["derive<br/>STRIDE, COUNT, VersionSkew"]
    AE --> CY
    CY -->|"slots"| T["candidates, then tree, then components"]
    T --> D["decide<br/>owners, anchors, new questions (RAM only)"]
    D --> CY
    CY -->|"nothing changed"| RP["report (RB-7)<br/>verdicts with planned writes, header verdicts"]
    RP --> AP["apply(report, target)<br/>each group lands whole or rolls back"]
```

The census, `scan()`, `slots_of()` and the damage sweep exist in the tree; the
nodes marked RB-5 and RB-7 are the plan. DESIGN_NOTES.md, "Recovery", carries the
rules the flip sweep paid for.

---

## 6. Known gaps

Recorded so they are not rediscovered as defects.

* **A damaged file cannot be reopened in-process.** Since RC-10.1 a handle's
  bool is `validate()`, so `abstract_file_structure()` returns a failure
  `Result` on a structurally damaged file (58–65 % of one-bit trials). Reopening one needs
  the rebuilt solver and `apply` (RB-5 to RB-7). Reference-level integrity is
  not content-level integrity: a flipped inline scalar has no second witness
  and reads back changed (RC-10.2).
* **Iris-Slide writes no tile frames on single-plane layers yet.** `TILE_INDEX`
  is the only identity witness in the format; the Builder frames every tile by
  default, and the encoder's policy is RC-10.3.
* **Block edges have no identity witness.** A flipped offset landing on a valid
  block of the same type satisfies both witnesses at the new address, so
  recovery calls it intact, correctly. Closing it needs a third witness, a spec
  change (RC-10.4).
* **Warnings are on and not fatal** (D21). `-Wswitch` protects `to_result`
  (over `Check`) and the `slice_attributes` switches (over `SliceError`) only
  while they have no `default:`.
* **Iris-Headers is fetched at `main`** (`IFE_IRIS_HEADERS_GIT_TAG`), so a push
  there can change this build with no change here; pinning is BL-7.
* **Every test target is registered in both `tests/tests.cmake` and
  `tests/tests.bzl`.** A defect reachable through only one build system is
  invisible, which has happened ([PIPELINE.md](PIPELINE.md), rule 4).
