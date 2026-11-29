#pragma once

// Inline directives (`:name[label]{attributes}`) as payload-markdown's scanner
// recognises them (src/directives/inline/scan.ts; the rules are published as
// `inline.recognition` in directive-spec.json). They are found on the parsed
// inline nodes of one paragraph, heading or table cell: a candidate is a
// literal `:role[` in a text node after a boundary, on a line that is not a
// block directive marker line; its label ends at the balancing literal `]` of
// a direct text child; `{` right after `]` opens an attribute block read from
// the source, closing on the same line.

#include "pmdocs/markdown_inline.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pmdocs::docs {

struct InlineFactBinding {
  bool blank = false;
  std::string field = "value";
  // Absent when the binding is invalid.
  std::optional<std::string> id;
};

struct InlineDirectiveRecord {
  std::string role;
  std::vector<std::pair<std::string, std::string>> attributes;
  // Offsets in the scanned source of the `:` and of the end (after `]` or `}`),
  // and of the label (between the brackets).
  std::size_t offset = 0;
  std::size_t end = 0;
  std::size_t label_begin = 0;
  std::size_t label_end = 0;
  // Label as plain text (nested roles give their labels), whitespace collapsed.
  std::string label_text;
  // The label is exactly one code span.
  bool label_is_code = false;
  std::optional<InlineFactBinding> fact;
};

struct InlineReport {
  std::string code;
  std::string message;
  // Offset in the scanned source.
  std::size_t offset = 0;
  bool info = false;
};

struct InlineScanContext {
  // The scanned text (a paragraph's lines joined with "\n", or one cell).
  std::string_view source;
  // Whether the line holding `offset` is a block directive marker line.
  std::function<bool(std::size_t offset)> directive_line;
};

struct InlineScanResult {
  std::vector<InlineDirectiveRecord> records;
  std::vector<InlineReport> reports;
};

// The registered roles (spec `inline.roles`).
bool is_inline_role(std::string_view name);

// Turns the inline directives in `nodes` into Directive nodes, in place.
InlineScanResult transform_inline_directives(std::vector<markdown::InlineNode>& nodes, const InlineScanContext& context);

// A document line, after list and blockquote prefixes, starts with "::".
bool is_directive_marker_line(std::string_view line);

} // namespace pmdocs::docs
