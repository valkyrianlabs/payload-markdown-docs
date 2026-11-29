// Line-oriented reading of Markdown into payload-markdown's directive tree
// (see docs_blocks.hpp). The reference is remark-parse + remark-gfm followed
// by payload-markdown's trappedMarkers.ts, remarkDirectiveLines.ts and
// remarkCompileLayouts.ts; this reader only resolves what those stages need:
// which lines are top-level paragraph lines, where GFM tables, lists,
// blockquotes, fences and HTML blocks start and end, and the cells of tables.

#include "pmdocs/docs_blocks.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <regex>
#include <utility>

namespace pmdocs::docs {
namespace {

using markdown::InlineNode;

bool is_space_or_tab(char ch) {
  return ch == ' ' || ch == '\t';
}

bool is_word_char(char ch) {
  return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_';
}

bool is_name_char(char ch) {
  return is_word_char(ch) || ch == '-';
}

std::string lower(std::string_view value) {
  std::string out{value};
  std::ranges::transform(out, out.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return out;
}

std::string_view trim_spaces(std::string_view value) {
  while (!value.empty() && is_space_or_tab(value.front())) {
    value.remove_prefix(1);
  }

  while (!value.empty() && is_space_or_tab(value.back())) {
    value.remove_suffix(1);
  }

  return value;
}

bool is_blank(std::string_view line) {
  return std::ranges::all_of(line, is_space_or_tab);
}

struct Indent {
  std::size_t columns = 0;
  std::size_t bytes = 0;
};

Indent leading_indent(std::string_view line) {
  Indent indent;

  while (indent.bytes < line.size()) {
    const char ch = line[indent.bytes];

    if (ch == ' ') {
      ++indent.columns;
    } else if (ch == '\t') {
      indent.columns += 4 - indent.columns % 4;
    } else {
      break;
    }

    ++indent.bytes;
  }

  return indent;
}

// The line with `columns` columns of indentation removed (a tab that spans
// the boundary counts as removed).
std::string_view remove_indent(std::string_view line, std::size_t columns) {
  std::size_t used = 0;
  std::size_t index = 0;

  while (index < line.size() && used < columns) {
    if (line[index] == ' ') {
      ++used;
    } else if (line[index] == '\t') {
      used += 4 - used % 4;
    } else {
      break;
    }

    ++index;
  }

  return line.substr(index);
}

std::string js_trim_start(std::string_view value) {
  const auto trimmed = markdown::js_trim(std::string{value} + "x");
  // js_trim of value + "x" trims only the start; drop the sentinel.
  return trimmed.substr(0, trimmed.size() - 1);
}

// --- Block starts -----------------------------------------------------------

struct Fence {
  char marker = '`';
  std::size_t length = 0;
};

std::optional<Fence> fence_open(std::string_view line) {
  const auto indent = leading_indent(line);

  if (indent.columns > 3) {
    return std::nullopt;
  }

  const auto rest = line.substr(indent.bytes);

  if (rest.empty() || (rest.front() != '`' && rest.front() != '~')) {
    return std::nullopt;
  }

  const char marker = rest.front();
  std::size_t length = 0;

  while (length < rest.size() && rest[length] == marker) {
    ++length;
  }

  if (length < 3) {
    return std::nullopt;
  }

  if (marker == '`' && rest.substr(length).find('`') != std::string_view::npos) {
    return std::nullopt;
  }

  return Fence{marker, length};
}

bool fence_closes(std::string_view line, const Fence& fence) {
  const auto indent = leading_indent(line);

  if (indent.columns > 3) {
    return false;
  }

  const auto rest = line.substr(indent.bytes);
  std::size_t length = 0;

  while (length < rest.size() && rest[length] == fence.marker) {
    ++length;
  }

  return length >= fence.length && is_blank(rest.substr(length));
}

int atx_heading_depth(std::string_view line) {
  const auto indent = leading_indent(line);

  if (indent.columns > 3) {
    return 0;
  }

  const auto rest = line.substr(indent.bytes);
  std::size_t depth = 0;

  while (depth < rest.size() && rest[depth] == '#') {
    ++depth;
  }

  if (depth == 0 || depth > 6) {
    return 0;
  }

  return depth == rest.size() || is_space_or_tab(rest[depth]) ? static_cast<int>(depth) : 0;
}

bool is_thematic_break(std::string_view line) {
  const auto indent = leading_indent(line);

  if (indent.columns > 3) {
    return false;
  }

  const auto rest = line.substr(indent.bytes);
  char marker = 0;
  std::size_t count = 0;

  for (const char ch : rest) {
    if (is_space_or_tab(ch)) {
      continue;
    }

    if (ch != '*' && ch != '-' && ch != '_') {
      return false;
    }

    if (marker == 0) {
      marker = ch;
    } else if (ch != marker) {
      return false;
    }

    ++count;
  }

  return count >= 3;
}

int setext_underline(std::string_view line) {
  const auto indent = leading_indent(line);

  if (indent.columns > 3) {
    return 0;
  }

  const auto rest = trim_spaces(line.substr(indent.bytes));

  if (rest.empty() || (rest.front() != '=' && rest.front() != '-')) {
    return 0;
  }

  const char marker = rest.front();

  if (!std::ranges::all_of(rest, [&](char ch) { return ch == marker; })) {
    return 0;
  }

  return marker == '=' ? 1 : 2;
}

bool is_blockquote_start(std::string_view line) {
  const auto indent = leading_indent(line);
  return indent.columns <= 3 && indent.bytes < line.size() && line[indent.bytes] == '>';
}

// The content of a blockquote line: after `>` and one optional space.
std::string_view blockquote_content(std::string_view line) {
  const auto indent = leading_indent(line);
  auto rest = line.substr(indent.bytes + 1);

  if (!rest.empty() && is_space_or_tab(rest.front())) {
    rest.remove_prefix(1);
  }

  return rest;
}

struct ListItem {
  bool ordered = false;
  // The bullet, or the ordered delimiter.
  char marker = '-';
  long start = 0;
  std::size_t content_indent = 0;
  bool empty = false;
};

std::optional<ListItem> list_item_start(std::string_view line) {
  const auto indent = leading_indent(line);

  if (indent.columns > 3) {
    return std::nullopt;
  }

  const auto rest = line.substr(indent.bytes);
  ListItem item;
  std::size_t width = 0;

  if (!rest.empty() && (rest.front() == '-' || rest.front() == '+' || rest.front() == '*')) {
    item.marker = rest.front();
    width = 1;
  } else {
    while (width < rest.size() && width < 10 && std::isdigit(static_cast<unsigned char>(rest[width])) != 0) {
      ++width;
    }

    if (width == 0 || width > 9 || width >= rest.size() || (rest[width] != '.' && rest[width] != ')')) {
      return std::nullopt;
    }

    item.ordered = true;
    item.marker = rest[width];
    item.start = std::stol(std::string{rest.substr(0, width)});
    ++width;
  }

  const auto after = rest.substr(width);

  if (!after.empty() && !is_space_or_tab(after.front())) {
    return std::nullopt;
  }

  const auto marker_columns = indent.columns + width;

  if (is_blank(after)) {
    item.empty = true;
    item.content_indent = marker_columns + 1;
    return item;
  }

  // Columns of whitespace after the marker (tabs expand from the marker's end).
  std::size_t columns = marker_columns;
  std::size_t index = 0;

  while (index < after.size() && is_space_or_tab(after[index])) {
    columns += after[index] == '\t' ? 4 - columns % 4 : 1;
    ++index;
  }

  const auto spaces = columns - marker_columns;
  item.content_indent = spaces >= 5 ? marker_columns + 1 : columns;
  return item;
}


// The content of a list item's first line: after its marker and the spaces
// that make up the content indent.
std::string_view list_item_content(std::string_view line) {
  const auto indent = leading_indent(line);
  auto rest = line.substr(indent.bytes);
  std::size_t width = 0;

  if (!rest.empty() && (rest.front() == '-' || rest.front() == '+' || rest.front() == '*')) {
    width = 1;
  } else {
    while (width < rest.size() && std::isdigit(static_cast<unsigned char>(rest[width])) != 0) {
      ++width;
    }

    ++width;
  }

  rest = rest.substr(std::min(width, rest.size()));
  std::size_t spaces = 0;

  while (spaces < rest.size() && spaces < 4 && is_space_or_tab(rest[spaces])) {
    ++spaces;
  }

  // Five or more spaces: one belongs to the marker, the rest is indented code.
  if (spaces < rest.size() && is_space_or_tab(rest[spaces])) {
    spaces = 1;
  }

  return rest.substr(spaces);
}

const std::array<std::string_view, 62> kHtmlBlockNames = {
  "address", "article", "aside", "base", "basefont", "blockquote", "body", "caption", "center", "col", "colgroup",
  "dd", "details", "dialog", "dir", "div", "dl", "dt", "fieldset", "figcaption", "figure", "footer", "form",
  "frame", "frameset", "h1", "h2", "h3", "h4", "h5", "h6", "head", "header", "hr", "html", "iframe", "legend",
  "li", "link", "main", "menu", "menuitem", "nav", "noframes", "ol", "optgroup", "option", "p", "param",
  "search", "section", "summary", "table", "tbody", "td", "tfoot", "th", "thead", "title", "tr", "track", "ul",
};

// CommonMark HTML block start condition (1-7), 0 when none.
int html_block_start(std::string_view line) {
  const auto indent = leading_indent(line);

  if (indent.columns > 3) {
    return 0;
  }

  const auto rest = line.substr(indent.bytes);

  if (rest.empty() || rest.front() != '<') {
    return 0;
  }

  const auto lowered = lower(rest);

  for (const std::string_view name : {"script", "pre", "style", "textarea"}) {
    const auto prefix = std::string{"<"} + std::string{name};

    if (lowered.starts_with(prefix)) {
      const auto after = lowered.size() > prefix.size() ? lowered[prefix.size()] : '\0';

      if (after == '\0' || after == '>' || is_space_or_tab(after)) {
        return 1;
      }
    }
  }

  if (rest.starts_with("<!--")) {
    return 2;
  }

  if (rest.starts_with("<?")) {
    return 3;
  }

  if (rest.starts_with("<![CDATA[")) {
    return 5;
  }

  if (rest.size() > 2 && rest.starts_with("<!") && std::isalpha(static_cast<unsigned char>(rest[2])) != 0) {
    return 4;
  }

  {
    std::size_t at = 1;

    if (at < lowered.size() && lowered[at] == '/') {
      ++at;
    }

    std::size_t end = at;

    while (end < lowered.size() && std::isalnum(static_cast<unsigned char>(lowered[end])) != 0) {
      ++end;
    }

    const auto name = std::string_view{lowered}.substr(at, end - at);

    if (!name.empty() && std::ranges::find(kHtmlBlockNames, name) != kHtmlBlockNames.end()) {
      const auto after = end < lowered.size() ? lowered[end] : '\0';

      if (after == '\0' || is_space_or_tab(after) || after == '>' || (after == '/' && end + 1 < lowered.size() && lowered[end + 1] == '>')) {
        return 6;
      }
    }
  }

  static const std::regex open_tag{
    R"(^<[A-Za-z][A-Za-z0-9-]*(?:[ \t]+[A-Za-z_:][A-Za-z0-9_.:-]*(?:[ \t]*=[ \t]*(?:[^"'=<>`\s]+|'[^']*'|"[^"]*"))?)*[ \t]*/?>[ \t]*$)"};
  static const std::regex close_tag{R"(^</[A-Za-z][A-Za-z0-9-]*[ \t]*>[ \t]*$)"};
  const std::string text{rest};

  if (std::regex_match(text, open_tag) || std::regex_match(text, close_tag)) {
    return 7;
  }

  return 0;
}

bool html_block_ends(std::string_view line, int type) {
  const auto lowered = lower(line);

  switch (type) {
    case 1:
      return lowered.find("</script>") != std::string::npos || lowered.find("</pre>") != std::string::npos
        || lowered.find("</style>") != std::string::npos || lowered.find("</textarea>") != std::string::npos;
    case 2:
      return line.find("-->") != std::string_view::npos;
    case 3:
      return line.find("?>") != std::string_view::npos;
    case 4:
      return line.find('>') != std::string_view::npos;
    case 5:
      return line.find("]]>") != std::string_view::npos;
    default:
      return false;
  }
}

// A line that ends a paragraph (CommonMark "can interrupt a paragraph").
bool interrupts_paragraph(std::string_view line) {
  if (is_blank(line)) {
    return true;
  }

  if (leading_indent(line).columns > 3) {
    return false;
  }

  if (fence_open(line) || atx_heading_depth(line) > 0 || is_blockquote_start(line) || is_thematic_break(line)) {
    return true;
  }

  const auto html = html_block_start(line);

  if (html >= 1 && html <= 6) {
    return true;
  }

  if (const auto item = list_item_start(line)) {
    return !item->empty && (!item->ordered || item->start == 1);
  }

  return false;
}

// --- GFM tables -------------------------------------------------------------

// Offsets (within `line`) of the unescaped pipes; `\\` and `\|` are escapes.
std::vector<std::size_t> table_dividers(std::string_view line) {
  std::vector<std::size_t> dividers;

  for (std::size_t index = 0; index < line.size(); ++index) {
    if (line[index] == '\\' && index + 1 < line.size() && (line[index + 1] == '\\' || line[index + 1] == '|')) {
      ++index;
      continue;
    }

    if (line[index] == '|') {
      dividers.push_back(index);
    }
  }

  return dividers;
}

// The cells of a table row line, as [begin, end) segments within `line`.
std::vector<std::pair<std::size_t, std::size_t>> table_segments(std::string_view line) {
  std::vector<std::pair<std::size_t, std::size_t>> segments;
  const auto start = leading_indent(line).bytes;
  auto end = line.size();

  while (end > start && is_space_or_tab(line[end - 1])) {
    --end;
  }

  if (start >= end) {
    return segments;
  }

  const auto all = table_dividers(line);
  std::vector<std::size_t> dividers;

  for (const auto divider : all) {
    if (divider >= start && divider < end) {
      dividers.push_back(divider);
    }
  }

  if (dividers.empty()) {
    segments.emplace_back(start, end);
    return segments;
  }

  if (dividers.front() > start) {
    segments.emplace_back(start, dividers.front());
  }

  for (std::size_t index = 0; index + 1 < dividers.size(); ++index) {
    segments.emplace_back(dividers[index] + 1, dividers[index + 1]);
  }

  if (dividers.back() + 1 < end) {
    segments.emplace_back(dividers.back() + 1, end);
  }

  return segments;
}

// Cell count of a delimiter row, 0 when the line is not one.
std::size_t delimiter_row_cells(std::string_view line) {
  const auto indent = leading_indent(line);

  if (indent.columns > 3) {
    return 0;
  }

  std::size_t at = indent.bytes;
  bool seen = false;
  std::size_t cells = 0;
  const auto skip = [&]() {
    while (at < line.size() && is_space_or_tab(line[at])) {
      ++at;
    }
  };

  if (at < line.size() && line[at] == '|') {
    seen = true;
    ++at;
    skip();
  }

  while (at < line.size()) {
    if (line[at] == ':') {
      seen = true;
      ++at;
    }

    if (at >= line.size() || line[at] != '-') {
      return 0;
    }

    while (at < line.size() && line[at] == '-') {
      ++at;
    }

    if (at < line.size() && line[at] == ':') {
      seen = true;
      ++at;
    }

    ++cells;
    skip();

    if (at >= line.size()) {
      break;
    }

    if (line[at] != '|') {
      return 0;
    }

    seen = true;
    ++at;
    skip();
  }

  return seen ? cells : 0;
}

bool table_starts_at(const SourceText& source, std::size_t line) {
  if (line + 1 > source.last_line()) {
    return false;
  }

  const auto header = source.lines[line];

  if (leading_indent(header).columns > 3 || is_blank(header)) {
    return false;
  }

  const auto header_cells = table_segments(header).size();
  return header_cells > 0 && delimiter_row_cells(source.lines[line + 1]) == header_cells;
}

// A link reference definition line (it ends a table: a definition starts there).
bool is_definition_start(std::string_view line) {
  static const std::regex definition{R"(^ {0,3}\[(?:[^\]\\]|\\.)+\]:[ \t]*\S)"};
  return std::regex_search(std::string{line}, definition);
}

// A line that, after a table row, starts another block instead of a row.
bool starts_other_block(std::string_view line) {
  if (is_blank(line) || leading_indent(line).columns > 3) {
    return true;
  }

  return fence_open(line) || atx_heading_depth(line) > 0 || is_blockquote_start(line) || is_thematic_break(line)
    || html_block_start(line) != 0 || list_item_start(line) || is_definition_start(line);
}

TableRowSource read_table_row(const SourceText& source, std::size_t line) {
  TableRowSource row;
  row.line = line;
  const auto text = source.lines[line];
  row.column = leading_indent(text).bytes + 1;
  const auto base = source.line_starts[line];

  for (const auto& [begin, end] : table_segments(text)) {
    CellLocation cell;
    cell.line = line;
    cell.segment_begin = base + begin;
    cell.segment_end = base + end;
    auto content_begin = begin;
    auto content_end = end;

    while (content_begin < content_end && is_space_or_tab(text[content_begin])) {
      ++content_begin;
    }

    while (content_end > content_begin && is_space_or_tab(text[content_end - 1])) {
      --content_end;
    }

    cell.content_begin = base + content_begin;
    cell.content_end = base + content_end;
    row.cells.push_back(cell);
  }

  return row;
}

// --- Directive lines (attributes.ts, leafSyntax.ts, presets.ts, registry.ts) --

bool is_js_whitespace_at(std::string_view text, std::size_t offset, std::size_t& length) {
  const auto code_point = markdown::decode_utf8_at(text, offset, length);
  return markdown::is_unicode_whitespace(code_point) && !(length == 1 && code_point >= 0x80);
}

std::string strip_quotes(std::string_view value) {
  if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"') || (value.front() == '\'' && value.back() == '\''))) {
    return markdown::decode_directive_attribute_value(value.substr(1, value.size() - 2), value.front());
  }

  return markdown::decode_directive_attribute_value(value, 0);
}

std::vector<std::string> tokenize_attributes(std::string_view value) {
  std::vector<std::string> tokens;
  std::string current;
  bool escaped = false;
  char quote = 0;
  std::size_t offset = 0;

  while (offset < value.size()) {
    std::size_t length = 0;
    const bool whitespace = is_js_whitespace_at(value, offset, length);
    const auto character = value.substr(offset, length);
    const char ch = value[offset];
    offset += length;

    if (escaped) {
      escaped = false;
      current += character;
      continue;
    }

    if (ch == '\\' && quote != 0) {
      escaped = true;
      current += character;
      continue;
    }

    if ((ch == '"' || ch == '\'') && quote == 0) {
      quote = ch;
      current += character;
      continue;
    }

    if (quote != 0 && ch == quote) {
      quote = 0;
      current += character;
      continue;
    }

    if (whitespace && quote == 0) {
      if (!current.empty()) {
        tokens.push_back(current);
      }

      current.clear();
      continue;
    }

    current += character;
  }

  if (!current.empty()) {
    tokens.push_back(current);
  }

  return tokens;
}

void append_class(Attributes& attributes, const std::string& name) {
  const auto* existing = attributes.get("class");
  std::string value = existing != nullptr ? *existing : std::string{};

  if (!name.empty()) {
    value = value.empty() ? name : value + " " + name;
  }

  attributes.set("class", value);
}

bool is_attribute_shorthand(std::string_view token) {
  if (token.size() >= 2 && (token.front() == '#' || token.front() == '.')) {
    std::size_t length = 0;
    return !is_js_whitespace_at(token, 1, length);
  }

  const auto equal = token.find('=');
  return equal != std::string_view::npos && equal > 0;
}

// The directive marker kind a text starts with (lineScanner getDirectiveMarkerKind).
enum class MarkerKind { None, Container, Leaf };

MarkerKind marker_kind(std::string_view text) {
  const auto trimmed = js_trim_start(text);

  if (trimmed.starts_with(":::")) {
    return MarkerKind::Container;
  }

  if (trimmed.size() >= 3 && trimmed.starts_with("::") && is_name_char(trimmed[2])) {
    return MarkerKind::Leaf;
  }

  return MarkerKind::None;
}

std::optional<std::string> leaf_directive_name(std::string_view text) {
  const auto trimmed = markdown::js_trim(text);

  if (trimmed.starts_with(":::") || !trimmed.starts_with("::")) {
    return std::nullopt;
  }

  std::size_t end = 2;

  while (end < trimmed.size() && is_name_char(trimmed[end])) {
    ++end;
  }

  if (end == 2) {
    return std::nullopt;
  }

  if (end < trimmed.size()) {
    std::size_t length = 0;
    const bool whitespace = is_js_whitespace_at(trimmed, end, length);

    if (!whitespace && trimmed[end] != '[' && trimmed[end] != '{') {
      return std::nullopt;
    }
  }

  return trimmed.substr(2, end - 2);
}

// leafSyntax.ts getLeafDirectiveProblem() === undefined.
bool leaf_line_parses(std::string_view text, const std::string& name) {
  const auto trimmed = markdown::js_trim(text);
  const auto marker = "::" + name;

  if (!trimmed.starts_with(marker)) {
    return false;
  }

  auto rest = std::string_view{trimmed}.substr(marker.size());

  if (!rest.empty()) {
    std::size_t length = 0;

    if (!is_js_whitespace_at(rest, 0, length) && rest.front() != '[' && rest.front() != '{') {
      return false;
    }
  }

  auto after = js_trim_start(rest);
  std::string_view remaining = after;

  if (remaining.starts_with("[")) {
    const auto end = find_directive_label_end(remaining);

    if (end == std::string_view::npos) {
      return false;
    }

    remaining = remaining.substr(end + 1);
  }

  const auto attributes = js_trim_start(remaining);
  return attributes.empty() || (attributes.front() == '{' && attributes.back() == '}');
}

std::string to_container_line(std::string_view text) {
  const auto trimmed = js_trim_start(text);
  return std::string{text.substr(0, text.size() - trimmed.size())} + ":" + trimmed;
}

// --- Root blocks ------------------------------------------------------------

bool is_container_marker_line(std::string_view line, const DirectiveSpec& spec) {
  if (!line.starts_with(":::")) {
    return false;
  }

  return parse_container_line(expand_preset_line(markdown::js_trim(line), spec), spec).has_value();
}

// Tracks whether the content of a list item or blockquote ends in an open
// paragraph (so a following line can be a lazy continuation) or a fence.
struct ContainerContent {
  bool paragraph_open = false;
  std::optional<Fence> fence;

