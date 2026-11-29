// Inline directives, ported from payload-markdown's src/directives/inline/scan.ts
// (see inline_directives.hpp). Recognition is decided on the source: each text
// node holding a candidate is mapped back to the source byte by byte, so an
// escape (`\:kbd[x]`), a character reference or a soft line break never forms
// a marker.

#include "pmdocs/inline_directives.hpp"

#include "pmdocs/docs_blocks.hpp"
#include "pmdocs/docs_table.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <utility>

namespace pmdocs::docs {
namespace {

using markdown::InlineNode;
using Kind = InlineNode::Kind;

struct Role {
  std::string_view name;
  std::vector<std::string_view> attributes;
  // required, optional or blank.
  std::string_view empty_label;
};

const std::array<Role, 5> kRoles = {{
  {"kbd", {}, "required"},
  {"since", {}, "required"},
  {"deprecated", {}, "optional"},
  {"ref", {"to"}, "required"},
  {"fact", {"id", "field"}, "blank"},
}};

const Role* find_role(std::string_view name) {
  const auto found = std::ranges::find_if(kRoles, [&](const Role& role) { return role.name == name; });
  return found == kRoles.end() ? nullptr : &*found;
}

struct TextMap {
  std::vector<std::size_t> starts;
  std::vector<std::size_t> ends;
  std::vector<bool> literal;
};

bool is_space_or_tab(char ch) {
  return ch == ' ' || ch == '\t';
}

// Maps a text node's value onto the source (TS walkSegment / mapPositionedText).
std::optional<TextMap> map_text(const InlineNode& node, std::string_view source) {
  const auto& value = node.value;
  TextMap map;
  map.starts.resize(value.size());
  map.ends.resize(value.size());
  map.literal.resize(value.size());

  if (node.end <= source.size() && node.begin <= node.end && source.substr(node.begin, node.end - node.begin) == value) {
    for (std::size_t v = 0; v < value.size(); ++v) {
      map.starts[v] = node.begin + v;
      map.ends[v] = node.begin + v + 1;
      map.literal[v] = value[v] != '\n' && value[v] != '\r';
    }

    return map;
  }

  std::size_t s = node.begin;
  const auto end = std::min(node.end, source.size());
  std::size_t v = 0;

  while (v < value.size()) {
    if (value[v] == '\n') {
      // A soft line break: trailing and leading whitespace around it are not in the value.
      while (s < end && is_space_or_tab(source[s])) {
        ++s;
      }

      if (s >= end || source[s] != '\n') {
        return std::nullopt;
      }

      map.starts[v] = s;
      map.ends[v] = s + 1;
      map.literal[v] = false;
      ++s;
      ++v;

      while (s < end && is_space_or_tab(source[s])) {
        ++s;
      }

      continue;
    }

    if (s >= end) {
      return std::nullopt;
    }

    const char ch = source[s];

    if (ch == '\\' && s + 1 < end && markdown::is_ascii_punctuation(static_cast<unsigned char>(source[s + 1])) && value[v] == source[s + 1]) {
      map.starts[v] = s;
      map.ends[v] = s + 2;
      map.literal[v] = false;
      s += 2;
      ++v;
      continue;
    }

    if (ch == '&') {
      const auto semicolon = source.find(';', s + 1);

      if (semicolon != std::string_view::npos && semicolon < end && semicolon - s <= 40) {
        std::string decoded;

        if (markdown::decode_character_reference(source.substr(s + 1, semicolon - s - 1), decoded) && !decoded.empty()
            && value.compare(v, decoded.size(), decoded) == 0) {
          for (std::size_t index = 0; index < decoded.size(); ++index) {
            map.starts[v + index] = s;
            map.ends[v + index] = semicolon + 1;
            map.literal[v + index] = false;
          }

          v += decoded.size();
          s = semicolon + 1;
          continue;
        }
      }
    }

    if (ch != value[v]) {
      return std::nullopt;
    }

    map.starts[v] = s;
    map.ends[v] = s + 1;
    map.literal[v] = true;
    ++s;
    ++v;
  }

  return map;
}

bool is_atomic(Kind kind) {
  return kind == Kind::Break || kind == Kind::FootnoteReference || kind == Kind::Html || kind == Kind::Image
    || kind == Kind::Code || kind == Kind::Directive;
}

InlineNode text_piece(const InlineNode& node, const TextMap& map, std::size_t from, std::size_t to) {
  InlineNode piece;
  piece.kind = Kind::Text;
  piece.value = node.value.substr(from, to - from);
  piece.begin = map.starts[from];
  piece.end = map.ends[to - 1];
  return piece;
}

std::string quote(std::string_view value) {
  return "\"" + std::string{value.substr(0, 60)} + (value.size() > 60 ? "\xe2\x80\xa6" : "") + "\"";
}

bool is_field_name(std::string_view value) {
  // /^[A-Z0-9][\w.-]*$/i
  if (value.empty() || std::isalnum(static_cast<unsigned char>(value.front())) == 0) {
    return false;
  }

  return std::ranges::all_of(value, [](char ch) {
    return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_' || ch == '.' || ch == '-';
  });
}

std::size_t find_attribute_block_end(std::string_view source, std::size_t open, std::size_t limit) {
  int depth = 0;
  bool escaped = false;
  char quote_char = 0;

  for (auto offset = open; offset < limit && offset < source.size(); ++offset) {
    const char ch = source[offset];

    if (escaped) {
      escaped = false;
      continue;
    }

    if (ch == '\\' && quote_char != 0) {
      escaped = true;
      continue;
    }

    if ((ch == '"' || ch == '\'') && quote_char == 0) {
      quote_char = ch;
      continue;
    }

    if (quote_char != 0 && ch == quote_char) {
      quote_char = 0;
      continue;
    }

    if (quote_char != 0) {
      continue;
    }

    if (ch == '{') {
      ++depth;
    } else if (ch == '}' && --depth == 0) {
      return offset;
    }
  }

  return std::string_view::npos;
}

class Scanner {
public:
  explicit Scanner(const InlineScanContext& context) : context_{context} {}

