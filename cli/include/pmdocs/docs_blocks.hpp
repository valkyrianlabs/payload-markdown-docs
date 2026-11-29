#pragma once

// Line-oriented reading of a Markdown document into the tree payload-markdown's
// directive stages produce: root blocks (paragraphs, GFM tables, headings and
// everything else as opaque blocks), directive marker lines turned into
// containers, and containers nested by their close markers. Used by
// docs_table.cpp; exposed for tests.

#include "pmdocs/directive_spec.hpp"
#include "pmdocs/docs_table.hpp"
#include "pmdocs/markdown_inline.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pmdocs::docs {

struct SourceText {
  std::string_view text;
  // 1-based; index 0 is unused. Lines exclude their line ending.
  std::vector<std::size_t> line_starts;
  std::vector<std::string_view> lines;
  // The first line after frontmatter.
  std::size_t first_line = 1;
  // A document nested in a list item or blockquote: each line's line in the
  // whole document and the bytes its prefix took there (empty for the whole
  // document itself).
  std::vector<std::size_t> document_line;
  std::vector<std::size_t> document_shift;

  std::size_t last_line() const { return lines.size() - 1; }
};

SourceText index_source(std::string_view text);

struct ParagraphLine {
  std::size_t line = 0;
  // Document offset of the line's content (after its indentation).
  std::size_t offset = 0;
  std::string_view content;
};

struct TableRowSource {
  std::size_t line = 0;
  std::size_t column = 1;
  std::vector<CellLocation> cells;
};

struct Block {
  enum class Kind { Paragraph, Table, Heading, Container, List, Blockquote, Other };

  Kind kind = Kind::Other;
  std::size_t start_line = 0;
  std::size_t end_line = 0;

  // Paragraph.
  std::vector<ParagraphLine> lines;
  // Heading (its text lines are in `lines`).
  int heading_depth = 0;
  // List: each item's first line and content indent.
  std::vector<std::pair<std::size_t, std::size_t>> list_items;
  // Table.
  TableRowSource header;
  std::vector<TableRowSource> rows;
  // Container (a directive).
  std::string name;
  Attributes attributes;
  std::optional<std::string> label;
  std::optional<std::string> raw_label;
  Place place;
  bool leaf_form = false;
  std::size_t marker_start_line = 0;
  std::size_t marker_end_line = 0;
  std::vector<Block> children;
};

struct ParsedDirectiveLine {
  std::string name;
  Attributes attributes;
  std::optional<std::string> label;
  std::optional<std::string> raw_label;
  std::optional<std::string> raw_attributes;
  bool unexpected_text = false;
};

struct LayoutToken {
  enum class Action { Open, Close, CloseGrid, CloseSection };

  Action action = Action::Close;
  std::string name;
  Attributes attributes;
  std::optional<std::string> label;
  std::optional<std::string> raw_label;
};

// attributes.ts: parseDirectiveAttributesDetailed (without its warnings).
Attributes parse_directive_attributes(std::string_view value);
// attributes.ts: findDirectiveLabelEnd (index of the `]` closing the `[` at 0, or npos).
std::size_t find_directive_label_end(std::string_view value);
bool has_unclosed_directive_attribute_block(std::string_view value);
std::optional<ParsedDirectiveLine> parse_directive_line(std::string_view text);
// registry.ts parseMarkdownLineDetailed: the layout token a container line makes.
std::optional<LayoutToken> parse_container_line(std::string_view text, const DirectiveSpec& spec);
// presets.ts expandDirectivePresetLine.
std::string expand_preset_line(std::string_view text, const DirectiveSpec& spec);

// The root blocks of a document (no directive lines lifted); `nested` for the
// content of a list item or blockquote, where container markers are text.
std::vector<Block> parse_blocks(const SourceText& source, const DirectiveSpec& spec, bool nested);

// The content of a list (one document per item) or blockquote, as documents
// whose lines map back to the whole document.
struct NestedDocument {
  std::string text;
  SourceText source;
};

std::vector<std::unique_ptr<NestedDocument>> container_documents(const SourceText& source, const Block& block);

// A byte offset of `source` (a nested document's text, or the document) as an
// offset of the whole document whose line starts are `document_line_starts`.
std::size_t document_offset(const SourceText& source, const std::vector<std::size_t>& document_line_starts, std::size_t offset);

// The document's root nodes after directive lines are lifted and containers
// compiled.
std::vector<Block> parse_document(const SourceText& source, const DirectiveSpec& spec, const markdown::ReferenceDefinitions& definitions);

} // namespace pmdocs::docs
