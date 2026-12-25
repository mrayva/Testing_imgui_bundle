# Shared grid: design proposal

Status: design accepted. All six phases are implemented (results below).

Scope: the GUI only (speed and features of the table/grid). Database work
(`libdearsql`: engines, schema, queries) is out.

## Where we are

`tests/table_bench/run.sh`, CPU only, WSL2, 24 cores, ms. DearSQL is `TableRenderer`
at `22194a5`.

| 1M rows x 3 columns | DearSQL | Async | Reactive |
|---|---|---|---|
| idle frame | 0.026 | 0.019 | 0.016 |
| scrolling frame (p95) | 0.038 | 0.03 | 0.02 |
| first load | 73 | 38 | 320 |
| new data: off the UI thread | - | 86 | 315 |
| new data: UI stall | 15 | 0.1 | 0.1 |
| filter keystroke | server side | 8 | 8 |

| 100k rows x 3 columns | DearSQL | Async | FlexBuffers |
|---|---|---|---|
| idle frame | 0.026 | 0.019 | 0.078 |
| new data: UI stall | 1.4 | 0.07 | 14.5 |
| filter keystroke | server side | 0.8 | 1.3 |
| frame with a filter typed | server side | 0.02 | 1.7 |

| 1k rows, idle frame | DearSQL | Async | FlexBuffers |
|---|---|---|---|
| 20 columns | 0.114 | 0.073 | 0.085 |
| 60 columns | 0.143 | 0.15 | 0.23 |

What this says:

- **Drawing is not the problem.** Every frame measured is under 0.4 ms of a 16.7 ms
  budget, scrolling included.
- **The costs are stalls and data hand-over:** FlexBuffers decodes on the UI thread
  (14.5 ms at 100k rows), a filter keystroke rescans on the UI thread (8 ms at 1M),
  and `ReactiveListWidget` formats every row on every refresh.
- **`FlexbufferTableWidget` cannot scroll sideways**; it squeezes all columns into the
  window. It also still filters every frame.
- Skipping off-screen columns matters less than expected: at 60 columns `AsyncTableWidget`
  is about level with DearSQL, which already skips them.

## Features today

| | DearSQL | Ours (varies by widget) |
|---|---|---|
| Selection | cells and ranges, drag, row numbers | whole rows (multi-select) |
| Keyboard | cell navigation, scroll into view | ImGui row navigation |
| Clipboard | copy cell, row, block; paste block | async, reactive: a method that copies selected rows, no Ctrl+C |
| Editing | inline, dropdown, date picker, bool toggle, set NULL, clear, delete row | none |
| Display | row numbers, NULL, edited and pending-delete marks | colour callbacks, custom renderer, icons |
| Sort | header click, done by the server | client, multi-column |
| Filter | "filter by value" menu, done by the server | client substring box |
| Columns | resize | resize, reorder, hide, freeze |
| Database-aware | follow foreign key | none |

Keep everything in the right-hand column.

## Proposal

One `Grid` draws and handles input. A `GridSource` supplies data. The three widgets
become sources behind their current public APIs.

```cpp
// one immutable set of rows. a new data set is a new source
struct GridSource {
    virtual int RowCount() const = 0;
    virtual uint64_t RowId(int row) const = 0;            // stable across data sets
    // text of one cell. may format into scratch. callable from any thread
    virtual std::string_view Text(int row, int col, std::string& scratch) const = 0;
    virtual bool Matches(int row, std::string_view filter) const = 0;
    virtual std::function<bool(int, int)> Less(const GridSort*, int count) const = 0;
};

class Grid {
public:
    std::vector<GridColumn> columns;                    // header, width, flags
    void SetSource(std::shared_ptr<const GridSource>);  // any thread
    void Render(const char* id);                        // UI thread
    // selection, clipboard, scroll-to-cell, callbacks (edit, delete, menu)
};
```

Rules:

1. **The UI thread does nothing that grows with the row count.** Filtering and sorting
   build a *view* (a list of source rows). Above a threshold a worker builds it, and the
   old view stays on screen until it is ready. This extends `Resorter` to cover filtering.
2. **Decoding happens before `SetSource`,** on the producer's side. That takes the
   FlexBuffers decode off the UI thread.
3. **Text is formatted only when needed:** for cells on screen, and on the worker while
   filtering. The cost moves, it does not vanish: a filter over typed data has to format
   every cell once, so a source may cache.
