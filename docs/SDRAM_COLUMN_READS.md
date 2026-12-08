# tl_sdram: column reads (COL_RD)

Status: implemented (2026-12-05) and used by tangCade's Arkanoid core, which
runs on the board (December 2026). Reviewed by Codex before Arkanoid depended
on it.

**First user:** tangCade's Arkanoid core. Its graphics ROMs (96 KB) live in
SDRAM, and it reads one 32-bit word per 8 game pixels from any column
(tangCade `arkanoid/docs/VIDEO_FETCH.md`, section 4). Today's reads all
start at column 0 of a row: a burst of RD_WORDS, or of rd_len with
VAR_LEN. The single-access mode (SINGLE = 1) can read any word, but it
replaces the burst ports the frame buffer needs.

## The interface

- **Parameter:** `COL_RD` (default 0). `COL_RD = 1` requires `VAR_LEN = 1`;
  simulation stops otherwise (`$fatal`).
- **Port:** `rd_col0 [7:0]`, taken with `rd_req` at the clock the read is
  accepted, as `rd_row` and `rd_len` are. Held until `rd_ack`, as they are.
- **What a read does:** it reads `rd_len` words of row `rd_row`, columns
  `rd_col0` up to `rd_col0 + rd_len - 1`. The caller's contract:
  - **1 ≤ `rd_len` ≤ 256** (the port is 9 bits wide, so larger values are
    possible and invalid);
  - **`rd_col0 + rd_len ≤ 256`:** a read never crosses its row. Crossing is
    not implemented.

  In simulation, a read accepted against this contract **stops the
  simulation** (`$fatal`, `tl_sdram: COLUMN READ OUT OF ROW`). The sum is
  taken in 10 bits, so it cannot wrap (column 255 + length 511 is 766, not
  254). In hardware there is no check: the column counter would wrap
  within the row, so the caller must not ask for it.
- **What comes back:** `rd_valid` / `rd_col` / `rd_data` per word, in
  column order, then `rd_done` with the last word. **`rd_col` is the
  absolute SDRAM column** (`rd_col0`, `rd_col0 + 1`, ...), not an offset
  within the request.
- **`COL_RD = 0`:** `rd_col0` is ignored (it may be left unconnected), and
  the controller is cycle for cycle what it was (tested, below).

## Timing (57.6 MHz; k = the edge ACTIVATE goes out)

Unchanged from today's reads:
- ACTIVATE at k, READs at k + 2 up to k + 1 + N, the controller idle again
  at k + 6 + N;
- word i on `rd_valid` at k + 6 + i, so every word is out before the next
  transaction starts;
- one word costs 7 clocks, and a 128-word burst 134.

Writes take 8 clocks and a refresh 5, as before. The priority inside the
controller is unchanged too: a refresh that is due, then a write, then a
read.

## Rules for a user that shares the port (an arbiter)

These are the controller's existing behaviour, stated here because an
arbiter in front of it (Arkanoid's: the frame reader, graphics, the frame
writer) must respect them:
- **Read ownership:** a read is accepted at the edge where `rd_ack` is
  high. Its words keep coming until `rd_done`, and the next read cannot
  be accepted before then. The arbiter tags the read as it is
  acknowledged, and keeps that owner through `rd_done`, routing every
  `rd_valid` word to it.
- **Write stability:** the controller takes a write in two stages:
  - at the edge it accepts the request: ACTIVATE, from `wr_addr`'s row and
    bank;
  - two clocks later: the WRITE command, from `wr_addr`'s column,
    `wr_data` and `wr_be`. `wr_ack` comes on that clock.

  So `wr_addr`, `wr_data` and `wr_be` must stay unchanged from the moment
  `wr_req` is presented until `wr_ack`. The arbiter cannot know at which
  edge the controller accepted it (that edge gives no signal), so once it
  presents a write, it must not replace it. It may lower `wr_req` (as
  `arc_video` does when a read is pending). If the controller has
  already accepted the write, the write still completes, from the held
  values; if not, it waits.
- **Reads likewise:** `rd_row`, `rd_len` and `rd_col0` are held from
  `rd_req` until `rd_ack`.

## Tests (`fabric/sdram/sim/run.sh`, all PASS)

- **The existing benches, unchanged:**
  - burst mode, both capture settings;
  - single-access mode, both settings.
- **Column reads** (`tb_colrd.v`, COL_RD = 1, both capture settings):
  - directed reads:
    - column 255 for 1 word;
    - column 0 for 256 words;
    - column k for 256 - k words (k = 1, 38, 75, ...);
    - every column of a row, 1 word each;
  - then 3,000 random steps: masked writes and reads of random start and
    length within the row.
  - Each read is checked: exactly `rd_len` words, `rd_col` absolute and in
    order from `rd_col0`, the data against a shadow copy, `rd_done` on the
    last word, and the model's command-timing checks.
  - Result: 1,716 reads, 93,423 words, 0 errors.
- **Invalid requests stop the simulation.** Each one must give the message
  **and** a nonzero exit:
  - column 250 for 10 words (crossing the row);
  - length 0;
  - length 257;
  - column 255 for length 511 (a 9-bit sum would wrap to 254 and pass).

  `COL_RD = 1` without `VAR_LEN` must stop it too. All do (exit 1); legal
  reads must not give the message.
- **COL_RD = 0 changes nothing.** Every bench that builds against both
  controllers is run against a **pinned baseline** and the controller as
  changed, and the two are compared clock for clock. The baseline is
  `tl_sdram.v` at commit 6314710 (631471068e8a, "image slots in the menu
  core's SDRAM"), the last version before COL_RD, named by hash in
  `run.sh`, so a later commit can't turn it into a comparison with itself. The comparison covers
  the SDRAM command, address, bank, DQM, driven data, and the acks, read
  words and columns the user sees. They are identical:

  | bench | capture | clocks |
  |---|---|---|
  | `tb_sdram.v` (burst mode) | RD_NEG 1 / 0 | 98,052 / 96,706 |
  | `tb_single.v` (single-access mode) | RD_NEG 1 / 0 | 504,540 / 504,540 |
  | `tb_colrd.v -DVARLEN_ONLY` (VAR_LEN, reads from column 0, lengths 1-256) | RD_NEG 1 / 0 | 244,476 / 243,359 |

  The comparison is shown to work: a copy with the write's tDAL one clock
  longer differs at clock 11,578.
- `SIM_DEFS=-DFORCE_FAIL zsh run.sh` still exits nonzero.

## Not done here

- Arkanoid's arbiter and its bounds belong to tangCade `arc_video`, with
  its real-controller bench: the reader, then graphics, then the drain,
  with the rules above.
- No build has been made yet: the logic is one 8-bit adder and a multiplexer
  on the read's start, to be confirmed by the first core's fit build.
