# BCSV 1.6.1 — CLI Tools for Search, Edit, Diff, Patch and Merge

**Status:** discussion consolidated — 2027-01-01
**Target release:** 1.6.1 (minor; tool and API additions, **no wire-format change**)
**Companion documents:**

| Document | Content |
|---|---|
| [BCSV_V1.6.1_CLI_TOOLS_ARCHITECTURE.md](BCSV_V1.6.1_CLI_TOOLS_ARCHITECTURE.md) | Layers, shared components, synergy map, data flows, extension points |
| [BCSV_V1.6.1_CLI_TOOLS-TODO.md](BCSV_V1.6.1_CLI_TOOLS-TODO.md) | Platform strategy, work packages, synergy-driven order, gates |
| [BCSV_V1.6.1_CLI_TOOLS_REQUIREMENTS_AND_DOCUMENTATION.md](BCSV_V1.6.1_CLI_TOOLS_REQUIREMENTS_AND_DOCUMENTATION.md) | Per-tool feature specification, options, examples, OS behaviour |

---

## 1. Why these tools

BCSV 1.6 stores typed metadata in the file (header and footer sections) and rows in
independently decodable packets. The existing 12 tools cover conversion, inspection and
filtering (`csv2bcsv`, `bcsv2csv`, `bcsvConvert`, `bcsvHeader`, `bcsvHead`, `bcsvTail`,
`bcsvSampler`, `bcsvGenerator`, `bcsvValidate`, `bcsvRepair`, `bcsvCompare`, `bcsvCast`).
What is missing is the **text-tool workflow** that CSV users take for granted — and that
agents and scripts need:

- find files/rows by metadata or payload (`bcsvGrep`),
- change metadata or cells in bulk (`bcsvSed`),
- extract a change as a patch (`bcsvCompare --diff` → `.bcsvpatch`),
- replay patches and merge branches (`bcsvPatch`, `bcsvMerge`),
- compose with `grep`, `jq`, `xargs`, `git`.

Typical agentic scenarios driving the design:

1. **Corpus triage** — "find every recording whose `bcsv.provenance.converter` is
   `mcap2bcsv` and operator is me, then tag `triaged=1`". Thousands of files; no row is
   ever needed.
2. **Payload investigation** — "in recordings from that converter, find rows where
   `status == "FAULT"` and voltage > 12" — metadata is the gate, rows are decoded only
   for candidates.
3. **Review and reproduce** — "what exactly changed in this 4 GB recording between two
   runs?" — a patch file, not two binaries; and git history that is reviewable.
4. **Branch workflows** — two people (or two agents) edit metadata or rows of the same
   baseline; `bcsvMerge` combines them and reports conflicts precisely.

---

## 2. The facts the design builds on

### 2.1 Where metadata lives and what it costs to read

| Fact | Source |
|---|---|
| Metadata lives in the **header** (after schema, covered by the header `xxh32`) and/or in the **footer** (`"BID2"` + METADATA section + packet index + trailer; the section has its own `xxh64`). A key is in one section only. | `docs/FORMAT.md` §3–5, §8; ADR-0010, ADR-0015 |
| Metadata search needs **no packet decode, no codec setup, no packet index read**. | `FileHeader::readHeader`, `FileFooter::read` |
| `Reader::open()` today also does 3–4 `std::filesystem` stat calls, verifies the complete footer (including the index) and initialises the codec dispatch — avoidable when only metadata is wanted. | `include/bcsv/reader.hpp` |
| Measured `open()` (1.6, Linux, x86_64): 8.1 / 9.8 / 24.5 / 178 / 2 020 / 15 927 µs for 1 / 10 / 100 / 1 000 / 10 000 / 65 535 columns. | `benchmark/BENCHMARK_REPORT_1.6.0.md` §2 |
| A purpose-built probe (open, 4 short reads, close) should cost **~5–20 µs per file** at common column counts. | estimate, to be measured in WP0 |

### 2.2 Throughput tiers

