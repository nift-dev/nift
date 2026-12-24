# Independent correctness/security review — Nift v4.21 campaign

Repository: `/home/nick/Repositories/nift/v421-work/nift`
Branch: `v4.21-campaign`, baseline `5e64ee87` (v4.20.0)

Existing tests run against the worktree binary: `tests/v421_targeted_scaling.py` (46 checks), `tests/v421_targeted_modes.py` (57 checks), `tests/v421_delta_stress.py --builds 200` (22 checks), `tests/v421_portability.py` (30 checks) — all PASS. The findings below are outside those tests.

## Blocking

None found.

## Major

### 1. Targeted tracked-cache lookup accepts corrupted index-indices and silently reports an existing target as missing

Files/lines:
- `src/ProjectRead.cpp:1798-1801` — record checksum only covers record/template; `index_at()` data is not checksummed by any per-block check.
- `src/ProjectRead.cpp:1816-1818`, `src/ProjectRead.cpp:1819` — `index_checksum` is explicitly ignored.
- `src/ProjectRead.cpp:1832-1842` — `verify_index_absent()` verifies only hash blocks along the binary-search path; it never checks that `wanted` is actually absent from the now-verified hash array.
- `src/ProjectRead.cpp:1855-1864` — no matching record is treated as absent if `verify_index_absent()` succeeds.

The v3 file stores `index_hashes_blob`, `index_block_checksums` (hash blocks only) and a separate `index_indices_blob` (`src/ProjectRead.cpp:841-863`, written at `:919-923`). On the targeted path the full payload checksum is bypassed and `index_indices_blob` has no block checksum. If the `index_indices` entry for a requested target is corrupted to point at another valid record, `read_record()` succeeds for that record (its checksum is valid), `info.name != requested`, `found` stays false, and `verify_index_absent()` only verifies the intact hash block and returns true. The target is silently treated as absent; the CLI prints `not tracking` and fails.

Reproduction (confirmed against the worktree binary):
1. Create a 12-page threshold-8 modified project; run `nift build --all`.
2. Parse `.nift/public/tracked-cache.bin`, locate the sorted position for `p/1`, and overwrite its 4-byte entry in the final `index_indices` array with `0` (pointing at `p/0`).
3. Run `nift build p/1` -> exit 1, stdout `not tracking: p/1`, even though `p/1` exists in tracked.json and a full open would load it.

Expected: corruption should be detected (return false/fall back to the full loader), not silently convert a present target into a missing one. A minimal consistency check is to require that a verified hash block containing `wanted` actually yields a matching record, or to checksum/verify `index_indices` together with the hash blocks.

### 2. Delta append trusts an unvalidated committed prefix; a corrupt middle entry makes every later targeted update invisible and eventually fails compaction

Files/lines:
- `src/ProjectInfo.cpp:543-560` — append only validates the 56-byte header (`valid_size <= file_size`), not the records inside `[56, valid_size)`.
- `src/ProjectInfo.cpp:564-600` — appends new entries after an existing committed prefix and rewrites only the header.
- `src/ProjectInfo.cpp:470-489` — readers stop at the first bad record checksum (`break`), silently dropping all following entries.
- `src/ProjectInfo.cpp:601-606` — at compaction, `clean=false` removes the whole delta and returns false.

Reproduction (confirmed):
1. `build --all`, then targeted builds `p/1` and `p/2` (delta has two entries).
2. Flip a byte inside the first entry payload (`delta[70] ^= 0x33`).
3. Change `content/p/3.html`, run `nift build p/3` -> exit 0 and correct output.
4. Run `nift status` -> `p/3` is reported as “dependency changed: content/p/3.html”, even though the targeted build just succeeded and appended its record. The new record sits after the corrupt prefix and is ignored on every read.

This violates the intended “next append heals it” behaviour: existing committed entries are never verified/truncated to the last valid entry before append. At 1 MiB, compaction detects `clean=false`, deletes the delta, and returns false (targeted build fails and leaves `.unfinished`). Additionally, a failure while rewriting the header (`src/ProjectInfo.cpp:600`) removes the entire previously valid delta rather than preserving/truncating to the old committed prefix. A corrupt header with valid current-base entries (`src/ProjectInfo.cpp:621-627`) also drops all existing entries because the salvage read rejects the file before parsing any payload.

### 3. Valid cached entries with an omitted/empty template path are always rejected by the targeted loader, forcing a full fallback and disabling delta/fast path

Files/lines:
- `src/ProjectRead.cpp:1801` — `!simple_relative_string(templ)` is required unconditionally.
- `src/ProjectRead.cpp:82-94` — `simple_relative_string("")` returns false.
- `src/ProjectRead.cpp:777-784` — the v3 writer accepts and stores empty `template_path` (and empty templates are valid content-only tracked entries; see `src/ParserTemplate.cpp:3385` and `src/ProjectRead.cpp:1282-1325`).