  void feed(std::string_view content) {
    if (fence) {
      if (fence_closes(content, *fence)) {
        fence.reset();
      }

      paragraph_open = false;
      return;
    }

    if (is_blank(content)) {
      paragraph_open = false;
      return;
    }

    if (const auto opened = fence_open(content)) {
      fence = opened;
      paragraph_open = false;
      return;
    }

    if (is_blockquote_start(content)) {
      feed(blockquote_content(content));
      return;
    }

    if (const auto item = list_item_start(content)) {
      if (!(paragraph_open && is_thematic_break(content))) {
        if (item->empty) {
          paragraph_open = false;
          return;
        }

        feed(list_item_content(content));
        return;
      }
    }

    if (paragraph_open && setext_underline(content) > 0) {
      paragraph_open = false;
      return;
    }

    if (atx_heading_depth(content) > 0 || is_thematic_break(content) || html_block_start(content) != 0) {
      paragraph_open = false;
      return;
    }

    if (!paragraph_open && leading_indent(content).columns >= 4) {
      return;
    }

    paragraph_open = true;
  }
};

class RootParser {
public:
  RootParser(const SourceText& source, const DirectiveSpec& spec, bool nested = false) : source_{source}, spec_{spec}, nested_{nested} {}

  std::vector<Block> run() {
    std::vector<Block> blocks;
    auto line = source_.first_line;
    const auto last = source_.last_line();

    while (line <= last) {
      const auto text = source_.lines[line];

      if (is_blank(text)) {
        ++line;
        continue;
      }

      const auto indent = leading_indent(text);
      Block block;
      block.start_line = line;

      if (indent.columns >= 4) {
        auto end = line;

        for (auto next = line + 1; next <= last; ++next) {
          if (is_blank(source_.lines[next])) {
            continue;
          }

          if (leading_indent(source_.lines[next]).columns < 4) {
            break;
          }

          end = next;
        }

        block.end_line = end;
        blocks.push_back(std::move(block));
        line = end + 1;
        continue;
      }

      if (const auto fence = fence_open(text)) {
        auto end = last;

        for (auto next = line + 1; next <= last; ++next) {
          if (fence_closes(source_.lines[next], *fence)) {
            end = next;
            break;
          }
        }

        block.end_line = end;
        blocks.push_back(std::move(block));
        line = end + 1;
        continue;
      }

      if (const auto depth = atx_heading_depth(text); depth > 0) {
        block.kind = Block::Kind::Heading;
        block.heading_depth = depth;
        block.end_line = line;
        block.lines.push_back(atx_heading_line(line));
        blocks.push_back(std::move(block));
        ++line;
        continue;
      }

      if (is_thematic_break(text)) {
        block.end_line = line;
        blocks.push_back(std::move(block));
        ++line;
        continue;
      }

      if (is_blockquote_start(text)) {
        block.kind = Block::Kind::Blockquote;
        block.end_line = consume_blockquote(line);
        line = block.end_line + 1;
        blocks.push_back(std::move(block));
        continue;
      }

      if (const auto html = html_block_start(text); html != 0) {
        block.end_line = consume_html(line, html);
        line = block.end_line + 1;
        blocks.push_back(std::move(block));
        continue;
      }

      if (list_item_start(text)) {
        block.kind = Block::Kind::List;
        block.end_line = consume_list(line, &block.list_items);
        line = block.end_line + 1;
        blocks.push_back(std::move(block));
        continue;
      }

      if (table_starts_at(source_, line)) {
        block = consume_table(line);
        line = block.end_line + 1;
        blocks.push_back(std::move(block));
        continue;
      }

      block = consume_paragraph(line);
      line = block.end_line + 1;
      blocks.push_back(std::move(block));
    }

    return blocks;
  }

private:
  const SourceText& source_;
  const DirectiveSpec& spec_;
  bool nested_ = false;