| Tier | Work unit | Expected rate (1 core) | Relative |
|---|---|---|---|
| **Probe** | header + footer metadata only | 1 000–10 000 files/s warm; 50 000+/s theoretical; NTFS/Defender much lower | 1× |
| **Packet skip** | compare raw stored packet bytes (metadata-only edits, identical codecs) | ≈ copy speed, **1.3 GB/s**, ~29 MiB peak | ~1 000× slower than probe per byte, but 30–60× faster than decode |
| **Range probe** | `ReaderDirectAccess` on 64 KB packets: 0.13 ms random row; 17 ms on 8 MB packets | use small packets for indexed reads | |
| **Row decode** | sequential `readNext()` / sampler VM | ≈ **0.3–0.5 GB/s compressed per core** (1.2 M rows × 271 cols ≈ 0.9 s; ~34 MiB RSS) | slowest, unavoidable until E6/Packet002 |

### 2.3 Consequences

- **Search is two-tier by default**: the metadata *gate* (`--where-meta`) decides which
  files get opened for rows at all. A pure metadata search over 10 000 files is ~0.2–1 s
  single-threaded with a probe API — process-per-file (`bcsvHeader -m` in a loop) is
  100–1 000× slower because of process start.
- **Early exit matters**: `-l`, `-q`, `-m N` make payload search sublinear when the hit is
  near the start.
- **Packet-parallel workers** are possible because packets are independently decodable —
  except when the predicate uses `X[-1]` / `X[1]` (window expressions).
- **No packet pruning by time ranges** until E2 (per-packet min/max statistics) exists.
  `--rows a:b` is the only skip today; with 64 KB packets each skipped packet is a
  ~0.1 ms probe.
- **All columns decode** for a row predicate (E6 deferred; real column pruning needs
  Packet002). Budget by file bytes, not by selected columns.
- A **materialised catalog** (one BCSV file, one row per `(path, section, key)`) answers
  repeated corpus-wide metadata queries in one scan and is itself readable with `pybcsv` —
  offered as optional `bcsvCatalog`, not required for `bcsvGrep --meta`.

---

## 3. The tool family

| Tool | Role | Status |
|---|---|---|
| **`bcsvGrep`** | Search metadata (`--meta`) and/or rows (`-c` expression, `-e` substring). `-l -c -n -q -m --jsonl`, recursive, parallel. | new |
| **`bcsvSed`** | Set/remove metadata keys (header or footer) and edit rows (conditional assignment, delete) via the sampler expression language. `--in-place`, `--dry-run`. | new |
| **`bcsvCompare --diff`** | Existing comparison tool gains semantic diff output (`--format unified\|json\|patch`), bounded-memory alignment, packet-skip fast path. | extend |
| **`bcsvPatch`** | Describe/verify/apply `.bcsvpatch` files; metadata-only patches apply without touching rows. | new |
| **`bcsvMerge`** | Three-way row + metadata + schema merge; `--git` merge driver; conflict report. | new |
| **`bcsvCatalog`** | Optional: build/update a BCSV metadata index of a directory tree. | new, optional |

Existing tools that gain nothing new but stay the entry points: `bcsvHeader -m`
(review metadata), `bcsvConvert` (metadata edits on an existing file), `bcsvValidate
--compare`.

### 3.1 Design principles

1. **One expression language** — the sampler VM (`X[0]["col"] > 12 && ...`) is the
   predicate/assignment language for `bcsvGrep` and `bcsvSed`. No second grammar, no
   regex engine for rows; string functions (`contains`, `starts_with`, `ends_with`,
   `glob`) are added to the VM, substring search uses Boyer–Moore–Horspool, not
   `std::regex`.
2. **One traversal core** — a single `RowScanner` (sequential, `--rows`, parallel over
   files, parallel over packets when no window expression) serves grep, sed, diff and
   merge.
3. **One metadata model** — `bcsv::Metadata`, `Metadata::encode/decode`, `selectColumns`
   and `copyMetadata()` serve every tool. Reserved `bcsv.` keys of newer releases are
   carried by whole-object copy, never re-typed key by key.