Reproduction (confirmed): create a threshold-8 modified project whose tracked entries omit `template` (valid content-only pages), run `build --all`, then `build p/1`. Output is correct, but `load_tracked_targets()` returns false on the empty template, `open()` falls back to the full loader (`partial_tracked_` false), and `.nift/public/page-cache-delta.bin` is never created; the page-cache is updated in place instead. Projects using content-only pages or template paths requiring lexical normalisation never use the targeted fast path.

### 4. Targeted source validation is stat-only; stale tracked metadata can be accepted on coarse-timestamp filesystems or same-tick edits

Files/lines:
- `src/ProjectRead.cpp:591-614` — `SourceStamp` is (size, mtime sec/nsec, ctime sec/nsec).
- `src/ProjectRead.cpp:1693-1729` — targeted load trusts the stamp stored in the v3 header and does not validate `stored_source_hash` (`:1723` `(void)stored_source_hash`).

The full loader hashes `tracked.json` and checks `stored_source_hash`; the targeted path relies only on stat metadata. On filesystems with coarse timestamp granularity (or an edit within the same timestamp tick that restores mtime), a same-size edit to `tracked.json` that changes a title/template can leave size/mtime/ctime equal to the stamp. `nift build <target>` then renders with the stale cached title/template while a full open (e.g. `status`) sees the new source. The existing test only exercises a same-size edit restoring mtime on a nanosecond-resolution filesystem, where ctime differs. This is a correctness/staleness risk; at minimum it should be documented alongside the fast-path contract or bounded by checking a cheap source digest for small tracked.json files.

## Minor

### 5. Partial modified mode never loads the page-cache/delta, yet marks authoritative metadata enabled

Files/lines:
- `src/ProjectInfo.cpp:1526-1529` — partial open sets `authoritative_metadata_ = modified_mode` without `ensure_info_pack_loaded()`.
- `src/ProjectInfo.cpp:4590` — `build_many` skips `ensure_info_pack_loaded()` while `partial_tracked_` is true.
- `src/ProjectInfo.cpp:2907-2913` — `authoritative_page_reasons()` then returns `"consolidated page build metadata is missing or corrupt"` because `compact_cache_` is null.

For a targeted build with page dependencies (`depends`), prerequisite validation calls `build_reasons()` and gets a false “metadata is missing or corrupt” reason, causing prerequisites (and their validation jobs) to be rebuilt even when their base metadata is valid. Output remains correct, but the diagnostic is misleading and targeted builds with dependencies lose incrementality. Either load/read the base header+delta for reasons or do not claim authoritative mode while `compact_cache_` is intentionally absent.

### 6. Targeted modified open and delta base identity validate only the page-cache header, not its payload hash

Files/lines:
- `src/ProjectInfo.cpp:398-425` — `pack_delta_base_identity()` validates only the 176-byte header hash and copies `total_size`/`payload_hash`; it never verifies the base payload against `payload_hash`.
- `src/ProjectInfo.cpp:737-782` — `packed_metadata_header_for_targets()` likewise only checks header fields/hash/bounds.

A `page-cache.bin` whose payload is corrupted (payload hash mismatch) but header is intact is accepted by `open_targeted()` in modified mode and by `append_pack_delta_entries()`, so a targeted build succeeds and appends a delta against an invalid base instead of falling back/repairing. The full loader later detects the mismatch and marks metadata missing/corrupt. Correctness is eventually preserved, but the targeted path should either verify the base payload cheaply or refuse to treat an unverified header as an authoritative base.

### 7. Windows test-target/portability issues

- `Makefile:2521` and `Makefile:3189-3193` add `test-v421-targeted-metadata` to the unconditional `test` target, while `load_tracked_targets()` and delta support are compiled off on `_WIN32` (`src/ProjectRead.cpp:1870-1875`; `pack_delta_base_identity()` returns false at `src/ProjectInfo.cpp:426-429`). The new scripts assert POSIX-only artifacts, e.g. `tests/v421_targeted_scaling.py:77-85` (“delta written”, page-cache untouched) and `tests/v421_delta_stress.py:87-90` (“delta exists”). Consequently a Windows `make test` will fail these tests because the targeted feature always falls back to the full path.
- `scripts/release_certify.py:12-26` still lists `test-v419-consolidated-metadata` but does not include the new `test-v421-targeted-metadata`; release certification will not run the v4.21 campaign suite.

### 8. Cache/delta writer portability and temp-file races

Files/lines:
- `src/ProjectRead.cpp:867-870`, `:906`, `:925`, `:934`, `:963` — fixed temp name `.tracked-cache.tmp`, narrow `.string()` path, `long` fseek/ftell, raw `fs::rename` instead of `filesystem::replace_file_atomic()`.
- `src/ProjectInfo.cpp:497-500`, `:530` — same fixed `.page-cache-delta.tmp` + raw `fs::rename`.

