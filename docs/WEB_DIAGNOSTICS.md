# Intermittent HTTP slowdown investigation

The diagnostic firmware `4aa0b9c-webtrace` adds observation without changing
socket timeouts, chunk sizes, locks, or page behavior. `GET /api/diagnostics`
returns the longest completed request since boot. `?slot=0` through `?slot=15`
returns the last sixteen completed requests in a circular buffer; order by
`seq`. Diagnostic reads do not replace records. Queries are not retained.

- `total_us`: time inside the guarded request handler.
- `send_us`, `max_send_us`: cumulative and longest socket `send()` calls.
- `bytes`: bytes accepted by socket sends, including HTTP headers; this is
  not proof that the client received or acknowledged them.
- `send_errno`: most recent failed send's errno; zero if none failed.
- `free_start`, `largest_start`, `largest_min`: internal byte-addressable
  heap availability at entry and smallest sampled contiguous block before
  sends. These samples do not capture every transient allocation.
- `start_us`, `uptime_us`: device monotonic timestamps; `rssi` is sampled at
  request entry. `result` is the handler return code.

The single HTTP task cannot answer diagnostics while blocked. Records become
available after it returns. Total time excludes socket acceptance, request
parsing and time queued before the handler. Send time includes any scheduling
delay while the call is active; it alone cannot identify the network or CPU as
the cause. The retained longest request may be a deliberately long operation.

Records live in a bounded PSRAM allocation. Allocation failure disables the
trace and reports an error; normal requests still work. Socket error mapping
matches ESP-IDF 6.0.2's default send implementation. Test the extracted production
block with `python3 tools/web_trace_test.py` (ASan/UBSan).

Initial normal-operation measurements were kept by the developer. The earlier incomplete-page/core-list failures
were observed before instrumentation. They remain unexplained until reproduced
with useful measurements. No slowdown fix is claimed.

Confirmed during investigation: a cold `/api/card/folders` request spent
5.74 s inside the handler, only 25–34 ms sending. Cached requests used
44–55 ms. The page requested this recursive card scan even with Library
hidden. Firmware `4aa0b9c-weblazy` defers that request until Library is opened.
The normal startup request group subsequently completed in 1.216 s, with
all full responses received. This does not attribute the earlier longer
stalls; the diagnostic trace is retained.

## V2 responsiveness trial

The Board page polls every 15 seconds while visible and idle. Periodic
refreshes reuse the loaded core list when the boot identifier, core
generation and arcade set generation in `/api/state` are unchanged.
An explicit Refresh forces a new list. The controller still serves
`/api/cores` normally to other clients.

`GET /api/diagnostics?ui=1` returns microseconds. The home and game counters
are separate. `home_polls`, `home_gap_us`, `home_peak_us` describe the number
of controller polls, the latest interval and the longest interval since
entering the menu. The matching `game_*` fields describe game status checks.
These intervals include contention, scans and other work. They cannot tell
when a physical key was pressed. A new menu session resets the home peak.

- `osd_open_us` measures from processing the detected hotkey through the
  successful OSD open. It excludes the wait for detection and TV scanout.
- `first_background_us` measures from entering the menu to the first
  successful background slot command. It excludes FPGA loading and panel
  latency. A missing theme can leave this unset.
- A duration of -1 means there is no sample. The last OSD opening remains
  available after return and clears on the next game’s first status sample.
  Existing `?exit=1` continues to report save and
  return timings separately.

For a board comparison, capture idle samples, then repeat while importing a
disposable ROM folder. Record requests and key response separately. A busy
HTTP server can queue a probe before its own handler timer starts.

Treat the `catalog` field in `GET /api/state` as an opaque change token.
It combines boot ID, storage generation, set generation and arcade discovery
status generation. A failed discovery or retry can update the web listing
without forcing a card rescan.

## Measuring input stalls in v2-polish3

Send `POST /api/diagnostics?reset=1` with `X-TangLoader: 1` and an empty
body just before a trial. This clears the lock counters and the two poll
windows. It preserves the existing UI totals and peaks. The resets use
separate critical sections. Start from idle for comparable measurements.

- `GET /api/diagnostics?ui=1` adds `home_window_us` and `game_window_us`.
  Each peak needs two samples after reset. A new game starts a fresh gap
  measurement. Stay in the loader for an import trial.
- `GET /api/diagnostics?locks=1` groups measurements by poll, web_write,
  crc, art, background, info, library, save and other. For each group,
  `count` counts successful mutex acquisitions. `timeouts` includes failed
  immediate tries. `wait_us` sums all waits, including failures.
  `max_wait_us` and `max_hold_us` are the longest wait and completed hold.
  A reservation counts once across its enclosed sessions. Probes can fail
  after acquisition. A hold spanning reset is excluded, and a wait that
  finishes after reset is charged in full. Link switching and restart holds
  bypass these counters.

Read both reports after the final item and before cleanup. The HTTP server
serializes requests, so an in-progress write can delay a diagnostic read.
The lock report contains maxima and totals, not a timeline of individual stalls.