4. **One safe-write path** — every tool that writes a file goes through `writeViaTemp()`
   (temp sibling + rename) or `convertFile()`; metadata-only edits use the cheapest tier
   that is still crash-safe (see architecture §5).
5. **Text at the boundaries, binary in the middle** — stdout is text (`text`, `jsonl`,
   `csv`) or `-` (stdout, where a tool produces one BCSV stream); stdin lists/pipes carry
   text; binary BCSV↔BCSV pipes wait for the E7 stream I/O API.
6. **Errors and exit codes mirror the Unix convention** (grep 0 match / 1 no match / 2
   error; the other tools 0 success, 1 runtime or refusal — compare "different", patch
   "refused", merge "conflicts" — and 2 argument or I/O error) and reuse the library's
   error texts.
7. **Determinism** — file order sorted, JSON keys sorted, patch bytes reproducible
   (patch blobs written with `creation_time = 0`).

---

## 4. Architecture in one page

```mermaid
flowchart TB
  subgraph L2["L2 · tools (thin: CLI parsing + orchestration)"]
    G[bcsvGrep] --- S[bcsvSed] --- C[bcsvCompare --diff] --- P[bcsvPatch] --- M[bcsvMerge]
    CAT[bcsvCatalog] --- G
  end
  subgraph L1["L1 · shared CLI kit src/tools/bcsv_cli/"]
    FL[FileList] --- MF[MetaFilter] --- SC[RowScanner] --- OUT[Output text/jsonl/csv] --- RK[RowSink + writeViaTemp]
  end
  subgraph L0["L0 · library include/bcsv/"]
    PR[probeMetadata] --- FP[row fingerprint / packet bytes] --- VM[sampler: string fns, params, assignment]
    E7[E7 stream I/O] --- PT[patch container + apply] --- DF[diff/merge engine]
  end
  L2 --> L1 --> L0
```

- **L0** is public API (`include/bcsv/`), so Python/C#/Unity get probe, fingerprint,
  patch and diff without the CLI. Roughly: probe ~150 lines, VM additions ~300,
  fingerprint ~150, stream I/O ~400, diff/merge ~600, patch ~400.
- **L1** is header-only and tools-only (`src/tools/bcsv_cli/`), like `cli_common.h`
  today. It is where new tools get identical option semantics and output contracts.
- **L2** each stay ~150–300 lines.

Full detail, component interfaces and the synergy matrix are in
[BCSV_V1.6.1_CLI_TOOLS_ARCHITECTURE.md](BCSV_V1.6.1_CLI_TOOLS_ARCHITECTURE.md).

---

## 5. Unix scripting and piping

The tools are designed to be glued with existing text tools:

```bash
# list-then-edit idiom (safe under spaces: --null + xargs -0)
bcsvGrep --meta --key operator --value me -l --null -r recordings/ \
  | xargs -0 bcsvSed --metadata triaged=1 --in-place

# gate + payload search + readable output
bcsvGrep --where-meta bcsv.provenance.converter=mcap2bcsv \
         --conditional 'X[0]["status"] == "FAULT" && X[0]["voltage"] > 12' --jsonl -r . \
  | jq -r 'select(.match.voltage > 14) | .file'

# corpus summary in one pass, no row decode (jq groups by value, uniq -c counts)
bcsvGrep --meta --key 'bcsv.col.*.unit' --jsonl -r . | jq -r '.value' | sort | uniq -c

# substitute into a report
bcsvHeader -m data.bcsv | grep '^  operator'
```

Contracts that make this work:

- **Stdout is data, stderr is diagnostics** (`--stats`, progress, errors). `-q/--quiet`
  prints nothing and signals through the exit code (grep semantics); `-l` prints only
  names.
- **grep flags keep grep meanings**: in `bcsvGrep` `-c` is `--count`, `-e` is the
  literal pattern, `-m` is `--max-count`; the row condition is the long-only
  `--conditional EXPR` (the sampler spelling, without a short flag). In `bcsvSed`
  `-c/--conditional`, `-e/--edit`, `-d/--delete` follow the sampler and sed idioms;
  `-i` is `--in-place` as in sed.