  bool trapped_marker(std::size_t line) const {
    return !nested_ && is_container_marker_line(source_.lines[line], spec_);
  }

  std::size_t consume_blockquote(std::size_t line) const {
    ContainerContent content;
    auto end = line;
    const auto last = source_.last_line();

    for (auto next = line; next <= last; ++next) {
      const auto text = source_.lines[next];

      if (is_blockquote_start(text)) {
        content.feed(blockquote_content(text));
        end = next;
        continue;
      }

      if (is_blank(text) || trapped_marker(next) || content.fence || !content.paragraph_open || interrupts_paragraph(text)) {
        break;
      }

      // A lazy continuation line.
      end = next;
    }

    return end;
  }

  std::size_t consume_html(std::size_t line, int type) const {
    const auto last = source_.last_line();

    if (type <= 5) {
      for (auto next = line; next <= last; ++next) {
        if (html_block_ends(source_.lines[next], type)) {
          return next;
        }
      }

      return last;
    }

    auto end = line;

    for (auto next = line + 1; next <= last && !is_blank(source_.lines[next]); ++next) {
      end = next;
    }

    return end;
  }

  std::size_t consume_list(std::size_t line, std::vector<std::pair<std::size_t, std::size_t>>* items) const {
    const auto last = source_.last_line();
    auto item = *list_item_start(source_.lines[line]);
    items->emplace_back(line, item.content_indent);
    const bool ordered = item.ordered;
    const char marker = item.marker;
    std::size_t item_line = line;
    bool item_closed = false;
    bool blank_pending = false;
    ContainerContent content;
    auto end = line;

    if (!item.empty) {
      content.feed(list_item_content(source_.lines[line]));
    }

    for (auto next = line + 1; next <= last; ++next) {
      const auto text = source_.lines[next];

      if (is_blank(text)) {
        // An item may start with at most one blank line.
        if (item.empty && next == item_line + 1) {
          item_closed = true;
        }

        if (content.fence) {
          content.feed("");
          // A blank line keeps a fence open.
          content.paragraph_open = false;
        } else {
          content.paragraph_open = false;
        }

        blank_pending = true;
        continue;
      }

      if (trapped_marker(next)) {
        break;
      }

      const auto indent = leading_indent(text);

      if (!item_closed && indent.columns >= item.content_indent) {
        content.feed(remove_indent(text, item.content_indent));
        end = next;
        blank_pending = false;
        continue;
      }

      if (content.fence) {
        // The fence (and its item) ends at a less indented line.
        content.fence.reset();
        content.paragraph_open = false;
      }

      if (const auto sibling = list_item_start(text);
          sibling && sibling->ordered == ordered && sibling->marker == marker && !is_thematic_break(text)) {
        item = *sibling;
        item_line = next;
        items->emplace_back(next, item.content_indent);
        item_closed = false;
        content = {};

        if (!item.empty) {
          content.feed(list_item_content(text));
        }

        end = next;
        blank_pending = false;
        continue;
      }

      if (!blank_pending && content.paragraph_open && !interrupts_paragraph(text)) {
        end = next;
        continue;
      }

      break;
    }

    return end;
  }