  InlineScanResult result;

  void scan_parent(std::vector<InlineNode>& children, std::size_t parent_end) {
    std::size_t child = 0;

    while (child < children.size()) {
      auto& node = children[child];

      if (node.kind == Kind::Text) {
        child = node.value.find(':') == std::string::npos ? child + 1 : scan_text(children, child, parent_end);
        continue;
      }

      const bool autolink = node.kind == Kind::Link && (node.begin >= context_.source.size() || context_.source[node.begin] != '[');

      if (!node.children.empty() && !is_atomic(node.kind) && !autolink) {
        scan_parent(node.children, node.end);
      }

      ++child;
    }
  }

private:
  const InlineScanContext& context_;

  enum class EndKind { End, Crosses, Skip, Unclosed };

  struct LabelEnd {
    EndKind kind = EndKind::Unclosed;
    std::size_t child = 0;
    std::size_t index = 0;
  };

  bool directive_line(std::size_t offset) const {
    return context_.directive_line && context_.directive_line(offset);
  }

  // countNestedBrackets: the depth after the node, or Crosses / Skip.
  std::pair<EndKind, int> count_nested(const InlineNode& node, int depth) const {
    if (is_atomic(node.kind)) {
      return {EndKind::End, depth};
    }

    if (node.kind == Kind::Text) {
      const auto map = map_text(node, context_.source);

      if (!map) {
        return {EndKind::Skip, depth};
      }

      for (std::size_t v = 0; v < node.value.size(); ++v) {
        if (!map->literal[v]) {
          continue;
        }

        if (node.value[v] == '[') {
          ++depth;
        } else if (node.value[v] == ']' && --depth == 0) {
          return {EndKind::Crosses, depth};
        }
      }

      return {EndKind::End, depth};
    }

    for (const auto& child : node.children) {
      const auto [kind, next] = count_nested(child, depth);

      if (kind != EndKind::End) {
        return {kind, next};
      }

      depth = next;
    }

    return {EndKind::End, depth};
  }

