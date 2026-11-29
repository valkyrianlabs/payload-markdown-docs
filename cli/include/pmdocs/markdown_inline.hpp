#pragma once

// A CommonMark + GFM inline reader, just enough to read table cells, directive
// labels and attribute values the way payload-markdown's renderer (remark,
// micromark) does: code spans, backslash escapes, character references,
// emphasis, strong, strikethrough, links, images, autolinks, raw HTML and
// breaks. It produces a small node tree; the text functions below turn it into
// the comparable values `pmdocs facts` compares (payload-markdown
// src/directives/docs/text.ts and src/directives/inlineText.ts).
//
// Inline directives (`:fact[…]{…}` and the other roles) are recognised on the
// parsed nodes by inline_directives.cpp; they become Directive nodes whose
// children are the label, so every text function below reads them as their
// label's text.

#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pmdocs::markdown {

struct InlineNode {
  enum class Kind { Text, Code, Emphasis, Strong, Delete, Link, Image, Html, Break, FootnoteReference, Directive };

  Kind kind = Kind::Text;
  // Text, Code and Html: the value; Image: the alt text.
  std::string value;
  std::vector<InlineNode> children;
  // Directive: the role name and its attributes.
  std::string name;
  std::vector<std::pair<std::string, std::string>> attributes;
  // Offsets into the parsed source: [begin, end).
  std::size_t begin = 0;
  std::size_t end = 0;
};

// Link reference and footnote definitions of a document (normalized labels).
// Without them `[x]` is text, as micromark only links a defined label.
struct ReferenceDefinitions {
  std::set<std::string> links;
  std::set<std::string> footnotes;
};

struct InlineOptions {
  // GFM table cell: `\|` inside a code span is a pipe.
  bool table_cell = false;
  const ReferenceDefinitions* definitions = nullptr;
};

ReferenceDefinitions collect_reference_definitions(std::string_view markdown);
std::string normalize_reference_label(std::string_view label);

// Parses inline Markdown. Line endings must be "\n"; leading whitespace of
// continuation lines is skipped and trailing whitespace of the source is not
// part of any node.
std::vector<InlineNode> parse_inline(std::string_view source, const InlineOptions& options = {});

// Merges adjacent text nodes (as mdast does).
void merge_text_nodes(std::vector<InlineNode>& nodes);

// Character classes (JavaScript /\s/ and micromark's punctuation).
bool is_unicode_whitespace(char32_t code_point);
bool is_unicode_punctuation(char32_t code_point);
bool is_ascii_punctuation(char32_t code_point);

// Decodes one UTF-8 code point at `offset`; invalid bytes decode as U+FFFD of length 1.
char32_t decode_utf8_at(std::string_view text, std::size_t offset, std::size_t& length);
// The code point that ends at `offset` (U+0000 when offset is 0).
char32_t decode_utf8_before(std::string_view text, std::size_t offset);
void append_utf8(std::string& out, char32_t code_point);

// `value.replace(/\s+/g, ' ').trim()`.
std::string collapse_whitespace(std::string_view value);
// JavaScript `trim()`.
std::string js_trim(std::string_view value);

// The comparable value of inline Markdown (text.ts phrasingToComparable): plain
// text with code marks, emphasis markers, escapes and HTML tags removed,
// references decoded, breaks as spaces, whitespace collapsed.
std::string phrasing_to_comparable(const std::vector<InlineNode>& nodes);
// A name cell (text.ts nameCellToComparable): placeholders such as `<remote>` kept.
std::string name_cell_to_comparable(const std::vector<InlineNode>& nodes);

// The plain text of a directive `[label]` (inlineText.ts directiveLabelToText).
std::string directive_label_to_text(std::string_view raw);
// An entry name or table caption written in `[…]` (text.ts referenceLabelToText):
// like a label, but `<…>` outside code is literal text.
std::string reference_label_to_text(std::string_view raw);
// An attribute value as inline Markdown (text.ts attributeToComparable).
std::string attribute_to_comparable(std::string_view value);
// Backslash escapes and character references in a directive attribute value
// (inlineText.ts decodeDirectiveAttributeValue); quote is '"', '\'' or 0.
std::string decode_directive_attribute_value(std::string_view value, char quote);

// Decodes a character reference body (`amp`, `#38`, `#x26`); false when invalid.
bool decode_character_reference(std::string_view body, std::string& out);

} // namespace pmdocs::markdown