  Block consume_table(std::size_t line) const {
    Block block;
    block.kind = Block::Kind::Table;
    block.start_line = line;
    block.header = read_table_row(source_, line);
    auto end = line + 1;
    const auto last = source_.last_line();

    for (auto next = line + 2; next <= last; ++next) {
      const auto text = source_.lines[next];

      if (starts_other_block(text)) {
        break;
      }

      // A whole-line container marker at column 0 ends the table (trappedMarkers.ts).
      if (trapped_marker(next)) {
        break;
      }

      block.rows.push_back(read_table_row(source_, next));
      end = next;
    }

    block.end_line = end;
    return block;
  }

  // The text of an ATX heading: without its opening and closing # sequences.
  ParagraphLine atx_heading_line(std::size_t line) const {
    const auto text = source_.lines[line];
    std::size_t begin = leading_indent(text).bytes;

    while (begin < text.size() && text[begin] == '#') {
      ++begin;
    }

    while (begin < text.size() && is_space_or_tab(text[begin])) {
      ++begin;
    }

    auto content = trim_spaces(text.substr(begin));
    auto closing = content.size();

    while (closing > 0 && content[closing - 1] == '#') {
      --closing;
    }

    if (closing < content.size() && (closing == 0 || is_space_or_tab(content[closing - 1]))) {
      content = trim_spaces(content.substr(0, closing));
    }

    return {line, source_.line_starts[line] + begin, content};
  }