  LabelEnd find_label_end(const std::vector<InlineNode>& children, std::size_t child, std::size_t from) const {
    int depth = 1;

    for (auto position = child; position < children.size(); ++position) {
      const auto& node = children[position];

      if (node.kind == Kind::Text) {
        const auto map = map_text(node, context_.source);

        if (!map) {
          return {EndKind::Skip};
        }

        for (auto v = position == child ? from : 0; v < node.value.size(); ++v) {
          const char ch = node.value[v];

          // A label never runs onto a block directive marker line.
          if (ch == '\n' && directive_line(map->starts[v] + 1)) {
            return {EndKind::Unclosed};
          }

          if (!map->literal[v]) {
            continue;
          }

          if (ch == '[') {
            ++depth;
          } else if (ch == ']' && --depth == 0) {
            return {EndKind::End, position, v};
          }
        }

        continue;
      }

      const auto [kind, next] = count_nested(node, depth);

      if (kind != EndKind::End) {
        return {kind};
      }

      depth = next;
    }

    return {EndKind::Unclosed};
  }

  void report(std::string code, std::string message, std::size_t offset, bool info = false) {
    result.reports.push_back({std::move(code), std::move(message), offset, info});
  }

  bool is_candidate(const TextMap& map, std::size_t at, std::size_t length) const {
    const auto start = map.starts[at];

    for (std::size_t offset = 0; offset < length; ++offset) {
      if (!map.literal[at + offset] || map.starts[at + offset] != start + offset) {
        return false;
      }
    }

    if (start > 0) {
      const char before = context_.source[start - 1];

      if (std::isalnum(static_cast<unsigned char>(before)) != 0 || before == '_' || before == ':') {
        return false;
      }
    }

    return !directive_line(start);
  }

  std::size_t scan_text(std::vector<InlineNode>& children, std::size_t child, std::size_t parent_end) {
    std::size_t search = 0;

    while (true) {
      const auto& value = children[child].value;
      const auto colon = value.find(':', search);

      if (colon == std::string::npos) {
        return child + 1;
      }

      std::size_t name_end = colon + 1;

      while (name_end < value.size() && std::isalpha(static_cast<unsigned char>(value[name_end])) != 0) {
        ++name_end;
      }

      const auto name = value.substr(colon + 1, name_end - colon - 1);
      const auto* role = find_role(name);

      if (role == nullptr || name_end >= value.size() || value[name_end] != '[') {
        search = colon + 1;
        continue;
      }

      const auto map = map_text(children[child], context_.source);

      if (!map) {
        return child + 1;
      }

      if (!is_candidate(*map, colon, name.size() + 2)) {
        search = colon + 1;
        continue;
      }

      if (const auto next = read_candidate(children, child, colon, *role, parent_end)) {
        return *next;
      }

      search = colon + 1;
    }
  }