4. **Rows are identified by `uint64_t`,** not position or `ImGuiID`. Grid keeps its own
   selection, so 32-bit hash collisions go away.
5. **A cell range is positional.** When the view changes (sort, filter, new data), it
   collapses to the cursor cell, found again by row id.
6. **No dependency on DearSQL's theme or `imshell`.** Colours and icons come in through a
   small style struct.
7. More columns than ImGui allows (512): show the first ones and say so.

Written fresh, using DearSQL's behaviour as the reference. Copying its code would need a
licence check first.

## Phases

Each is its own pull request, with tests driven by real input events.

| | Contents | Done when |
|---|---|---|
| 1 | `Grid`, `GridSource`, view worker; port `AsyncTableWidget` | existing tests pass; no frame or keystroke over 2 ms at 1M rows; idle no slower than today |
| 2 | Port FlexBuffers and Reactive | no UI stall over 2 ms on new data; FlexBuffers scrolls sideways; Reactive hand-over near Async's |
| 3 | Cell and range selection, keyboard, copy | behaves like DearSQL for drag, shift-click, arrows, Ctrl+C |
| 4 | Row numbers, NULL, cell menu, filter by value | |
| 5 | Editing: inline, paste, delete, set NULL, then dropdown and date editors | the conflict rules below are tested |
| 6 | Hooks for database-aware extras (foreign key, server-side sort and filter) | |

Phases 1 and 2 also close audit items 9 (ImGui ID conflicts) and, if the totals row is
drawn as a pinned footer, 15.

## Phase 1 results

`database/grid/` holds the grid; `AsyncTableWidget` uses it with its public API unchanged.

| `AsyncTableWidget`, ms | before | after |
|---|---|---|
| filter keystroke, 1M rows (UI time) | 8 | 0.09 |
| keystroke until rows are ready, 1M rows | 8 | 8 |
| idle frame, 1M rows x 3 | 0.019 | 0.018 |
| idle frame, 100k rows x 60 | 0.15 | 0.08 |

Where it differs from the proposal above:

- Columns belong to `Grid`, not the source.
- Selection is still ImGui's row selection, because callers read it directly. Rule 4
  (64-bit ids) arrives with cell ranges in phase 3.
- **Target missed:** Ctrl+A takes 4 ms at 100k rows and 47 ms at 1M, since that
  selection stores every id. Phase 3 replaces it.

Also fixed on the way: a sort set in code before the first frame was wiped by the header,
and `SetSort(col, ImGuiSortDirection_None)` sorted descending instead of clearing.

## Phase 2 results

`FlexbufferTableWidget` and `ReactiveListWidget` use the grid too.

| ms | before | after |
|---|---|---|
| FlexBuffers: UI stall on new data, 100k rows | 14.7 | 0.16 |
| FlexBuffers: idle frame, 100k rows | 0.077 | 0.018 |
| Reactive: hand-over of new data, 1M rows | 322 | 13 |
| Reactive: first load, 1M rows | 326 | 12 |

- FlexBuffers frames over 256 KiB are decoded on a worker, and the table scrolls sideways.
- Reactive rows are formatted when shown. The first filter over a data set formats every
  row on the thread building the view: about 250 ms at 1M rows, then 15 ms per keystroke.
  With a filter typed, each refresh pays that on the refreshing thread, as before.
- The totals row is pinned under the table.

## Phase 3 results

`Grid::cellSelection` (`EnableCellSelection()` on the widgets) selects blocks of cells: click,
drag, shift-click, arrows, Home, End, Page Up and Down, Ctrl+arrows to an edge, Shift to
extend, Ctrl+A, Escape and Ctrl+C (one cell as is, a block as CSV). The demo tables use it.
Without it rows are selected as before, and Ctrl+C copies them with a header, tab-separated.
Selected ids are 64-bit and kept sorted.

| 1M rows, ms | rows | cells |
|---|---|---|
| idle frame | 0.02 | 0.02 |
| Ctrl+A (was 47) | 2 | 5 |
| new data with everything selected | 0.1 | 5.5 |

- Cell mode re-reads the ids of the selected rows when the data changes, so a selection of
  most of a million rows goes over the 2 ms budget.
