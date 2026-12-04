# tests/wire — the append-only witness

`witness.json` is the wire witness: a snapshot of every fact the IFE
specification documents that actually reaches the wire — block recovery tag
values, primitive inheritance, every field's (name, type, width, offset) per
version group, array entry sizes per version group, enum members and
statically defined values — derived from `spec/*.json` through
`generator.model.layout.derive_layout`, the same derivation the emitters and
the reader use. `python3 generate_IFE.py --validate` recomputes it and fails if
anything a shipped revision recorded has changed or disappeared; additions
pass silently, because that is what append-only means.

This is **append-only evidence, not a snapshot to refresh casually.** A
shipped field that moves, widens, or retypes is invisible to every
within-document check in `generator/validate.py`; this file exists to make
that diff visible at `--validate` time. Refresh it deliberately — and only
after a reviewed wire change — with:

```bash
python3 tools/refresh_witness.py
```

The tool refuses to record a wire break (a shipped fact changed or
disappeared) and prints the diff of what it is recording, so growing the
evidence is a visible act rather than a silent overwrite. When the spec
grows and the baseline has not been refreshed, `--validate` prints a
non-fatal note about the unrecorded facts and `--check` fails until the
refresh lands — the refresh is part of the change that grows the spec.

One caveat: this baseline records today's tree, which already contains the
deliberate 1.0 `ATTRIBUTE_SIZE` correction — KIND added, entry six to seven
bytes, commit `9e591fa5e9e71274cde3de5415fa55df6c82f033` — so the gate starts
from a state whose history includes the first break of the append-only
invariant, and must not be read as proof it has held unbroken.

A second deliberate break, decided 2026-11-25 (D26): `tile_encodings` value 3,
a member of the ratified 1.0 group, was renamed from `TILE_ENCODING_AVIF` to
`TILE_ENCODING_AV1` and given a new meaning (a bare AV1 Low Overhead Bitstream
Format sequence) in place of being deprecated beside a new value. It is a
reviewed wire correction that the code owner sanctioned on 2026-11-25 as an
exception to append-only (D2) and to the review rubric's SpecLedger item,
because no file carrying the AVIF tile encoding exists to break: IFE has no
deployed corpus of slides, and the hosted conformance fixtures carry
`TILE_ENCODING_JPEG` and `TILE_ENCODING_IRIS` tiles only. A future rename of a
shipped fact needs the same: a code-owner decision recorded here. The refresh
tool has no path that records a break, by design, so the one witness key was
renamed by hand in the same change; the value, 3, is unchanged, and
`--validate` passes against it.

A third deliberate break, decided 2026-11-28 (BL-11): `tile_encodings` loses
`TILE_ENCODING_UASTC` (4) and `TILE_ENCODING_XUASTC` (5), the two GPU
block-compressed members of the draft 1.1 group, and both values become
undefined, as 0 is, and stay free for a later encoding: a writer stores
neither, which IFE's conformance layer checks at `store()`, and a reader
refuses a tile table that declares an undefined value in a file of a version
it implements, naming it, which IFE's parser checks (amended 2026-11-29); in a
newer file such a value may be one that version assigns, and is left to the
decoder.
No file stores a GPU block encoding, since neither reaches JPEG's size at
the same quality on tissue. The members are
removed instead of deprecated because no file carries either value for a
`deprecated` mark to keep readable. It is a reviewed wire correction that the
code owner sanctioned as an exception to append-only (D2) and to the review
rubric's SpecLedger item, on the same ground as D26: IFE has no deployed
corpus of slides, and the hosted conformance fixtures carry
`TILE_ENCODING_JPEG` and `TILE_ENCODING_IRIS` tiles only. `--validate` refuses
the removal against the earlier witness ("DELETED
enums.tile_encodings.members.TILE_ENCODING_UASTC"), and the refresh tool
records no break, so the two witness keys were deleted by hand in the same
change. `TILE_TABLE.MIP_LEVELS`, added for those encodings, leaves the draft
1.1 group too (decided 2026-11-29), on the same ground and with the same
sanction: no file outside the hosted conformance fixtures carries it, and
those are regenerated. `--validate` refuses the removal against the earlier
witness, so its witness entry was deleted by hand in the same change, and the
1.1 TILE_TABLE shrinks from 48 to 46 bytes.

A fourth deliberate break, decided 2026-12-03 (R-10.20.28, D36 amended): the
codec cipher is the entries array itself. `CIPHER`'s primitive changes from the
`BLOCK` 1.0 reserved to an `ARRAY`, its 1.1 `ENTRIES_OFFSET` and the 1.1
`CIPHER_ENTRIES` array are removed, and the four cipher payload tags after it
take positions 19 to 22, since tag values are positions. The code owner
sanctioned it as an exception to append-only (D2): 1.0 reserved the block and
allowed it only under the reserved `TILE_ENCODING_IRIS`, the frozen 1.0 corpus
witness carries none, the rest is the unratified 1.1 draft, and an array begins
with the universal header a 1.0 reader checks. A 1.0 file that carries the
reserved header alone now fails validation, since the array header is not
there; `ife_cipher_tests` pins that refusal. `--validate` names the 13 facts against the earlier witness and
the refresh tool records no break, so those witness keys were edited by hand in
the same change; the refresh tool then finds nothing further to record.

A fixed-location block's size grows by an appended version group and is not a
break, decided 2026-11-28 (D33). `FILE_HEADER.from_sof` went from 38 to 46
when the 1.1 group gained `SUMMARY_OFFSET` (D32): every field 1.0 defines
keeps its offset, a 1.0 reader reads the 38 bytes it knows, and a later reader
gates the new field on the file's version. `from_sof` is therefore cumulative,
as an entry's `entry_size` is, and `check_permanence` treats it the same way:
growth passes, and a smaller size, a block that stops being fixed, or one that
starts being fixed is refused. The witness records the new size through
`tools/refresh_witness.py`, with no key edited by hand. The opposite holds for
a block whose payload follows its header (an array, a byte array,
`IMAGE_BYTES`): no field records that header's length, so a later header group
would move every older reader's payload, and `--validate` refuses one.