Two concurrent `open()` calls doing the v2→v3 cache rewrite (open happens before ownership acquisition) can race on the shared temp file; final readers validate checksums and fall back, so this is a cache-race rather than user-data loss, but it can produce a corrupt cache and persistent full opens. On Windows the raw rename-over-existing path and `.string()` conversion bypass the existing Windows-safe `replace_file_atomic()` handling, and 32-bit `long` file offsets truncate for caches >2 GiB. Stale `.tmp` files are also never reclaimed by the recovery sweep.

### 9. Lazy materialization is not synchronized against concurrent host lookups; pointer stability itself is sound

Files/lines:
- `src/ProjectInfo.cpp:1567-1582` — `ensure_full_tracked_loaded()` moves `tracked`, calls `load_tracking()`, and rebuilds `tracked_index_` while holding only `materialize_mutex_`.
- `src/ProjectInfo.cpp:1796-1834`, `:1826-1855` — `find()` / `lookup_tracked_no_materialize()` read `partial_tracked_`, `tracked_index_`, and `tracked` outside that mutex (and `partial_tracked_` is a plain bool, `src/ProjectInfo.h:373`).
- `src/ProjectInfo.cpp:1572` — retired storage keeps old `TrackedInfo` addresses alive, so pointers in jobs/lazy cache are not dangled; `std::unordered_map` node pointers in `lazy_lookup_cache_` are also stable.

The retired-storage design addresses the in-flight pointer problem, but if a targeted template/build script worker thread calls `RenderHost` lookups while another thread triggers `ensure_full_tracked_loaded()`, the unlocked reads of `partial_tracked_`, `tracked`, and `tracked_index_` race with the materialization. In the common single-threaded targeted build this is dormant; it should be made atomic/locked (e.g. atomic flag plus locked index reads) if script workers can reach the host.

### 10. Nit: lazy lookup caches and invalid-name fallback

`src/ProjectInfo.cpp:1839-1849` caches `nullopt` forever for a name, and invalid/non-simple lookup names (`load_tracked_targets` returns false) force full materialization (`:1851-1853`). This means a template probing an arbitrary/empty name can accidentally trigger a full model load, and the cache is not cleared if `open()`/tracking state is reused on the same `ProjectInfo`.

## Areas checked with no findings

- v3 tracked-cache bounds/overflow checks in both full and targeted loaders (header/offset arithmetic, template offsets, record offsets, index size consistency, `count`/`template_count` caps): no OOB/overflow found beyond the checksum-coverage issue above.
- Record/template checksum construction and matching in v3 writer/full reader/targeted reader: consistent.
- mmap lifetime in `load_tracked_targets()`: RAII `munmap`, entries copy all strings out of the mapping before return; no mapping pointer escapes.
- Targeted hook discovery (`discover_target_hooks`) versus full loader: canonical/legacy names, stem/parent path construction for `/` and trailing-slash names, both-sidecar error, and explicit-hook precedence (safe because cacheable entries cannot carry configured hooks) matched; no discrepancy found.
- Targeted open fallback selection for strict config/CLI, watched directories, pagination/non-cacheable projects, corrupt/missing tracked cache, corrupt failed-page state, hash/hybrid modes and modified↔hash/hybrid mode switches: fallback logic behaved conservatively and existing tests cover these.
- Missing and mixed existing/missing targets: valid missing names are indexed as absent without full materialization and without touching delta; mixed existing+missing build built the existing target, reported the missing one, and returned failure (reproduced).
- CLI early targeted option parsing: `--all`, `--auto`, `--repair`, `--strict`, `-p`, `--no-process`, `--no-warn=…`, `--platform` normalization, unknown options, and duplicate detection all route consistently with the later parser; no behavioural divergence found (aside from wasted early open on later-rejected options, as existed before).
- Stale temporary-file scan suppression: targeted writes skip sweeps only when `!partial_tracked_`; stale-marker recovery still routes to full `build_all_owned(force, repair)` (which materializes full tracking before repair), so interrupted builds remain covered by the full repair epoch. No correctness gap found.
- Page-cache delta torn-tail handling, bounded compaction newest-per-name, base-identity invalidation on rewrite/downgrade/re-upgrade, and full merge folding/removal: checked; no additional issue beyond the prefix validation/append and header-only base validation findings above.
- Windows/macOS/FreeBSD compile guards for POSIX-only APIs (`open/pread/mmap/O_CLOEXEC`, Apple `st_mtimespec`, BSD/Linux `st_mtim`): no compile-blocking issue found; the portability caveats are runtime/test issues listed above.
- FileSystem `recover_stale_temporaries` default arguments and call sites: defaults preserve existing callers; `save_failed_pages` still sweeps with default true.