- A block follows its rows through new data. If a sort or filter moves them, it shrinks to
  the cursor cell; if that row is gone, the selection is cleared.

Also fixed: a table of about a million rows aborted when scrolled to the bottom (an ImGui
clipper assertion, from float precision). This was there since phase 1.

## Phase 4 results

- `Grid::rowNumbers` (`ShowRowNumbers()`): a frozen column numbering the rows as shown.
  Clicking a number selects the row; shift-click or dragging extends.
- `GridSource::IsNull()`: the cell shows a muted NULL, copies as empty, sorts last when
  ascending, and is not handed to typed extractors. `AsyncTableWidget::Row::SetNull()`;
  FlexBuffers rows treat a missing key or null as NULL. The reactive list has typed
  columns with no missing values.
- With selection on, right-click offers Copy cell, Copy row (CSV) and Filter by value,
  then the widget's own items (`Grid::cellMenu` turns the built-in ones off).
- Value filters compare the raw value from `GridSource::Value()`, combine with each other
  and with the filter box, one per column, and show as chips that remove them.

At 1M rows: idle frame 0.03 ms with row numbers; applying a value filter costs the UI
thread 0.07 ms and the rows are ready in 20 ms.

Also fixed: the clipper assertion could still fire when a very large table, scrolled far
down, was given few rows.

## Phase 5 results

A table is editable once `Grid::hooks.edit` is set (`SetEditCallback()` on
`AsyncTableWidget`), with cell selection. The grid hands over `{row id, column, value}`; the
owner writes and publishes new data, or returns why it could not.

- Start: Enter, F2, double-click, typing over a cell, or the menu. Enter commits and moves
  down, Tab moves right, a click elsewhere commits, Escape cancels.
- Delete empties the selected cells, Ctrl+V pastes a block or fills a selection, the menu
  sets NULL and deletes rows.
- Editors: a text field (a box for long or multi-line values), a list of choices, a calendar
  that keeps the time. `GridColumn` has `readOnly`, `nullable`, `date`, `options`.

Conflict rules, each covered by `grid_editing_test`:

- An edit belongs to (row id, column) and follows its row through sorts and new data.
- If the value changes underneath, the typed text stays, the cell is marked, and on commit
  you choose between yours and theirs. Text left untouched is not written.
- If the row is no longer shown, the edit is dropped and the message keeps what was typed.

Safeguards: changing more than 100 cells at once, and deleting rows, ask first.

Not done: bool toggles; editing on the reactive list. FlexBuffers tables stay read-only.
The callbacks run on the UI thread, so a slow store has to queue the write.
Paste, delete and set NULL do not check for changes made while a confirmation is open.

Also fixed: a table without its own scroll area never took the keyboard.

## Phase 6 results

The hooks for database-aware extras, tried against in-memory data.

- **Links:** `GridColumn::linkTo` names where a column leads. A hovered or current cell shows
  an arrow, the menu has "Go to ...", and `hooks.follow` gets the row id and raw value.
- **Server-side sort and filter:** with `hooks.query` set the grid reports sorts, filter text
  and value filters and shows what `SetSource(source, revision)` brings. Answers to older
  queries are dropped, "loading..." shows while waiting, and the filter box applies on Enter
  or when left. `AsyncTableWidget`: `SetQueryCallback()` and `SetData(rows, revision)`.

The "Linked Tables" section of the demo shows both.

Not done: no real database behind the hooks.

## Paging

For grids with `hooks.query`, after DearSQL's table viewer: `SetPageSize()` adds `page` and
`pageSize` to the query and replaces the row count with first, previous, next, last and a page
size. The answer gives the total, `SetSource(source, revision, totalRows)`; without one, a full
page means there may be another.

Row numbers run on across pages. A new sort or filter goes back to the first page. A different
page starts at the top with nothing selected, so nothing unseen can be deleted; a plain refresh
of the same page keeps the selection. A page left past the end is swapped for the last one.

## Speed after phase 6

Phases 3 to 6 had cost speed, mostly in cell selection, where every visible cell was an ImGui
item with its own menu. Now only the cell under the mouse or with an open menu is one, and the
rest are a background colour. NULL flags moved out of line in `AsyncTableWidget::Row`.