  ParagraphLine paragraph_line(std::size_t line, bool last) const {
    const auto text = source_.lines[line];
    std::size_t begin = 0;

    while (begin < text.size() && is_space_or_tab(text[begin])) {
      ++begin;
    }

    auto content = text.substr(begin);

    if (last) {
      content = trim_spaces(content);
    }

    return {line, source_.line_starts[line] + begin, content};
  }

  Block consume_paragraph(std::size_t line) const {
    Block block;
    block.kind = Block::Kind::Paragraph;
    block.start_line = line;
    auto end = line;
    const auto last = source_.last_line();

    for (auto next = line + 1; next <= last; ++next) {
      const auto text = source_.lines[next];

      if (is_blank(text)) {
        break;
      }

      if (const auto depth = setext_underline(text); depth > 0) {
        block.kind = Block::Kind::Heading;
        block.heading_depth = depth;
        block.end_line = next;

        for (auto current = line; current < next; ++current) {
          block.lines.push_back(paragraph_line(current, current + 1 == next));
        }

        return block;
      }

      if (table_starts_at(source_, next) || interrupts_paragraph(text)) {
        break;
      }

      end = next;
    }

    block.end_line = end;

    for (auto current = line; current <= end; ++current) {
      block.lines.push_back(paragraph_line(current, current == end));
    }

    return block;
  }
};

// --- Directive lines in paragraphs (lineScanner.ts, remarkDirectiveLines.ts) --

struct PhrasingLine {
  std::optional<std::string> leading_text;
  std::optional<std::size_t> start_line;
  std::optional<std::size_t> end_line;
  bool has_children = false;
};

struct JoinedParagraph {
  std::string text;
  // Offset of each line in `text`, and its source line.
  std::vector<std::size_t> offsets;
  std::vector<std::size_t> source_lines;

  std::size_t line_of(std::size_t offset) const {
    const auto found = std::upper_bound(offsets.begin(), offsets.end(), offset);
    const auto index = static_cast<std::size_t>(std::distance(offsets.begin(), found)) - 1;
    return source_lines[index];
  }
};

JoinedParagraph join_paragraph(const Block& paragraph) {
  JoinedParagraph joined;

  for (const auto& line : paragraph.lines) {
    if (!joined.offsets.empty()) {
      joined.text += '\n';
    }

    joined.offsets.push_back(joined.text.size());
    joined.source_lines.push_back(line.line);
    joined.text += line.content;
  }

  return joined;
}

std::vector<PhrasingLine> split_into_lines(const JoinedParagraph& joined, const std::vector<InlineNode>& nodes) {
  std::vector<PhrasingLine> lines(1);
  const auto note = [](PhrasingLine& line, std::optional<std::size_t> start, std::optional<std::size_t> end) {
    if (!line.has_children) {
      line.start_line = start;
    }

    line.end_line = end;
  };

  for (const auto& node : nodes) {
    const auto start = joined.line_of(node.begin);
    const auto end = joined.line_of(node.end);

    if (node.kind != InlineNode::Kind::Text) {
      note(lines.back(), start, end);
      lines.back().has_children = true;
      continue;
    }

    std::vector<std::string_view> parts;
    std::string_view value = node.value;
    std::size_t from = 0;

    while (true) {
      const auto newline = value.find('\n', from);

      if (newline == std::string_view::npos) {
        parts.push_back(value.substr(from));
        break;
      }

      parts.push_back(value.substr(from, newline - from));
      from = newline + 1;
    }

    // Character references can put newlines into a value that the source
    // does not have; line numbers are unknown then.
    const bool mapped = end - start == parts.size() - 1;

    for (std::size_t index = 0; index < parts.size(); ++index) {
      if (index > 0) {
        lines.emplace_back();
      }

      if (parts[index].empty()) {
        continue;
      }

      auto& line = lines.back();
      const auto source_line = mapped ? std::optional<std::size_t>{start + index} : std::nullopt;

      if (!line.has_children) {
        line.leading_text = std::string{parts[index]};
      }

      note(line, source_line, source_line);
      line.has_children = true;
    }
  }

  return lines;
}

std::optional<std::string> phrasing_line_source(const SourceText& source, const PhrasingLine& line) {
  if (!line.start_line || !line.end_line || *line.end_line < *line.start_line) {
    return std::nullopt;
  }

  std::string out;

  for (auto number = *line.start_line; number <= *line.end_line; ++number) {
    if (number >= source.lines.size()) {
      return std::nullopt;
    }

    if (number != *line.start_line) {
      out += '\n';
    }

    out += source.lines[number];
  }

  return out;
}

struct ScannedLine {
  MarkerKind kind = MarkerKind::None;
  std::size_t start_line = 0;
  std::size_t end_line = 0;
  std::size_t column = 1;
  std::size_t phrasing_end = 0;
  std::string text;
};

std::optional<ScannedLine> scan_directive_line(const SourceText& source, const std::vector<PhrasingLine>& lines, std::size_t index) {
  const auto& line = lines[index];

  if (!line.leading_text || !line.start_line) {
    return std::nullopt;
  }

  const auto leading = marker_kind(*line.leading_text);

  if (leading == MarkerKind::None) {
    return std::nullopt;
  }

  const auto first = phrasing_line_source(source, line);

  if (!first || marker_kind(*first) != leading) {
    return std::nullopt;
  }

  ScannedLine scanned;
  scanned.kind = leading;
  scanned.start_line = *line.start_line;
  scanned.end_line = line.end_line.value_or(*line.start_line);
  scanned.phrasing_end = index;
  const auto first_source_line = source.lines[*line.start_line];
  const auto colon = first_source_line.find(':');
  scanned.column = colon == std::string_view::npos ? 1 : colon + 1;
  std::string text = *first;

  if (has_unclosed_directive_attribute_block(*first)) {
    std::string expanded = *first;

    for (auto next = index + 1; next < lines.size(); ++next) {
      const auto next_source = phrasing_line_source(source, lines[next]);

      if (!next_source) {
        break;
      }

      if (markdown::js_trim(*next_source).starts_with("::")) {
        break;
      }

      expanded += '\n';
      expanded += *next_source;

      if (!has_unclosed_directive_attribute_block(expanded)) {
        text = expanded;
        scanned.phrasing_end = next;
        scanned.end_line = lines[next].end_line.value_or(scanned.end_line);
        break;
      }
    }
  }

  scanned.text = markdown::js_trim(text);
  return scanned;
}

// One item of the root stream: a block, or a layout token.
struct StreamItem {
  std::optional<Block> block;
  std::optional<LayoutToken> token;
  Place place;
  bool leaf_form = false;
  std::size_t marker_start_line = 0;
  std::size_t marker_end_line = 0;
};

// The paragraph made of phrasing lines [first, last] (a split paragraph keeps
// the source lines it was made of).
Block paragraph_fragment(const Block& paragraph, const std::vector<PhrasingLine>& lines, std::size_t first, std::size_t last) {
  Block fragment;
  fragment.kind = Block::Kind::Paragraph;
  const auto start = lines[first].start_line;
  const auto end = lines[last].end_line;

  if (start && end) {
    fragment.start_line = *start;
    fragment.end_line = *end;

    for (const auto& line : paragraph.lines) {
      if (line.line >= *start && line.line <= *end) {
        fragment.lines.push_back(line);
      }
    }
  }

  return fragment;
}

class DirectivePass {
public:
  DirectivePass(const SourceText& source, const DirectiveSpec& spec, const markdown::ReferenceDefinitions& definitions)
    : source_{source}, spec_{spec}, definitions_{definitions} {}

