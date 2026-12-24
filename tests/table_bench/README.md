# Table rendering benchmark: DearSQL vs this repo's widgets

`./run.sh` links `bench.cpp` with DearSQL's **release** objects, so every table is
drawn by one binary with one ImGui, one set of flags, the same data and window.
Needs `~/dearsql/scripts/build release` and a configured build here (`KITCHEN_BUILD`,
default `build_refresh`).

Columns (times in ms of CPU per frame or per operation):

| Column | Meaning |
|---|---|
| `load` | building the widget and handing it the first data |
| `idle` | median frame, nothing happening |
| `vs50` `vs95` | median and 95th percentile frame while wheel-scrolling up and down |
| `hs50` `hs95` | the same sideways, when the columns overflow the window (`-1`: the widget cannot) |
| `produce` | handing over a new data set, work that can run off the UI thread |
| `ui` | stall of the UI thread until the new rows are drawn |
| `keystrk` | median frame in which a filter keystroke lands (DearSQL filters on the server) |
| `filtrd` | median frame with filter text left in |
| `settle` | median time from a keystroke until the filtered rows are ready |
| `alloc` `KiB/f` `vtx` | idle-frame C++ allocations (`operator new` only) and vertices drawn |

Every input goes through ImGui's event queue, and each run checks that it took effect.

Not measured yet: GPU time, memory per row, selection of many rows, client-side sort
(DearSQL sorts on the server). Numbers above 0.1 ms vary by tens of percent between runs.

## What differs by design

| | DearSQL `TableRenderer` | `AsyncTableWidget` | `ReactiveListWidget` | `FlexbufferTableWidget` |
|---|---|---|---|---|
| Cell storage | `vector<vector<string>>`, copied on `setData` | `Row{vector<string>, any}`, double buffered | typed values + 3 strings, double buffered | strings decoded from a binary frame |
| Virtualisation | `ImGuiListClipper`, skips hidden columns | clipper, submits every column | clipper | clipper |
| Per frame, O(rows) | nothing | nothing (cached) | nothing (cached) | builds an index vector |
| Columns | any, capped at ImGui's limit | any (ImGui asserts past its limit) | 3, fixed | any |
| Sort | server side, via callback | client, `std::any`, at once | client, typed, at once | client, numeric or text, at once |
| Filter | server side | substring, on change | substring, on change | substring, every frame |
| Selection | cell ranges | ImGui multi-select, rows | ImGui multi-select, rows | ImGui multi-select, rows |
| Editing | inline, overlay, date picker, dropdown | none | none | none |

Related repos: `imshell` ships no table widget; `libdearsql` draws nothing (it only
produces the rows). DearSQL's terminal mode (`--tui`) renders tables with FTXUI and
is not comparable here.