- **`--null`** terminates file names with NUL for `xargs -0` (as `grep -Z`).
- **`--files-from -`** reads one path per line from stdin (NUL mode with `--null`).
- **`--jsonl`** emits one JSON object per hit/key/file; the schema is versioned by a
  `"tool"`/`"schema"` field and is compact (agent-friendly). `--format csv` exists for
  spreadsheets and `awk`.
- **Exit codes** are the Unix conventions above; `--check` style uses none.
- **No tty detection tricks** beyond `--color=auto|always|never` (default `auto`), and
  `NO_COLOR` is honoured.
- **Binary pipes** (`bcsvGrep ... | bcsvSed ...` as BCSV bytes) require the E7 stream
  reader/writer. They are specified but **not in 1.6.1 scope** unless WP8 is pulled in;
  until then, compose via files or text (`--format csv` in, `csv2bcsv` out is *not* a
  recommended path for large files — the skill forbids CSV round-trips; use files or
  `--jsonl` for small result sets).
- **Windows**: PowerShell 5.1 decodes native stdout as text and corrupts binary pipes
  (and PowerShell 7 passes arguments differently). On Windows use `--format jsonl`/
  `csv`, or run under Git Bash / `cmd /c`, and use `-o` files rather than `-`.

---

## 6. Git enablement

```gitattributes
*.bcsv       diff=bcsv merge=bcsv
*.bcsvpatch  binary
```

```bash
# Linux / macOS / Git Bash (Git for Windows)
git config diff.bcsv.command  "bcsvCompare --git"
git config merge.bcsv.name    "BCSV row and metadata merge"
git config merge.bcsv.driver  "bcsvMerge --git %O %A %B %L %P"
```

- The **diff driver** prints metadata changes and row hunks in text (like `git diff`),
  so `git diff`, `git log -p` and review UIs show changes semantically.
- The **merge driver** follows git's contract: `%O %A %B %L %P`; result in `%A` (or
  conflict markers left for git on non-zero exit). Metadata merges key-wise; rows merge
  as sequences; conflicts report row ranges and keys.
- **Deterministic patches** (`.bcsvpatch`, magic `BCVP`) can be committed, reviewed via
  `bcsvPatch --describe`, and regenerated byte-for-byte.
- Keep `.bcsv` files themselves as binary in git when they are large recordings; the
  diff/merge drivers make small tabular BCSV files reviewable and mergeable like CSV.

---

## 7. Platform strategy — summary

**Start development and performance gating on Linux, keep Windows and macOS green from
the first commit.**

| Order | Platform | Why |
|---|---|---|
| 1 | **Linux x86_64** (WSL2/container when working on Windows) | The benchmark baseline (`BENCHMARK_REPORT_1.6.0.md`) was measured on Linux; GNU text tools are the reference pipeline (`xargs -0`, `jq`, `git` drivers); no Defender/NTFS latency noise in metadata-scan benchmarks; symlinks and case-sensitive names behave predictably. |
| 2 | **Windows** (CI `windows-latest`, plus a local pass) | The primary developer laptop is Windows; binary stdin/stdout, `_setmode`, argv UTF-8 (`ensure_utf8`), rename-over-open-file, `cmd`/PowerShell pipelines need explicit handling and tests before release. |
| 3 | **macOS** (CI `macos-latest`) | POSIX like Linux (closest to zero porting work); only BSD-tool differences in docs examples and Apple Clang warnings; covered by existing CI matrix. |

Rationale and consequences are detailed in
[BCSV_V1.6.1_CLI_TOOLS-TODO.md](BCSV_V1.6.1_CLI_TOOLS-TODO.md) §1.

---

## 8. Constraints and non-goals for 1.6.1

- **No wire-format change.** No new section id, no row format change, no Packet002.
  Patch files are a separate container (`BCVP`), not a BCSV file feature.
