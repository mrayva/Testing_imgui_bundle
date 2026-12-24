# Audit — 2026-12-23

Scope: all first-party code (widgets, models, NATS clients, `main.cpp`, build, CI).
The WASM build was not tried. "Reproduced" means a small program showed the failure;
everything else comes from reading the code.

**Fixed: 1–5, 7, 8.** The FlexBuffers mailbox races in 10 are fixed too.
Everything else, and all the performance items, are still open.

## Bugs, by severity

| # | Where | Problem | Evidence |
|---|---|---|---|
| 1 | `flexbuffer_table_widget.h` `Sync()` | Network bytes go to `GetRoot` without `flexbuffers::VerifyBuffer`. A 6-byte junk payload aborts the process (assert); with `NDEBUG` it reads out of bounds. Any publisher on the subject can do it. | Reproduced |
| 2 | All three table widgets | Double buffer is not safe: two refreshes during one `Render()` rewrite the buffer being drawn (use-after-free). "Zero-lock" is not true here. | ThreadSanitizer race |
| 3 | `main.cpp` + `reactive_two_field_collection.h` | The UI thread `push_back`s while the refresh thread iterates the phmap without a lock. phmap iteration is not safe against inserts. | ThreadSanitizer race |
| 4 | All three widgets, multi-select | A record ID is passed to `SetNextItemSelectionUserData`, which ImGui treats as a row index. Ctrl+A selects the wrong rows (0 of 10 in the test, while reporting 10); Shift-click does not extend. With the FlexBuffers string-hash IDs a range could loop for billions of steps. The clipper also never includes the range source item. | Reproduced |
| 5 | `market_data_multi_index_table_model.h` `BuildAsyncRows` | `minTs > maxTs` walks past the end of the index: hang / undefined behaviour. | Reproduced (hang) |
| 6 | `reactive_two_field_collection.h`, ordered index | Values change before `erase(id)`, so the `std::set` cannot find the old entry: 10 entries for 8 elements, wrong order. Not used by the demo. | Reproduced |
| 7 | `flexbuffer_table_widget.h` `ApplySort` | Sorts strings, so numbers order 1, 10, 2. Clearing the sort is ignored. | Code |
| 8 | All three widgets | Clicking a header only sorts at the next data refresh: up to 3 s, never for the multi-index table until a button is pressed, never for FlexBuffers until a new frame. | Code |
| 9 | `async_table_widget.h`, `reactive_list_widget.h` | Both use the labels `Filter` / `Clear` with no `##` suffix, and three such tables share one window: ImGui ID conflicts. | Code |
| 10 | `LockFreeFlexbufferMailbox` | Documented single-producer, but the UI button and the nats_asio thread both publish (`++m_nextSequence` races). `Sync()` can also drop a frame newer than the one it picked. | Code |
| 11 | `nats_client_native.cpp` | Server disconnects are never reported (status stays "Connected"); subscribe errors are ignored and the log says "Subscribed"/"Published" even when offline; repeated Subscribe duplicates. | Code |
| 12 | `main.cpp` NATS default URL | `wss://demo.nats.io:8443`, but the cnats header has no websocket support, so the native default likely fails. | Not tried |
| 13 | `main.cpp` Advanced FreeType combo | `1 << hinting_mode` does not match the labels ("Light" sets `ForceAutoHint`, "Normal" sets `LightHinting`). | Code |
| 14 | `main.cpp` font scan | `~/.local/share/fonts` is never expanded. | Code |
| 15 | `reactive_list_widget.h` | The "always visible" totals row scrolls with the data. | Code |

## Performance

