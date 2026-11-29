#pragma once

// The reference-table model of payload-markdown (src/directives/docs/model.ts),
// read from Markdown source with a line-oriented reader instead of remark:
// the top-level block structure (paragraphs, GFM tables, fences, lists,
// blockquotes, HTML blocks, headings), directive marker lines (lineScanner.ts,
// trappedMarkers.ts, remarkDirectiveLines.ts), container nesting
// (remarkCompileLayouts.ts), and then `docs-table` / `:::entry` models with
// their rows, keys, cells, bindings and diagnostics.
//
// payload-markdown's docs-table-vectors.json is the acceptance test
// (cli/tests/docs_table_tests.cpp).

#include "pmdocs/directive_spec.hpp"

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pmdocs::docs {

struct Place {
  std::size_t line = 0;
  std::size_t column = 0;
};

// Directive attributes as strings, in authored order (a later duplicate
// replaces the value in place, as an object property does).
struct Attributes {
  std::vector<std::pair<std::string, std::string>> items;

  const std::string* get(std::string_view key) const;
  bool has(std::string_view key) const { return get(key) != nullptr; }
  void set(const std::string& key, std::string value);
};

// Where a table cell is in the file (byte offsets into the whole document).
struct CellLocation {
  std::size_t line = 0;
  // The cell between its pipes (or the line edge), and its trimmed content.
  std::size_t segment_begin = 0;
  std::size_t segment_end = 0;
  std::size_t content_begin = 0;
  std::size_t content_end = 0;
};

struct DocsSourceCell {
  // Markdown source as authored and the comparable value.
  std::string raw;
  std::string text;
  std::optional<CellLocation> location;
};

struct DocsSourceRow {
  std::vector<DocsSourceCell> cells;
  std::optional<Place> place;
};

struct DocsSourceTable {
  std::vector<DocsSourceCell> header;
  std::optional<Place> place;
  std::vector<DocsSourceRow> rows;
};

struct DocsSourceEntry {
  Attributes attributes;
  std::vector<DocsSourceEntry> children;
  // The `[Name]` as plain text.
  std::string name;
  std::optional<Place> place;
  // The first paragraph's Markdown source, when the body starts with one.
  std::optional<std::string> summary;
  // The marker's source lines (an attribute block may span lines).
  std::size_t marker_start_line = 0;
  std::size_t marker_end_line = 0;
};

struct DocsTableSource {
  Attributes attributes;
  std::optional<std::string> caption;
  std::vector<DocsSourceEntry> entries;
  // "container" or "leaf".
  std::string form = "container";
  std::optional<Place> place;
  std::vector<DocsSourceTable> tables;
  std::size_t marker_start_line = 0;
  std::size_t marker_end_line = 0;
};

struct DocsReport {
  std::string code;
  std::string message;
  std::optional<Place> place;
  bool info = false;
};

struct DocsField {
  enum class Origin { Attribute, Body, Cell };

  // Rendered column index (cells only).
  std::optional<std::size_t> column;
  const DocsSourceEntry* entry = nullptr;
  // An attribute value taken as literal text, not Markdown.
  bool literal = false;
  Origin origin = Origin::Cell;
  std::string raw;
  std::string text;
  // Cells: where the cell is (fill writes it).
  std::optional<CellLocation> location;
};

using DocsFields = std::vector<std::pair<std::string, DocsField>>;

const DocsField* find_field(const DocsFields& fields, std::string_view key);

struct KeepItem {
  std::string field;
  std::string row;
};

struct DocsModelEntry {
  std::vector<std::size_t> children;
  std::size_t depth = 0;
  const DocsSourceEntry* entry = nullptr;
  // Explicit binding, resolved (absent when invalid) and as written.
  std::optional<std::string> fact;
  std::optional<std::string> fact_raw;
  // The explicit binding cell (fact column), when the binding came from one.
  std::optional<CellLocation> fact_location;
  DocsFields fields;
  std::optional<std::string> id_override;
  std::size_t index = 0;
  std::string key;
  std::string kind;
  std::string name;
  bool open = false;
  long parent = -1;
  std::vector<std::string> path;
  std::optional<Place> place;
  // Index of the table row (in the first table).
  std::optional<std::size_t> row;
  std::string segment;
  std::optional<DocsField> summary;
  bool synthetic = false;
  // fact is `-` (is_unbound_fact_marker): the row is the author's.
  bool unbound = false;
};

struct DocsTableModel {
  std::optional<std::string> caption;
  std::vector<std::string> columns;
  bool complete = false;
  std::vector<DocsReport> diagnostics;
  std::vector<DocsModelEntry> entries;
  std::vector<std::size_t> fact_columns;
  std::string form = "container";
  std::optional<std::string> from;
  std::vector<std::string> header_fields;
  std::vector<std::string> header_texts;
  std::optional<std::string> id;
  std::vector<KeepItem> keep;
  DocsKind kind;
  std::string layout = "table";
  std::vector<std::string> omit;
  std::optional<Place> place;
  std::optional<std::string> tree;
  // The source the model was built from (entries and fields point into it).
  std::shared_ptr<const DocsTableSource> source;
};

struct StandaloneEntryModel {
  std::vector<DocsReport> diagnostics;
  std::optional<std::string> fact;
  std::optional<std::string> fact_raw;
  DocsFields fields;
  std::string key;
  DocsKind kind;
  std::string name;
  std::string row_kind;
  std::optional<DocsField> summary;
  bool unbound = false;
  std::shared_ptr<const DocsSourceEntry> entry;
};

// A `:fact[value]{id="…" field="…"}` anywhere in a document (prose,
// headings, lists, blockquotes, table cells).
struct InlineFact {
  // Absent when the binding is invalid.
  std::optional<std::string> id;
  std::string field = "value";
  // The label's comparable value (as a cell's), and the directive as written.
  std::string value;
  std::string raw;
  bool blank = false;
  // The `:`: line and byte column.
  std::size_t line = 0;
  std::size_t column = 0;
  // Document offsets of the label (between the brackets); fill writes there.
  std::size_t label_begin = 0;
  std::size_t label_end = 0;
  bool label_is_code = false;
  bool in_table_cell = false;
};

struct DocsExtraction {
  // docs-table blocks in the order they start in the source.
  std::vector<DocsTableModel> tables;
  // :::entry blocks outside any docs-table.
  std::vector<StandaloneEntryModel> entries;
  // Every :fact, in source order.
  std::vector<InlineFact> inline_facts;
  // Every docs model diagnostic (tables and standalone entries) plus the
  // inline directive diagnostics (invalid-binding, blank-fact,
  // malformed-inline-directive, unknown-inline-attribute, empty-inline-label),
  // in source order (the leaf form's docs-table-no-table is not reported).
  std::vector<DocsReport> diagnostics;
};

// Reads every docs-table and standalone entry of one Markdown document.
// Frontmatter (a leading `---` block) is skipped; lines and offsets are those
// of `markdown` itself.
DocsExtraction extract_docs_tables(std::string_view markdown, const DirectiveSpec& spec);

// Binding grammar (binding.ts).
bool is_valid_from(std::string_view value);
bool is_full_fact_id(std::string_view value);
std::string join_fact_id(std::string_view from, std::string_view relative, const std::optional<std::string>& separator);
std::string strip_positionals(std::string_view text);
std::optional<bool> parse_binding_boolean(std::string_view value);
// The implicit id of a row of a table with `from` (absent for synthetic rows
// and rows with an explicit fact).
std::optional<std::string> implicit_fact_id(const DocsTableModel& model, const DocsModelEntry& entry);

// A `fact` value that marks a row as the author's: no explicit and no implicit
// binding (`-`). payload-markdown adopts the same rule in the release this
// ships against; keep the check here so it can be aligned in one place.
bool is_unbound_fact_marker(std::string_view value);

// A kind's field definition; unknown keys use the kind's "*" field, else plain Markdown.
KindField kind_field(const DocsKind& kind, std::string_view key);

} // namespace pmdocs::docs