  std::vector<StreamItem> run(std::vector<Block> input) {
    std::vector<StreamItem> out;

    for (std::size_t position = 0; position < input.size(); ++position) {
      auto& node = input[position];

      if (node.kind != Block::Kind::Paragraph) {
        out.push_back({std::move(node)});
        continue;
      }

      const auto* next = position + 1 < input.size() ? &input[position + 1] : nullptr;
      const bool wraps_next = split_paragraph(node, next, out);

      if (wraps_next && next != nullptr) {
        out.push_back({std::move(input[position + 1])});
        StreamItem close;
        close.token = LayoutToken{};
        out.push_back(std::move(close));
        ++position;
      }
    }

    return out;
  }

private:
  const SourceText& source_;
  const DirectiveSpec& spec_;
  const markdown::ReferenceDefinitions& definitions_;

  // Returns whether the last line was a wrapper leaf (the next block goes inside it).
  bool split_paragraph(Block& paragraph, const Block* next, std::vector<StreamItem>& out) {
    const auto joined = join_paragraph(paragraph);
    const auto nodes = markdown::parse_inline(joined.text, {.table_cell = false, .definitions = &definitions_});
    const auto lines = split_into_lines(joined, nodes);
    std::vector<StreamItem> items;
    std::optional<std::size_t> pending_first;
    std::size_t pending_last = 0;
    bool changed = false;
    bool wraps_next = false;

    const auto add_pending = [&](std::size_t first, std::size_t last) {
      if (!pending_first) {
        pending_first = first;
      }

      pending_last = last;
    };

    const auto flush = [&]() {
      if (pending_first) {
        items.push_back({paragraph_fragment(paragraph, lines, *pending_first, pending_last)});
        pending_first.reset();
      }
    };

    const auto emit = [&](StreamItem item) {
      flush();
      items.push_back(std::move(item));
      changed = true;
    };

    for (std::size_t index = 0; index < lines.size(); ++index) {
      const auto scanned = scan_directive_line(source_, lines, index);

      if (!scanned) {
        add_pending(index, index);
        continue;
      }

      const Place place{scanned->start_line, scanned->column};
      const auto text = expand_preset_line(scanned->text, spec_);

      if (scanned->kind == MarkerKind::Container) {
        if (auto token = parse_container_line(text, spec_)) {
          StreamItem item;
          item.token = std::move(token);
          item.place = place;
          item.marker_start_line = scanned->start_line;
          item.marker_end_line = scanned->end_line;
          emit(std::move(item));
          index = scanned->phrasing_end;
        } else {
          add_pending(index, index);
        }

        continue;
      }

      const auto name = leaf_directive_name(text);
      const auto* directive = name ? spec_.find_directive(*name) : nullptr;

      if (!name || directive == nullptr || !directive->leaf || !leaf_line_parses(text, *name)) {
        add_pending(index, index);
        continue;
      }

      if (directive->leaf_wraps_table) {
        if (scanned->phrasing_end != lines.size() - 1 || next == nullptr || next->kind != Block::Kind::Table) {
          add_pending(index, scanned->phrasing_end);
          index = scanned->phrasing_end;
          continue;
        }

        auto token = parse_container_line(to_container_line(text), spec_);

        if (!token || token->action != LayoutToken::Action::Open) {
          add_pending(index, scanned->phrasing_end);
          index = scanned->phrasing_end;
          continue;
        }

        StreamItem item;
        item.token = std::move(token);
        item.place = place;
        item.leaf_form = true;
        item.marker_start_line = scanned->start_line;
        item.marker_end_line = scanned->end_line;
        emit(std::move(item));
        index = scanned->phrasing_end;
        wraps_next = true;
        continue;
      }

      // Another leaf directive (button, badge): a node of its own.
      Block leaf;
      leaf.kind = Block::Kind::Other;
      leaf.start_line = scanned->start_line;
      leaf.end_line = scanned->end_line;
      emit({std::move(leaf)});
      index = scanned->phrasing_end;
    }

    if (!changed) {
      out.push_back({std::move(paragraph)});
      return false;
    }

    flush();

    for (auto& item : items) {
      out.push_back(std::move(item));
    }

    return wraps_next;
  }
};

// --- Container nesting (remarkCompileLayouts.ts) -----------------------------

struct Frame {
  Block* node = nullptr;
  std::string name;
  std::optional<int> parent_heading_depth;
};

std::vector<Block> compile(std::vector<StreamItem> items, const DirectiveSpec& spec) {
  Block root;
  root.kind = Block::Kind::Container;
  // Frames point into the tree; children vectors only grow at the top frame,
  // so pointers to open containers stay valid (each lives in its parent's
  // vector, which is not appended to while the child is open).
  std::vector<Frame> stack{{&root, "root", std::nullopt}};
  std::optional<int> current_heading_depth;

  const auto top = [&]() -> Frame& { return stack.back(); };
  const auto append = [&](Block block) -> Block* {
    top().node->children.push_back(std::move(block));
    return &top().node->children.back();
  };
  const auto is_grid = [&](const std::string& name) {
    const auto* directive = spec.find_directive(name);
    return directive != nullptr && directive->grid;
  };
  const auto nearest = [&](auto predicate) -> long {
    for (auto index = static_cast<long>(stack.size()) - 1; index >= 0; --index) {
      if (predicate(stack[static_cast<std::size_t>(index)])) {
        return index;
      }
    }

    return -1;
  };
  const auto pop_to = [&](long index) {
    while (static_cast<long>(stack.size()) - 1 >= index && stack.size() > 1) {
      stack.pop_back();
    }
  };

  for (auto& item : items) {
    if (item.token) {
      auto& token = *item.token;

      if (token.action == LayoutToken::Action::Open) {
        const auto* directive = spec.find_directive(token.name);
        Block node;
        node.kind = Block::Kind::Container;
        node.name = token.name;
        node.attributes = std::move(token.attributes);
        node.label = token.label;
        node.raw_label = token.raw_label;
        node.place = item.place;
        node.leaf_form = item.leaf_form;
        node.start_line = item.place.line;
        node.marker_start_line = item.marker_start_line;
        node.marker_end_line = item.marker_end_line;

        if (directive != nullptr && directive->grid) {
          // Opening a grid inside a section closes a grid open in that section.
          const auto grid = nearest([&](const Frame& frame) { return is_grid(frame.name); });
          const auto section = nearest([&](const Frame& frame) {
            const auto* info = spec.find_directive(frame.name);
            return info != nullptr && info->section;
          });

          if (grid >= 0 && section >= 0 && grid > section) {
            pop_to(grid);
          }

          const auto parent_depth = current_heading_depth.value_or(1);
          auto* added = append(std::move(node));
          stack.push_back({added, token.name, parent_depth});
          continue;
        }

        auto* added = append(std::move(node));
        stack.push_back({added, token.name, std::nullopt});
        continue;
      }

      if (token.action == LayoutToken::Action::Close) {
        if (stack.size() > 1) {
          stack.pop_back();
        }

        continue;
      }

      if (token.action == LayoutToken::Action::CloseGrid) {
        const auto grid = nearest([&](const Frame& frame) { return is_grid(frame.name); });

        if (grid >= 0) {
          pop_to(grid);
        }

        continue;
      }

      const auto section = nearest([&](const Frame& frame) {
        const auto* info = spec.find_directive(frame.name);
        return info != nullptr && info->section;
      });

      if (section >= 0) {
        pop_to(section);
      }

      continue;
    }

    auto& block = *item.block;

    if (block.kind == Block::Kind::Heading) {
      if (is_grid(top().name) && top().parent_heading_depth && block.heading_depth < *top().parent_heading_depth) {
        if (stack.size() > 1) {
          stack.pop_back();
        }
      }

      current_heading_depth = block.heading_depth;
    }

    append(std::move(block));
  }

  return std::move(root.children);
}

} // namespace

const std::string* Attributes::get(std::string_view key) const {
  const auto found = std::ranges::find_if(items, [&](const auto& item) { return item.first == key; });
  return found == items.end() ? nullptr : &found->second;
}

void Attributes::set(const std::string& key, std::string value) {
  const auto found = std::ranges::find_if(items, [&](const auto& item) { return item.first == key; });

  if (found != items.end()) {
    found->second = std::move(value);
  } else {
    items.emplace_back(key, std::move(value));
  }
}

SourceText index_source(std::string_view text) {
  SourceText source;
  source.text = text;
  source.lines.emplace_back();
  source.line_starts.push_back(0);
  std::size_t start = 0;

  while (true) {
    const auto newline = text.find('\n', start);
    const auto end = newline == std::string_view::npos ? text.size() : newline;
    auto line = text.substr(start, end - start);

    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }

    source.lines.push_back(line);
    source.line_starts.push_back(start);

    if (newline == std::string_view::npos) {
      break;
    }

    start = newline + 1;
  }