| Async table, 20 columns | Phase 2 | Before | Now |
|---|---|---|---|
| Idle frame, cells and row numbers, ms | - | 0.147 | 0.065-0.068 |
| Idle frame, row selection, ms | 0.064 | 0.070 | 0.069-0.080 |
| Load 1M rows of 3 columns, ms | 37 | 62 | 47-50 |

## Long values

A cell draws the first line of its value, at most 512 bytes, so every row is one line high (the
clipper relies on that) and a huge value costs no more than a short one. Hovering a value that
was cut, or is over 50 bytes, shows more of it: up to 30 lines or 4000 bytes. Copy, filter and
edit use the whole value. Columns drawn by a custom renderer are that renderer's business.

A column icon (`SetColumnIcon`, or `SetColumnIcons` for one by row) taller than a line of text is
scaled down to it, keeping its shape.

## Boolean columns and the value inspector

After DearSQL's table and its value panel.

- `GridColumn::boolean`: true/false, t/f, yes/no and 1/0 draw as a checkbox. A click on the box,
  Space or Enter writes the opposite in the same spelling, through `hooks.edit`. NULL offers the
  two values; other text is shown as it is.
- `Grid::RenderInspector()`: the current cell's whole value, wherever the owner puts it, with
  Apply (Ctrl+Enter), Revert and Set NULL. Unlike DearSQL, typed text stays with its cell when
  another is selected, and data that changed underneath is pointed out before it is overwritten.

The multi-index table in the demo shows both.

## Date and time pickers, link markers

- `GridColumn::date` and `::time` pick the editor: a calendar, hour, minute and second lists, or
  both. A date alone is saved by clicking its day; with a time there is Save (or Enter) and
  Cancel. Now, Today, Tomorrow and Yesterday go by local time. Fractions, zones, the `T`
  separator and missing seconds are written back as they were.
- A column with `linkTo` has a small arrow in its header ("References ...") and its values are
  in the link colour, after DearSQL's foreign keys.

## Theme

The colours the grid paints itself (totals line, edited cell, conflict, refused change, links)
come from ImGui's style, so light and dark both work; `Grid::colors` (`SetColors()`) replaces them,
for instance with an application theme's roles. Context menus have DearSQL's padding and
spacing. Not done: `imshell` itself (a whole app shell) and its icons, which need an icon font.

## Pending changes

With `hooks.save` (`SetSaveCallback()`) nothing is written as it is typed. `ChangeLog`
(`database/grid/changes.h`) keeps changed cells, added rows and rows marked for deletion, by row
id; the grid draws them over the data (`ChangedSource`) and offers Save, Discard, Undo and Redo
(Ctrl+Z, Ctrl+Y) with Add, Duplicate, Delete, Restore and Revert in the cell menu. One user action
is one step, 100 steps are kept, and Discard is a step too. A save passes each edit with the value
it was made from, so the owner can refuse to overwrite someone else's; a cell that changed
underneath is shown in the conflict colour.

Limits: sorting, filtering and the totals hook use the data, not the pending values; added rows
sit at the end of every page and are always shown.

`save` gets the changes and a `done` to call from any thread: the owner writes on its worker,
publishes the new data and then calls `done("")`, or `done(why)` to leave the changes where they
are with the reason shown. Editing is locked meanwhile, which keeps the changes that were sent and
the changes on screen the same. A `done` that is dropped uncalled counts as a failure.

## Export and totals

`Csv()` gives the view as shown: sorted and filtered rows, the columns left visible in their order,
pending values and added rows, without rows marked for deletion. "Copy all as CSV" in the cell menu
puts it on the clipboard, and `hooks.exportCsv` adds an Export CSV button. It is built on the UI
thread.

