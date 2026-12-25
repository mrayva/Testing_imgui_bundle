# Grid roadmap

Features to build into the shared grid (`database/grid/`), after comparing it with DearSQL's table
and with the documented features of other grid libraries (December 2026). We build the ideas;
we do not copy code, least of all from paid tiers.

Read for this: egui_table (since archived into another repository), egui-data-table,
ui-grid-egui, AG Grid, Tabulator, TanStack Table, Perspective, react-data-grid, RevoGrid and
MudBlazor's data grid, several only in part.

Already there: multi-column sort, filter box and filter by value, virtualisation, frozen rows
and columns, column resize, reorder and hide, range selection, copy and paste, cell editing,
server-side sort, filter and paging, links, footer hook, themes.

## Steps

| Step | Features | Seen in | Size |
|---|---|---|---|
| 1. Change log (done) | Pending changes with Save and Reject | DearSQL | Large |
| | Undo and redo | egui-data-table, Tabulator, RevoGrid (paid) | Medium |
| | Add, duplicate and delete rows as pending changes | egui-data-table, Tabulator | Medium |
| 2. Everyday tools | Export the view to CSV (done) | RevoGrid, ui-grid-egui | Small |
| | Built-in totals (sum, average, min, max, count), also of a selection (done) | Tabulator, TanStack, react-data-grid | Small |
| | Fill down and fill handle (done) | Tabulator, RevoGrid, react-data-grid | Medium |
| | Per-column filters: text, number range, pick from values (done) | TanStack, Tabulator, RevoGrid | Medium |
| | Flash cells that change in live data (done) | our own | Small |
| 3. Layout | Saved views: filters, sorts, layout (done) | Tabulator, ui-grid-egui | Small to medium |
| | Grouped headers, pinning a column from its menu (done) | TanStack, RevoGrid | Medium |
| 4. Only if needed | Row grouping with subtotals (done), tree rows (done) | many | Large |

Step 1 is one design: edits, added and removed rows go into one record that Save, Reject, undo
and redo all work from. Step 4 changes how rows are laid out and could cost speed.

## Left out

Pivot tables, charts, formulas, Excel files and Gantt: each is closer to a product of its own
than to a grid feature.