  // Frontmatter: a first line `---` (after a byte order mark) up to the next `---`.
  auto first = source.lines[1];

  if (first.starts_with("\xef\xbb\xbf")) {
    first.remove_prefix(3);
  }

  if (first == "---" && source.lines.size() >= 3) {
    for (std::size_t line = 2; line < source.lines.size(); ++line) {
      if (markdown::js_trim(source.lines[line]) == "---") {
        source.first_line = line + 1;
        break;
      }
    }
  }

  return source;
}

std::size_t find_directive_label_end(std::string_view value) {
  int depth = 0;

  for (std::size_t index = 0; index < value.size(); ++index) {
    const char ch = value[index];

    if (ch == '\\') {
      ++index;
      continue;
    }

    if (ch == '[') {
      ++depth;
    } else if (ch == ']') {
      --depth;

      if (depth == 0) {
        return index;
      }
    }
  }

  return std::string_view::npos;
}

bool has_unclosed_directive_attribute_block(std::string_view value) {
  int depth = 0;
  bool escaped = false;
  bool has_brace = false;
  char quote = 0;

  for (const char ch : value) {
    if (escaped) {
      escaped = false;
      continue;
    }

    if (ch == '\\' && quote != 0) {
      escaped = true;
      continue;
    }

    if ((ch == '"' || ch == '\'') && quote == 0) {
      quote = ch;
      continue;
    }

    if (quote != 0 && ch == quote) {
      quote = 0;
      continue;
    }

    if (quote != 0) {
      continue;
    }

    if (ch == '{') {
      has_brace = true;
      ++depth;
    } else if (ch == '}') {
      has_brace = true;
      depth = std::max(0, depth - 1);
    }
  }

  return has_brace && depth > 0;
}

Attributes parse_directive_attributes(std::string_view value) {
  Attributes attributes;
  auto trimmed = markdown::js_trim(value);

  if (trimmed.empty()) {
    return attributes;
  }

  std::string inner;

  if (trimmed.front() == '{' && trimmed.back() == '}' && trimmed.size() >= 2) {
    inner = markdown::js_trim(std::string_view{trimmed}.substr(1, trimmed.size() - 2));
  } else if (trimmed.front() == '{' || trimmed.back() == '}') {
    std::string_view stripped = trimmed;

    if (stripped.starts_with("{")) {
      stripped.remove_prefix(1);
    }

    if (stripped.ends_with("}")) {
      stripped.remove_suffix(1);
    }

    inner = markdown::js_trim(stripped);
  } else {
    inner = trimmed;
  }

  if (inner.empty()) {
    return attributes;
  }

  for (const auto& token : tokenize_attributes(inner)) {
    if (token.size() > 1 && token.front() == '#') {
      attributes.set("id", token.substr(1));
      continue;
    }

    if (token.size() > 1 && token.front() == '.') {
      append_class(attributes, token.substr(1));
      continue;
    }

    const auto equal = token.find('=');

    if (equal == std::string::npos) {
      attributes.set(token, "true");
      continue;
    }

    const auto key = token.substr(0, equal);

    if (key.empty()) {
      continue;
    }

    const auto raw_value = std::string_view{token}.substr(equal + 1);

    if (key == "class") {
      append_class(attributes, strip_quotes(raw_value));
    } else {
      attributes.set(key, strip_quotes(raw_value));
    }
  }

  return attributes;
}

std::optional<ParsedDirectiveLine> parse_directive_line(std::string_view text) {
  const auto trimmed = markdown::js_trim(text);

  if (!trimmed.starts_with(":::")) {
    return std::nullopt;
  }

  std::string_view body = std::string_view{trimmed}.substr(3);

  if (body.empty()) {
    return std::nullopt;
  }

  std::size_t name_end = 0;

  while (name_end < body.size() && is_name_char(body[name_end])) {
    ++name_end;
  }

  if (name_end == 0) {
    return std::nullopt;
  }

  ParsedDirectiveLine parsed;
  parsed.name = std::string{body.substr(0, name_end)};
  const auto after_name = js_trim_start(body.substr(name_end));
  std::string_view rest = after_name;

  if (rest.starts_with("[")) {
    const auto end = find_directive_label_end(rest);

    if (end == std::string_view::npos) {
      return std::nullopt;
    }

    parsed.raw_label = std::string{rest.substr(1, end - 1)};
    parsed.label = markdown::directive_label_to_text(*parsed.raw_label);
    rest = rest.substr(end + 1);
  }

  const auto attributes_text = js_trim_start(rest);

  if (!attributes_text.empty()) {
    parsed.raw_attributes = attributes_text;
    const auto trimmed_attributes = markdown::js_trim(attributes_text);

    if (!trimmed_attributes.empty() && trimmed_attributes.front() != '{') {
      const auto tokens = tokenize_attributes(trimmed_attributes);

      if (!std::ranges::all_of(tokens, [](const std::string& token) { return is_attribute_shorthand(token); })) {
        parsed.unexpected_text = true;
        return parsed;
      }
    }

    parsed.attributes = parse_directive_attributes(attributes_text);
  }

  return parsed;
}