- Fixed: `Disconnect()` (and `Connect()`) joined the connect thread on the UI thread, frozen
  for up to the 5 s timeout. A pending attempt is now abandoned and joined later (only the
  app's exit still waits for it).
- Fixed: "Update Rows" ran one unindexed `UPDATE` per row, outside a transaction, on the UI
  thread. `foo(id)` is indexed, the update is one transaction (`database/foo_updates.h`) and
  it runs on a worker (not on the web, which has none).
- `FlexbufferTableWidget` allocates an O(rows) index vector and rescans for its filter
  every frame. (Fixed in the other two widgets, as is their O(selected × rows)
  selection lookup.)
- Each refresh rebuilds and re-formats every row, even when nothing changed.
- `BuildAsyncRows` keeps scanning after `limit` is reached.
- The NATS log and incoming queue grow without bound; the log draws every line.
- Up to 100 system fonts are loaded at startup.

## Dependencies (refreshed)

| | Before | After |
|---|---|---|
| imgui_bundle | 5e3c904 | v1.93.101 (b56babf) |
| sqlpp23 | 4335893 | 0.70 (fe28be1) |
| multi_index_lru | 2814322 | 959abd8 |
| nats_asio | 36095e5 | 4a1a399 |
| vcpkg baseline | 4f326c4 | 86ca3af |
| CI: nats-server / checkout / cache | 2.14.3 / v4 / v4 | 2.15.4 / v7 / v6 |

One source fix was needed: `boost::make_reverse_iterator` → `std::make_reverse_iterator`.
Built with gcc-14, `KITCHEN_SINK_WITH_NATS_ASIO=ON`, in `build_refresh/`: 6/6 tests pass,
the app starts. CI changes have not run. The WASM build still loads `nats.ws` unpinned
from a CDN. The README's gcc-15 warning was not rechecked (CMake's error message
suggests g++-15, the README says not to use it).

## Table rendering comparison

Harness: `tests/table_bench/` (`./run.sh`). Idle frames, CPU only, this machine (WSL2):

| 3 columns, p50 ms per frame | 1k | 10k | 100k | 1M |
|---|---|---|---|---|
| DearSQL `TableRenderer` | 0.026 | 0.026 | 0.027 | 0.026 |
| `AsyncTableWidget` | 0.020 | 0.024 | 0.060 | 0.424 |
| `ReactiveListWidget` | 0.017 | 0.020 | 0.056 | 0.431 |
| `FlexbufferTableWidget` | 0.018 | 0.023 | 0.060 | – |

DearSQL's frame cost is flat; the widgets here grow with row count because of the index
vector. At 20 columns DearSQL was level to about 60% dearer per frame (0.12–0.17 ms
against 0.08–0.12 ms), with noticeable run-to-run noise. Loading 1M×3: DearSQL 74 ms,
Async 40 ms, Reactive 318 ms (formatting). See the harness README for what is not
measured yet.

## Fixes for 1–5

1. FlexBuffers frames are verified before reading; rejected ones count as dropped.
2. Rows are published as immutable `shared_ptr` snapshots, which `Render()` holds.
3. `ReactiveTwoFieldCollection` has a state lock (`read_lock()`) that writers take and
   `ReactiveListWidget::Refresh` holds while copying. Writes are still assumed to come
   from one thread. ThreadSanitizer's lock-order checker reports cycles between this
   lock and `reaction`'s node locks, so the race test needs
   `TSAN_OPTIONS=detect_deadlocks=0` under TSan.
4. Item user data is now the display index, mapped to row ids by
   `AdapterIndexToStorageId`; the range source is kept in the clipper.
5. An inverted time range returns no rows.

Tests: `multi_select_test`, `market_data_range_test`, `table_refresh_race_test`, and a
junk/damaged-payload section in `flexbuffer_table_widget_test`. All fail on the old code.

## Fixes for 7 and 8

Rows stay in arrival order and sorting produces a separate order (`database/sorted_rows.h`),
so a header click applies to the rows on screen and clearing it restores the order. Tables
over 20 000 rows sort on a worker thread (not on the web, which has none). Sort keys are
extracted once per sort. FlexBuffers cells compare numerically when the value is a number.
Test: `sort_test`.