- **No JSON parser in C++.** Patch manifests are binary (`Metadata::encode` + fixed
  records), consistent with ADR-0015. JSON is only *emitted* (with the existing
  `json_escape.h`).
- **No regex engine for row matching.** `-e` is literal substring (plus the VM's string
  functions). Users who need regex pipe `--jsonl` into `jq`/`grep`.
- **No general column pruning** (E6) and **no per-packet statistics** (E2) in 1.6.1.
  A narrow Delta002 decode mask (WP10, ADR-0018) skips decoding unselected
  columns for pybcsv's existing `columns=` path; it does not reduce I/O and adds
  no C/C#/Unity surface. The design keeps hooks for the full E6 (architecture §9).
- **No in-place rewrite of row data** — row edits always go through temp+rename or
  `convertFile`. Footer metadata edits are the only small in-place writes, with a
  documented crash window and `bcsvRepair` recovery.
- **No new abstraction without 2 call sites** (LEAN_CHECKLIST): every L0/L1 component is
  named with its ≥2 consumers in the architecture's synergy matrix.

---

## 9. Decisions taken in this discussion

| # | Decision | Rationale |
|---|---|---|
| D1 | Probe API (`probeMetadata`) is the first deliverable | Metadata search is 3–5 orders of magnitude cheaper than payload search; everything else gates on it |
| D2 | Reuse the sampler VM as the expression language | One grammar already compiled, tested, documented (`bcsvSampler`) |
| D3 | Metadata gate (`--where-meta`) in every row-scanning tool | Two-tier search is the dominant agentic pattern |
| D4 | Patch container is binary (`BCVP`), manifest via `Metadata::encode` | No JSON parser; determinism; reuses existing code |
| D5 | Diff skips identical packets by raw bytes (same codecs) | 1.3 GB/s on near-identical files; fall back to row hashes |
| D6 | Row fingerprint is codec-independent (`xxh64` over canonical typed cells) | Packet bytes are not a content contract across codec/level changes |
| D7 | `bcsvSed`/`bcsvPatch` metadata edits pick the cheapest safe tier automatically and report it | O(footer) vs full rewrite is a 1 000× difference on GB files |
| D8 | Linux first for development and perf gates; Windows/macOS gated in CI from WP0 | Baseline exists on Linux; developer is on Windows; macOS is POSIX |
| D9 | Exit codes mirror grep/sed/diff/patch/merge | Drop-in inside shell scripts and agents |
| D10 | E7 stream I/O is optional for 1.6.1 (WP8) | Tools are useful with files and text pipes; binary pipes are a bonus |
| D11 | `AsyncWriter` ships in 1.6.1 in C++ and pybcsv, behind `BCSV_ENABLE_ASYNC_WRITER` (ADR-0017) | Approves the study prototype part B; `flushAsync()` and the batch race fix already shipped |
| D12 | Column-projected Delta002 decode ships in 1.6.1 as a narrow slice for pybcsv `columns=` (ADR-0018) | Measured decode win, no format change and no I/O change |
| D13 | The `2.0.0-dev` lane (branch `1.7.0-dev`) is retargeted to 1.7.0 after 1.6.1 | 1.6.1 stays a no-wire-change minor; the C API removal waits for the next feature lane |

## 10. Open questions

1. `bcsvSed --in-place` default for **footer** metadata: in-place truncate+append
   (two syscalls, recoverable via `bcsvRepair`, default) or always temp+rename
   (`--safe`)? Proposal: tier chosen automatically, `--safe` forces atomic path.
2. Patch file extension: `.bcsvpatch` (proposal) vs `.bpatch`.
3. `bcsvCatalog` in 1.6.1 or strictly after the five core tools? Proposal: after.
4. Should `bcsvGrep` support `--files-without-match` (`-L`)? Proposal: yes, trivial on
   the same scanner.
5. C API exposure of probe/fingerprint/patch: in 1.6.1 for probe only, the rest after
   they are stable in C++.