std::optional<LayoutToken> parse_container_line(std::string_view text, const DirectiveSpec& spec) {
  const auto trimmed = markdown::js_trim(text);
  LayoutToken token;

  if (trimmed == ":::") {
    token.action = LayoutToken::Action::Close;
    return token;
  }

  if (trimmed == ":::end" || trimmed == ":::endsection") {
    token.action = LayoutToken::Action::CloseSection;
    return token;
  }

  if (trimmed == ":::endcol") {
    token.action = LayoutToken::Action::CloseGrid;
    return token;
  }

  auto parsed = parse_directive_line(trimmed);

  if (!parsed || parsed->unexpected_text) {
    return std::nullopt;
  }

  const auto* directive = spec.find_directive(parsed->name);

  if (directive == nullptr || !directive->container) {
    return std::nullopt;
  }

  if (!directive->supports_attributes && parsed->raw_attributes) {
    return std::nullopt;
  }

  const auto open = ":::" + parsed->name;
  const bool exact = trimmed == open;
  const bool attributed = directive->supports_attributes
    && (trimmed.starts_with(open + " ") || trimmed.starts_with(open + "[") || trimmed.starts_with(open + "{"));

  if (!exact && !attributed) {
    return std::nullopt;
  }

  token.action = LayoutToken::Action::Open;
  token.name = std::move(parsed->name);
  token.attributes = std::move(parsed->attributes);
  token.label = std::move(parsed->label);
  token.raw_label = std::move(parsed->raw_label);
  return token;
}

std::string expand_preset_line(std::string_view text, const DirectiveSpec& spec) {
  if (spec.presets.empty()) {
    return std::string{text};
  }

  // /^(\s*)(:{2,3})([\w-]+)/
  std::size_t at = 0;

  while (at < text.size()) {
    std::size_t length = 0;

    if (!is_js_whitespace_at(text, at, length)) {
      break;
    }

    at += length;
  }

  const auto indent = text.substr(0, at);
  std::size_t colons = 0;

  while (at + colons < text.size() && text[at + colons] == ':' && colons < 3) {
    ++colons;
  }

  if (colons < 2) {
    return std::string{text};
  }

  const auto name_start = at + colons;
  auto name_end = name_start;

  while (name_end < text.size() && is_name_char(text[name_end])) {
    ++name_end;
  }

  if (name_end == name_start) {
    return std::string{text};
  }

  const auto name = std::string{text.substr(name_start, name_end - name_start)};
  const auto* preset = spec.find_preset(name);

  if (preset == nullptr) {
    return std::string{text};
  }

  const auto after = text.substr(name_end);

  if (!after.empty()) {
    std::size_t length = 0;

    if (!is_js_whitespace_at(after, 0, length) && after.front() != '[' && after.front() != '{') {
      return std::string{text};
    }
  }

  const auto head = std::string{indent} + std::string(colons, ':') + preset->use;
  std::string_view rest = after;
  std::string label;

  if (rest.starts_with("[")) {
    const auto end = find_directive_label_end(rest);

    if (end == std::string_view::npos) {
      return head + std::string{rest};
    }

    label = std::string{rest.substr(0, end + 1)};
    rest = rest.substr(end + 1);
  }

  if (preset->attributes.empty()) {
    return head + label + std::string{rest};
  }

  const auto trimmed = js_trim_start(rest);

  if (trimmed.starts_with("{")) {
    const auto spacing = rest.substr(0, rest.size() - trimmed.size());
    return head + label + std::string{spacing} + "{" + preset->attributes + " " + trimmed.substr(1);
  }

  if (trimmed.empty()) {
    return head + label + "{" + preset->attributes + "}";
  }

  return head + label + " " + preset->attributes + " " + trimmed;
}

std::vector<Block> parse_blocks(const SourceText& source, const DirectiveSpec& spec, bool nested) {
  return RootParser{source, spec, nested}.run();
}

std::size_t document_offset(const SourceText& source, const std::vector<std::size_t>& document_line_starts, std::size_t offset) {
  if (source.document_line.empty()) {
    return offset;
  }

  const auto found = std::upper_bound(source.line_starts.begin() + 1, source.line_starts.end(), offset);
  const auto line = static_cast<std::size_t>(std::distance(source.line_starts.begin(), found)) - 1;
  return document_line_starts[source.document_line[line]] + source.document_shift[line] + (offset - source.line_starts[line]);
}

std::vector<std::unique_ptr<NestedDocument>> container_documents(const SourceText& source, const Block& block) {
  std::vector<std::unique_ptr<NestedDocument>> documents;
  const auto make = [&](std::size_t first, std::size_t last, const auto& content_of) {
    auto document = std::make_unique<NestedDocument>();
    std::vector<std::size_t> lines;
    std::vector<std::size_t> shifts;

    for (auto line = first; line <= last; ++line) {
      const auto text = source.lines[line];
      const auto content = content_of(line, text);
      const auto removed = text.size() - content.size();

      if (line != first) {
        document->text += '\n';
      }

      document->text += content;
      lines.push_back(source.document_line.empty() ? line : source.document_line[line]);
      shifts.push_back((source.document_line.empty() ? 0 : source.document_shift[line]) + removed);
    }

    document->source = index_source(document->text);
    document->source.first_line = 1;
    document->source.document_line = {0};
    document->source.document_shift = {0};
    document->source.document_line.insert(document->source.document_line.end(), lines.begin(), lines.end());
    document->source.document_shift.insert(document->source.document_shift.end(), shifts.begin(), shifts.end());
    documents.push_back(std::move(document));
  };
  const auto lazy = [](std::string_view text) {
    std::size_t begin = 0;

    while (begin < text.size() && is_space_or_tab(text[begin])) {
      ++begin;
    }

    return text.substr(begin);
  };

  if (block.kind == Block::Kind::Blockquote) {
    make(block.start_line, block.end_line, [&](std::size_t, std::string_view text) {
      return is_blockquote_start(text) ? blockquote_content(text) : lazy(text);
    });
  } else if (block.kind == Block::Kind::List) {
    for (std::size_t index = 0; index < block.list_items.size(); ++index) {
      const auto [first, content_indent] = block.list_items[index];
      const auto last = index + 1 < block.list_items.size() ? block.list_items[index + 1].first - 1 : block.end_line;

      make(first, last, [&, first = first, content_indent = content_indent](std::size_t line, std::string_view text) {
        if (line == first) {
          return list_item_content(text);
        }

        if (is_blank(text)) {
          return text.substr(text.size());
        }

        return leading_indent(text).columns >= content_indent ? remove_indent(text, content_indent) : lazy(text);
      });
    }
  }

  return documents;
}

std::vector<Block> parse_document(const SourceText& source, const DirectiveSpec& spec, const markdown::ReferenceDefinitions& definitions) {
  auto blocks = RootParser{source, spec}.run();
  auto items = DirectivePass{source, spec, definitions}.run(std::move(blocks));
  return compile(std::move(items), spec);
}

} // namespace pmdocs::docs