`GridColumn::total` (or the cell menu's Total) shows a count, sum, average, minimum or maximum
under a column, over the rows that pass the filter, worked out from the data rather than pending
changes and on a worker above 20000 rows. A selected block shows its sum, average, minimum and
maximum beside the row count, up to 200000 cells. A paged grid exports and totals its page.

## Column filters

One filter per column, on top of the filter box: contains (ignoring ASCII case), a range with
either end open (numbers as numbers, otherwise as text, so ISO dates work and an end day takes in
its times), or values ticked from a list. "Filter column..." in the cell menu opens the editor;
each filter is a chip that a click removes and a right click reopens. `AddValueFilter()` takes
`ValueFilter::Contains`, `Range` or `OneOf` from code. The list offers what the other filters let
through, up to 1000 values, gathered on a worker for large tables. A source that answers queries
receives the filters in `GridQuery::values` and applies them with `ValueFilter::Passes` or its own
equivalent; it is offered Values only where the column has fixed options. Filters use the data,
not pending changes.

## Flashing changes

With `flashChanges` (`FlashChanges()`) a cell lights up and fades over `flashSeconds` when new data
brings it another value. Only cells on screen are remembered, by row id and column, so the cost does
not grow with the table; rows that just move do not flash, and neither does a row scrolled back to
or one seen for the first time. A saved edit flashes too, being new data. Rows need an id that stays
with them.

## Fill

Ctrl+D, or "Fill down" in the cell menu, copies the top row of the block down it; one selected row
takes the row above. The square at the bottom right of the block can be dragged down, up or
sideways, repeating the block's values (no counting series). Read only columns are left alone, NULL
goes only where it is allowed, up to 100000 cells at once. It is one undo step with pending changes,
and asks above 100 cells without.

## Saved views

With `savedViews` set, a Views button keeps the grid's arrangement under a name: the filter text,
column filters, sorts, column order, widths, hidden and pinned columns and totals. Columns are told by their
header, so a view survives columns being added or removed. Saving and applying are done at the next
render, between the column setup and the layout, the only place ImGui lets them be read and set.
The owner keeps the views as text (`WriteViews`, `ReadViews`, `hooks.viewsChanged`). The demo's
linked tables write `orders.views` and `customers.views`; the web build keeps them until the page
goes. ImGui's own ini file already remembers the last layout; filters come back only with a view.

## Pinned columns

The pinned columns are the leftmost `frozenColumns`, which stay put while the rest scroll
sideways, so only a table with `ImGuiTableFlags_ScrollX` offers it. "Pin column" and "Unpin
column" are added under ImGui's own entries in the header's menu; a column pinned goes after the
ones already there, and one column is always left to scroll. The move is made at the next render
with the frozen count, as ImGui's queued reorder will not cross the frozen edge. Dragging cannot
cross it either; ImGui's "Reset order" can, and then whatever is leftmost is pinned. ImGui's ini
file keeps the order but not the count, so after a restart pins come back with a saved view.

## Grouped headers

Columns beside each other with the same `group` share a label in a row above the header. ImGui has
no column spanning, and labels drawn inside the table would be crossed by its column borders, so
the row is a strip just above the table, drawn from where the columns were laid out that frame, as
the totals footer is below it. A group split by dragging a column into it gets a label each side,
as does one that reaches across the pinned edge. A label stays centred on what is on screen of its
columns. One level only.

## Row groups

With `grouping` set, the header's menu groups the rows by a column (`GroupBy` in code). The view
gets the rows that pass the filter arranged group after group, keeping their sort order within
each, and leaves out collapsed groups; totals and CSV still take every row. A group's line is not
a row: it is drawn between them, so selection, keys, fill and copy go on working on row numbers
with no gaps. The line shows the value, the count and the group's totals, under their columns or,
where the words cover a column, after the words. One level, one column, and not for server
queries. Folding follows the value, so it stays when new data arrives. Saved views keep the column.

Grouping is done on the worker: 1M rows took under 40 ms, and an ungrouped or grouped grid draws
at the same cost.

## Tree rows

`ShowTree(id, parent, column)` puts each row under the row whose id its parent column holds, and
indents `column`, with an arrow that folds what is under a row. A row with no parent, or one that
is not there, is a root; rows whose parents go round in a circle are still shown, once each.
Sorting is among siblings. A filter keeps what its matches are under, unfolds everything while it
lasts, and counts and totals only the matches. Otherwise totals and CSV take every row, folded or
not. Every line is a row, so selection, keys, fill and copy are as in a flat grid. A tree takes
the place of grouping and is not for server queries. Rows are not moved by changes not yet saved.
Saved views do not keep folds.

The tree is built on the worker: 1M rows took about 0.4 s, and it draws at the cost of a flat grid.

## To decide

1. **How big?** Targets above assume 1M rows. ImGui scrolls with 32-bit floats, so far
   beyond that scrolling is likely to lose precision (not tested).

Changing a header click or keystroke to build the view on a worker means the result can
arrive a frame or more later. Tests that expect it on the next frame will need to wait.