  std::optional<std::size_t> read_candidate(std::vector<InlineNode>& children, std::size_t child, std::size_t at, const Role& role, std::size_t parent_end) {
    const auto node = children[child];
    const auto map = *map_text(node, context_.source);
    const auto open = at + role.name.size() + 2;
    const auto colon = map.starts[at];
    const auto label_end = find_label_end(children, child, open);
    const std::string role_name{role.name};

    if (label_end.kind == EndKind::Skip) {
      return std::nullopt;
    }

    if (label_end.kind != EndKind::End) {
      report("malformed-inline-directive",
        label_end.kind == EndKind::Crosses
          ? "Inline directive \":" + role_name + "\" closes its [label] or {\xe2\x80\xa6} inside other inline Markdown (emphasis, a link, \xe2\x80\xa6); it is rendered as text."
          : "Inline directive \":" + role_name + "[\" has no closing \"]\"; it is rendered as text.",
        colon);
      return std::nullopt;
    }

    const auto close_node = children[label_end.child];
    const auto close_map = *map_text(close_node, context_.source);
    std::size_t after_child = label_end.child;
    std::size_t after_index = label_end.index + 1;
    std::string raw_attributes;

    if (after_index < close_node.value.size() && close_node.value[after_index] == '{' && close_map.literal[after_index]) {
      const auto brace = close_map.starts[after_index];
      const auto newline = context_.source.find('\n', brace);
      const auto line_end = newline == std::string_view::npos ? context_.source.size() : newline;
      const auto close = find_attribute_block_end(context_.source, brace, std::min(line_end, parent_end));
      std::optional<std::pair<std::size_t, std::size_t>> found;
      bool crosses = close == std::string_view::npos;

      for (auto position = label_end.child; !crosses && !found && position < children.size(); ++position) {
        const auto& candidate = children[position];

        if (candidate.kind == Kind::Text) {
          const auto candidate_map = map_text(candidate, context_.source);

          if (!candidate_map) {
            crosses = true;
            break;
          }

          for (std::size_t v = 0; v < candidate.value.size(); ++v) {
            if (candidate_map->starts[v] == close && candidate_map->literal[v] && candidate.value[v] == '}') {
              found = std::make_pair(position, v);
              break;
            }
          }

          if (!found && !candidate.value.empty() && candidate_map->starts[candidate.value.size() - 1] > close) {
            crosses = true;
          }

          continue;
        }

        if (candidate.end > close) {
          crosses = true;
        }
      }

      if (!found) {
        report("malformed-inline-directive",
          close == std::string_view::npos
            ? "Inline directive \":" + role_name + "\" has a {\xe2\x80\xa6} block that does not close on its line; it is rendered as text."
            : "Inline directive \":" + role_name + "\" closes its [label] or {\xe2\x80\xa6} inside other inline Markdown (emphasis, a link, \xe2\x80\xa6); it is rendered as text.",
          colon);
        return std::nullopt;
      }

      raw_attributes = std::string{context_.source.substr(brace, close + 1 - brace)};
      after_child = found->first;
      after_index = found->second + 1;
    }

    const auto after_node = children[after_child];
    const auto after_map = *map_text(after_node, context_.source);
    const auto end = after_index < after_node.value.size() ? after_map.starts[after_index] : after_map.ends[after_index - 1];

    std::vector<InlineNode> label;

    if (label_end.child == child) {
      if (open < label_end.index) {
        label.push_back(text_piece(node, map, open, label_end.index));
      }
    } else {
      if (open < node.value.size()) {
        label.push_back(text_piece(node, map, open, node.value.size()));
      }

      for (auto position = child + 1; position < label_end.child; ++position) {
        label.push_back(children[position]);
      }

      if (label_end.index > 0) {
        label.push_back(text_piece(close_node, close_map, 0, label_end.index));
      }
    }

    if (markdown::phrasing_to_comparable(label).empty() && role.empty_label == "required") {
      report("empty-inline-label", "\":" + role_name + "[]\" needs a label; it is rendered as text.", colon);
      return std::nullopt;
    }

    const auto attributes = parse_directive_attributes(raw_attributes);
    const auto record_index = result.records.size();
    InlineDirectiveRecord record;
    record.role = role_name;
    record.attributes = attributes.items;
    record.offset = colon;
    record.end = end;
    record.label_begin = map.starts[open - 1] + 1;
    record.label_end = close_map.starts[label_end.index];
    record.label_is_code = label.size() == 1 && label.front().kind == Kind::Code;
    result.records.push_back(record);

    for (const auto& [key, value] : attributes.items) {
      (void)value;

      if (std::ranges::find(role.attributes, key) == role.attributes.end()) {
        report("unknown-inline-attribute", "Unknown attribute \"" + key + "\" on \":" + role_name + "\".", colon);
      }
    }

    InlineNode directive;
    directive.kind = Kind::Directive;
    directive.name = role_name;
    directive.attributes = attributes.items;
    directive.children = std::move(label);
    directive.begin = colon;
    directive.end = end;

    std::vector<InlineNode> replacement;

    if (at > 0) {
      replacement.push_back(text_piece(node, map, 0, at));
    }

    const auto directive_position = replacement.size();
    replacement.push_back(std::move(directive));

    if (after_index < after_node.value.size()) {
      replacement.push_back(text_piece(after_node, after_map, after_index, after_node.value.size()));
    }

    children.erase(children.begin() + static_cast<std::ptrdiff_t>(child), children.begin() + static_cast<std::ptrdiff_t>(after_child) + 1);
    children.insert(children.begin() + static_cast<std::ptrdiff_t>(child), replacement.begin(), replacement.end());

    auto& inserted = children[child + directive_position];
    // Roles nested in the label are directives too (`:ref[:kbd[x]]`).
    scan_parent(inserted.children, inserted.end);

    auto& stored = result.records[record_index];
    stored.label_text = markdown::phrasing_to_comparable(inserted.children);

    if (role.name == "fact") {
      InlineFactBinding binding;
      const auto get = [&](std::string_view key) -> std::optional<std::string> {
        for (const auto& [name, value] : stored.attributes) {
          if (name == key) {
            return markdown::js_trim(value);
          }
        }

        return std::nullopt;
      };
      const auto id = get("id");
      const auto field = get("field");
      bool valid = true;

      if (!id || id->empty()) {
        valid = false;
        report("invalid-binding", "Invalid binding: \":fact\" needs id=\"<source>:<id>\".", colon);
      } else if (!is_full_fact_id(*id)) {
        valid = false;
        report("invalid-binding", "Invalid binding: \":fact\" id " + quote(*id) + " must be a full fact id \"<source>:<id>\".", colon);
      }

      if (field && !is_field_name(*field)) {
        valid = false;
        report("invalid-binding", "Invalid binding: \":fact\" field " + quote(*field) + " must be a field name (a letter or digit, then letters, digits, \"_\", \".\" or \"-\").", colon);
      }

      binding.blank = stored.label_text.empty();

      if (valid && binding.blank) {
        report("blank-fact", "\":fact\" " + quote(*id) + " is blank; pmdocs facts fill writes it.", colon, true);
      }

      binding.field = field && is_field_name(*field) ? *field : "value";

      if (valid) {
        binding.id = *id;
      }

      stored.fact = binding;
    }

    return child + directive_position + 1;
  }
};

} // namespace

bool is_inline_role(std::string_view name) {
  return find_role(name) != nullptr;
}

bool is_directive_marker_line(std::string_view line) {
  // /^(?:\s*(?:[>\-+*]|\d{1,9}[.)])(?=\s|$))*\s*/ removed, then startsWith("::").
  std::size_t at = 0;

  while (true) {
    auto probe = at;

    while (probe < line.size() && (line[probe] == ' ' || line[probe] == '\t')) {
      ++probe;
    }

    auto marker_end = probe;

    if (probe < line.size() && (line[probe] == '>' || line[probe] == '-' || line[probe] == '+' || line[probe] == '*')) {
      marker_end = probe + 1;
    } else {
      auto digits = probe;

      while (digits < line.size() && digits - probe < 9 && std::isdigit(static_cast<unsigned char>(line[digits])) != 0) {
        ++digits;
      }

      if (digits > probe && digits < line.size() && (line[digits] == '.' || line[digits] == ')')) {
        marker_end = digits + 1;
      }
    }

    if (marker_end == probe || (marker_end < line.size() && line[marker_end] != ' ' && line[marker_end] != '\t')) {
      at = probe;
      break;
    }

    at = marker_end;
  }

  return line.substr(at).starts_with("::");
}

InlineScanResult transform_inline_directives(std::vector<InlineNode>& nodes, const InlineScanContext& context) {
  if (context.source.find(':') == std::string_view::npos) {
    return {};
  }

  Scanner scanner{context};
  scanner.scan_parent(nodes, context.source.size());
  return std::move(scanner.result);
}

} // namespace pmdocs::docs
