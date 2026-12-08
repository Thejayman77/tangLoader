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
