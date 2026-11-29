// The reference-entry model of payload-markdown, ported from
// src/directives/docs/model.ts, binding.ts and kinds.ts (payload-markdown
// 1.9.1), fed by the line-oriented reader in docs_blocks.cpp instead of mdast.

#include "pmdocs/docs_table.hpp"

#include "pmdocs/docs_blocks.hpp"
#include "pmdocs/inline_directives.hpp"
#include "pmdocs/markdown_inline.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <map>
#include <set>
#include <utility>

namespace pmdocs::docs {
namespace {

using markdown::collapse_whitespace;

constexpr std::size_t kMaxDepth = 16;
constexpr char kPathSeparator = '\0';

std::string quote(std::string_view value) {
  // model.ts quote(): at most 60 UTF-16 units; close enough with code points.
  std::string out = "\"";
  std::size_t count = 0;
  std::size_t offset = 0;

  while (offset < value.size()) {
    std::size_t length = 0;
    markdown::decode_utf8_at(value, offset, length);

    if (count == 60) {
      out += "\xe2\x80\xa6";
      break;
    }

    out.append(value.substr(offset, length));
    offset += length;
    ++count;
  }

  out += '"';
  return out;
}

std::string lower_ascii(std::string_view value) {
  std::string out{value};
  std::ranges::transform(out, out.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return out;
}

std::string normalize_header(std::string_view text) {
  // kinds.ts normalizeHeader: trim, collapse whitespace, lowercase.
  return lower_ascii(collapse_whitespace(text));
}

// model.ts slugPart and the slug in mapHeaderToField.
std::string slug_part(std::string_view value) {
  std::string lowered = lower_ascii(markdown::js_trim(value));
  std::string out;
  bool dash = false;

  for (const char ch : lowered) {
    if (ch == '\'' || ch == '"') {
      continue;
    }

    if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
      if (dash && !out.empty()) {
        out += '-';
      }

      dash = false;
      out += ch;
    } else {
      dash = true;
    }
  }

  return out;
}

std::string capitalise(std::string_view key) {
  std::string words;

  for (const char ch : key) {
    words += ch == '-' || ch == '_' ? ' ' : ch;
  }

  const auto trimmed = markdown::js_trim(words);

  if (trimmed.empty()) {
    return std::string{key};
  }

  std::string out = trimmed;
  out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
  return out;
}

std::vector<std::string> split_binding_list(std::string_view value) {
  std::vector<std::string> items;
  std::size_t start = 0;

  while (true) {
    const auto comma = value.find(',', start);
    items.push_back(markdown::js_trim(value.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start)));

    if (comma == std::string_view::npos) {
      break;
    }

    start = comma + 1;
  }

  return items;
}

std::optional<KeepItem> parse_keep_item(std::string_view item) {
  const auto index = item.rfind(':');

  if (index == std::string_view::npos || index == 0 || index == item.size() - 1) {
    return std::nullopt;
  }

  auto row = markdown::js_trim(item.substr(0, index));
  auto field = markdown::js_trim(item.substr(index + 1));

  if (row.empty() || field.empty()) {
    return std::nullopt;
  }

  return KeepItem{std::move(field), std::move(row)};
}

// FACT_SOURCE_PATTERN: [A-Za-z0-9][\w.-]*
std::size_t source_prefix_length(std::string_view value) {
  if (value.empty() || std::isalnum(static_cast<unsigned char>(value.front())) == 0) {
    return 0;
  }

  std::size_t index = 1;

  while (index < value.size()) {
    const auto ch = static_cast<unsigned char>(value[index]);

    if (std::isalnum(ch) == 0 && ch != '_' && ch != '.' && ch != '-') {
      break;
    }

    ++index;
  }

  return index;
}

bool is_non_space(std::string_view value, std::size_t offset) {
  std::size_t length = 0;
  const auto code_point = markdown::decode_utf8_at(value, offset, length);
  return !markdown::is_unicode_whitespace(code_point);
}

bool is_non_space_before(std::string_view value, std::size_t end) {
  const auto code_point = markdown::decode_utf8_before(value, end);
  return !markdown::is_unicode_whitespace(code_point);
}

struct FactReference {
  bool ok = false;
  std::string id;
  std::string error;
};

FactReference resolve_fact_reference(std::string_view value, const std::optional<std::string>& from, const std::optional<std::string>& separator) {
  const auto trimmed = markdown::js_trim(value);

  if (trimmed.empty()) {
    return {false, "", "is empty"};
  }

  if (trimmed.find(':') != std::string::npos) {
    if (is_full_fact_id(trimmed)) {
      return {true, trimmed, ""};
    }

    return {false, "", "must be \"<source>:<id>\" or an id relative to the table's from"};
  }

  if (!from || !is_valid_from(*from)) {
    return {false, "", "is relative but the table has no valid from"};
  }

  return {true, join_fact_id(*from, trimmed, separator), ""};
}

const std::string* attribute(const Attributes& attributes, std::string_view name) {
  return attributes.get(name);
}

DocsReport invalid_binding(const std::string& message, const std::optional<Place>& place) {
  return {"invalid-binding", "Invalid binding: " + message, place, false};
}

// model.ts sanitizeIdOverride / readIdOverride.
std::optional<std::string> read_id_override(const std::string* value, std::string_view directive, const std::optional<Place>& place, std::vector<DocsReport>& diagnostics) {
  if (value == nullptr) {
    return std::nullopt;
  }

  const auto authored = markdown::js_trim(*value);

  if (authored.empty()) {
    return std::nullopt;
  }

  const auto slug = slug_part(authored);

  if (slug.empty()) {
    diagnostics.push_back({"invalid-id", "The id " + quote(authored) + " on \"" + std::string{directive} + "\" has no letters or digits; a generated id is used.", place, false});
    return std::nullopt;
  }

  const auto id = slug.front() >= 'a' && slug.front() <= 'z' ? slug : "id-" + slug;

  if (id != authored) {
    diagnostics.push_back({"invalid-id", "The id " + quote(authored) + " on \"" + std::string{directive} + "\" is used as \"" + id + "\": ids are lowercase letters, digits and \"-\", starting with a letter.", place, false});
  }

  return id;
}

bool is_one_edit_away(std::string_view left, std::string_view right) {
  if (left == right || (left.size() > right.size() ? left.size() - right.size() : right.size() - left.size()) > 1) {
    return false;
  }

  std::vector<std::size_t> previous2;
  std::vector<std::size_t> previous(right.size() + 1);

  for (std::size_t index = 0; index <= right.size(); ++index) {
    previous[index] = index;
  }

  for (std::size_t i = 1; i <= left.size(); ++i) {
    std::vector<std::size_t> current{i};

    for (std::size_t j = 1; j <= right.size(); ++j) {
      const std::size_t cost = left[i - 1] == right[j - 1] ? 0 : 1;
      auto value = std::min({previous[j] + 1, current[j - 1] + 1, previous[j - 1] + cost});

      if (i > 1 && j > 1 && left[i - 1] == right[j - 2] && left[i - 2] == right[j - 1]) {
        value = std::min(value, previous2[j - 2] + 1);
      }

      current.push_back(value);
    }

    previous2 = previous;
    previous = current;
  }

  return previous[right.size()] == 1;
}

class ModelContext {
public:
  explicit ModelContext(const DirectiveSpec& spec) : spec_{spec} {
    for (const auto& name : spec.entry_reserved_attributes) {
      reserved_.insert(name);
    }
  }

  bool reserved(std::string_view key) const {
    return reserved_.contains(std::string{key});
  }

  const DirectiveSpec& spec() const {
    return spec_;
  }

private:
  const DirectiveSpec& spec_;
  std::set<std::string> reserved_;
};

std::vector<std::string> kind_names(const DirectiveSpec& spec) {
  std::vector<std::string> names;

  for (const auto& kind : spec.kinds) {
    names.push_back(kind.name);
  }

  return names;
}

std::string join(const std::vector<std::string>& items, std::string_view separator) {
  std::string out;

  for (std::size_t index = 0; index < items.size(); ++index) {
    if (index > 0) {
      out += separator;
    }

    out += items[index];
  }

  return out;
}

std::vector<DocsReport> entry_attribute_typos(const DocsSourceEntry& entry, const DocsKind& kind, const ModelContext& context) {
  std::vector<DocsReport> reports;
  static const std::vector<std::string> targets = {"kind", "fact", "open", "theme", "palette"};

  for (const auto& [key, value] : entry.attributes.items) {
    (void)value;

    if (context.reserved(key) || key == "summary" || kind.has_field(key)) {
      continue;
    }

    const auto target = std::ranges::find_if(targets, [&](const std::string& name) { return is_one_edit_away(key, name); });

    if (target != targets.end()) {
      reports.push_back({"entry-attribute-typo", "Entry " + quote(entry.name) + " has \"" + key + "\", which is rendered as a field. Did you mean \"" + *target + "\"?", entry.place, true});
    }
  }

  return reports;
}

DocsField make_field(DocsField::Origin origin, std::string raw, std::string text) {
  DocsField field;
  field.origin = origin;
  field.raw = std::move(raw);
  field.text = std::move(text);
  return field;
}

void set_field(DocsFields& fields, const std::string& key, DocsField field) {
  const auto found = std::ranges::find_if(fields, [&](const auto& entry) { return entry.first == key; });

  if (found != fields.end()) {
    found->second = std::move(field);
  } else {
    fields.emplace_back(key, std::move(field));
  }
}

DocsFields entry_attribute_fields(const DocsSourceEntry& entry, const DocsKind& kind, const ModelContext& context) {
  DocsFields fields;

  for (const auto& [key, value] : entry.attributes.items) {
    if (context.reserved(key) || key == "summary") {
      continue;
    }

    const auto render = kind_field(kind, key).render;
    const bool literal = render == "code" || render == "type";
    auto field = make_field(DocsField::Origin::Attribute, value, literal ? collapse_whitespace(value) : markdown::attribute_to_comparable(value));
    field.entry = &entry;
    field.literal = literal;
    set_field(fields, key, std::move(field));
  }

  return fields;
}

std::optional<DocsField> summary_from_body(const DocsSourceEntry& entry) {
  if (entry.summary) {
    auto field = make_field(DocsField::Origin::Body, *entry.summary, "");
    field.entry = &entry;
    return field;
  }

  const auto* value = attribute(entry.attributes, "summary");

  if (value == nullptr || markdown::js_trim(*value).empty()) {
    return std::nullopt;
  }

  auto field = make_field(DocsField::Origin::Attribute, *value, markdown::attribute_to_comparable(*value));
  field.entry = &entry;
  return field;
}

std::vector<std::string> split_entry_name(const std::string& name, const std::optional<std::string>& separator) {
  if (!separator || separator->empty()) {
    return {name};
  }

  std::vector<std::string> segments;
  std::size_t start = 0;

  while (true) {
    const auto found = name.find(*separator, start);
    const auto segment = markdown::js_trim(std::string_view{name}.substr(start, found == std::string::npos ? std::string::npos : found - start));

    if (!segment.empty()) {
      segments.push_back(segment);
    }

    if (found == std::string::npos) {
      break;
    }

    start = found + separator->size();
  }

  if (segments.empty()) {
    return {name};
  }

  // js trimStart().startsWith(separator)
  const auto trimmed = markdown::js_trim(name + "x");

  if (trimmed.starts_with(*separator)) {
    segments[0] = *separator + segments[0];
  }

  return segments;
}

std::string entry_key(const std::vector<std::string>& path, const std::optional<std::string>& separator) {
  std::vector<std::string> parts;

  for (const auto& segment : path) {
    auto stripped = strip_positionals(segment);

    if (!stripped.empty()) {
      parts.push_back(std::move(stripped));
    }
  }

  return join(parts, separator ? *separator : " ");
}

std::string path_key(const std::vector<std::string>& path) {
  std::string key;

  for (std::size_t index = 0; index < path.size(); ++index) {
    if (index > 0) {
      key += kPathSeparator;
    }

    key += path[index];
  }

  return key;
}

struct Builder {
  std::map<std::string, std::size_t> by_path;
  std::vector<DocsModelEntry> entries;
  std::vector<std::size_t> roots;
  bool too_deep = false;
  std::optional<Place> too_deep_place;
};

DocsModelEntry& create_node(Builder& builder, const std::vector<std::string>& path, long parent) {
  DocsModelEntry node;
  node.name = path.empty() ? "" : path.back();
  node.index = builder.entries.size();
  node.parent = parent;
  node.path = path;
  node.segment = node.name;
  builder.entries.push_back(std::move(node));
  const auto index = builder.entries.size() - 1;

  if (parent < 0) {
    builder.roots.push_back(index);
  } else {
    builder.entries[static_cast<std::size_t>(parent)].children.push_back(index);
  }

  return builder.entries[index];
}

long ensure_parent(Builder& builder, const std::vector<std::string>& path) {
  long parent = -1;

  for (std::size_t length = 1; length < path.size(); ++length) {
    const std::vector<std::string> prefix{path.begin(), path.begin() + static_cast<std::ptrdiff_t>(length)};
    const auto key = path_key(prefix);
    const auto existing = builder.by_path.find(key);

    if (existing != builder.by_path.end()) {
      parent = static_cast<long>(existing->second);
      continue;
    }

    auto& node = create_node(builder, prefix, parent);
    node.synthetic = true;
    builder.by_path[key] = node.index;
    parent = static_cast<long>(node.index);
  }

  return parent;
}

std::vector<std::string> capped_path(Builder& builder, std::vector<std::string> path, const std::optional<std::string>& separator, const std::optional<Place>& place) {
  if (path.size() <= kMaxDepth) {
    return path;
  }

  std::vector<std::string> capped{path.begin(), path.begin() + kMaxDepth - 1};
  std::vector<std::string> rest{path.begin() + kMaxDepth - 1, path.end()};
  capped.push_back(join(rest, separator ? *separator : " "));

  if (!builder.too_deep) {
    builder.too_deep = true;
    builder.too_deep_place = place;
  }

  return capped;
}

struct BindingAttributes {
  bool complete = false;
  std::optional<std::string> from;
  std::vector<KeepItem> keep;
  std::vector<std::string> omit;
};

BindingAttributes parse_table_bindings(const Attributes& attributes, const std::optional<Place>& place, std::vector<DocsReport>& diagnostics) {
  BindingAttributes result;
  const auto* from = attribute(attributes, "from");

  if (from != nullptr) {
    const auto trimmed = markdown::js_trim(*from);

    if (is_valid_from(trimmed)) {
      result.from = trimmed;
    } else {
      diagnostics.push_back(invalid_binding("from=" + quote(*from) + " must be \"<source>:\" or \"<source>:<prefix>\".", place));
    }
  }

  if (const auto* keep = attribute(attributes, "keep")) {
    for (const auto& item : split_binding_list(*keep)) {
      if (auto parsed = parse_keep_item(item)) {
        result.keep.push_back(std::move(*parsed));
      } else {
        diagnostics.push_back(invalid_binding("keep item " + quote(item) + " must be \"<row key>:<field>\".", place));
      }
    }
  }

  if (const auto* omit = attribute(attributes, "omit")) {
    const auto items = split_binding_list(*omit);

    if (std::ranges::any_of(items, [](const std::string& item) { return item.empty(); })) {
      diagnostics.push_back(invalid_binding("omit=" + quote(*omit) + " has an empty item.", place));
    }

    for (const auto& item : items) {
      if (!item.empty()) {
        result.omit.push_back(item);
      }
    }

    if (from == nullptr) {
      diagnostics.push_back(invalid_binding("omit needs from on the same table.", place));
    }
  }

  if (const auto* complete = attribute(attributes, "complete")) {
    const auto parsed = parse_binding_boolean(*complete);

    if (!parsed) {
      diagnostics.push_back(invalid_binding("complete=" + quote(*complete) + " must be true or false.", place));
    } else {
      result.complete = *parsed;
    }

    if (parsed && *parsed && from == nullptr) {
      diagnostics.push_back(invalid_binding("complete needs from on the same table.", place));
    }
  }

  return result;
}

std::string map_header_to_field(const DocsKind& kind, std::string_view header_text, std::size_t index) {
  const auto normalized = normalize_header(header_text);

  for (const auto& [key, field] : kind.fields) {
    if (key == "*" || key == "name") {
      continue;
    }

    if (std::ranges::find(field.aliases, normalized) != field.aliases.end()) {
      return key;
    }
  }

  const auto slug = slug_part(normalized);
  return !slug.empty() && slug != "name" ? slug : "column-" + std::to_string(index + 1);
}

std::vector<std::string> header_field_keys(const DocsKind& kind, const std::vector<DocsSourceCell>& header) {
  std::set<std::string> seen{"name"};
  std::vector<std::string> keys;

  for (std::size_t index = 0; index < header.size(); ++index) {
    if (index == 0) {
      keys.emplace_back("name");
      continue;
    }

    if (normalize_header(header[index].text) == "fact") {
      keys.emplace_back("fact");
      continue;
    }

    const auto base = map_header_to_field(kind, header[index].text, index);
    auto key = base;

    for (std::size_t suffix = 2; seen.contains(key); ++suffix) {
      key = base + "-" + std::to_string(suffix);
    }

    seen.insert(key);
    keys.push_back(key);
  }

  return keys;
}

std::string row_kind(const DocsKind& kind, std::string_view name) {
  for (const auto& rule : kind.entry_kinds) {
    if (name.starts_with(rule.prefix)) {
      return rule.kind;
    }
  }

  return kind.entry;
}

const DocsKind& resolve_kind(const std::string* requested_value, const DirectiveSpec& spec, std::string_view directive, const std::optional<Place>& place, std::vector<DocsReport>& diagnostics) {
  if (requested_value != nullptr) {
    const auto requested = markdown::js_trim(*requested_value);

    if (!requested.empty()) {
      if (const auto* kind = spec.find_kind(requested)) {
        return *kind;
      }

      diagnostics.push_back({"unknown-kind", "Unknown kind " + quote(requested) + " on \"" + std::string{directive} + "\". Falling back to \"" + spec.default_kind + "\". Known kinds: " + join(kind_names(spec), ", ") + ".", place, false});
    }
  }

  return *spec.find_kind(spec.default_kind);
}

std::vector<std::string> resolve_columns(const DocsTableSource& source, const DocsKind& kind, const DocsSourceTable* table, const std::vector<std::string>& header_fields, const std::vector<DocsModelEntry>& entries, const std::optional<Place>& place, std::vector<DocsReport>& diagnostics) {
  std::vector<std::string> from_table;

  for (const auto& key : header_fields) {
    if (key != "fact" && std::ranges::find(from_table, key) == from_table.end()) {
      from_table.push_back(key);
    }
  }

  if (const auto* requested = attribute(source.attributes, "columns")) {
    std::set<std::string> known{"name", "summary"};
    known.insert(from_table.begin(), from_table.end());

    for (const auto& [key, field] : kind.fields) {
      (void)field;

      if (key != "*") {
        known.insert(key);
      }
    }

    for (const auto& entry : entries) {
      for (const auto& [key, field] : entry.fields) {
        (void)field;
        known.insert(key);
      }
    }

    std::vector<std::string> keys;

    for (const auto& key : split_binding_list(*requested)) {
      if (key.empty()) {
        continue;
      }

      if (!known.contains(key)) {
        diagnostics.push_back({"unknown-column", "Unknown column " + quote(key) + " in columns on \"docs-table\". Columns are field keys: name, summary, the kind's fields, the table's headers or entry attributes.", place, false});
        continue;
      }

      if (std::ranges::find(keys, key) == keys.end()) {
        keys.push_back(key);
      }
    }

    std::vector<std::string> columns{"name"};

    for (const auto& key : keys) {
      if (key != "name") {
        columns.push_back(key);
      }
    }

    return columns;
  }

  if (table != nullptr) {
    std::vector<std::string> columns;

    for (const auto& key : header_fields) {
      if (key != "fact") {
        columns.push_back(key);
      }
    }

    return columns;
  }

  const auto defaults = kind.columns.value_or(std::vector<std::string>{"name", "summary"});
  std::vector<std::string> columns{"name"};

  for (const auto& key : defaults) {
    if (key == "name") {
      continue;
    }

    const bool used = key == "summary" || std::ranges::any_of(entries, [&](const DocsModelEntry& entry) { return find_field(entry.fields, key) != nullptr; });

    if (used) {
      columns.push_back(key);
    }
  }

  return columns;
}

std::optional<bool> read_open(const DocsSourceEntry* entry, bool details_open) {
  const auto* value = entry != nullptr ? attribute(entry->attributes, "open") : nullptr;

  if (value != nullptr) {
    if (const auto parsed = parse_binding_boolean(*value)) {
      return parsed;
    }
  }

  return details_open;
}

std::optional<std::string> resolve_tree(const std::string* value, const DocsKind& kind) {
  if (value == nullptr) {
    return kind.tree;
  }

  if (*value == "true") {
    return kind.tree.value_or(".");
  }

  if (value->empty() || *value == "false") {
    return std::nullopt;
  }

  return *value;
}

DocsTableModel build_docs_table_model(std::shared_ptr<const DocsTableSource> source_ptr, const ModelContext& context) {
  const auto& source = *source_ptr;
  const auto& spec = context.spec();
  std::vector<DocsReport> diagnostics;
  const auto& attributes = source.attributes;
  const auto& place = source.place;
  const std::string directive = "docs-table";
  const auto& kind = resolve_kind(attribute(attributes, "kind"), spec, directive, place, diagnostics);
  const auto* layout_value = attribute(attributes, "layout");
  const auto layout = layout_value != nullptr && (*layout_value == "table" || *layout_value == "tree" || *layout_value == "list") ? *layout_value : kind.layout;
  const auto tree = resolve_tree(attribute(attributes, "tree"), kind);
  const auto bindings = parse_table_bindings(attributes, place, diagnostics);
  std::optional<std::string> caption;

  if (source.caption) {
    const auto trimmed = markdown::js_trim(*source.caption);

    if (!trimmed.empty()) {
      caption = trimmed;
    }
  }

  const auto id = read_id_override(attribute(attributes, "id"), directive, place, diagnostics);
  const auto* details_value = attribute(attributes, "details");
  const bool details_open = details_value != nullptr && lower_ascii(markdown::js_trim(*details_value)) == "open";
  Builder builder;
  const DocsSourceTable* table = source.tables.empty() ? nullptr : &source.tables.front();

  if (source.tables.size() > 1) {
    diagnostics.push_back({"docs-table-multiple-tables", "Directive \"" + directive + "\" holds " + std::to_string(source.tables.size()) + " pipe tables; rows come from the first, the others render as plain tables.", source.tables[1].place ? source.tables[1].place : place, false});
  }

  if (table == nullptr && source.entries.empty()) {
    diagnostics.push_back({"docs-table-no-table", "Directive \"" + directive + "\" has no pipe table and no \"entry\" blocks.", place, false});
  }

  const auto header_fields = table != nullptr ? header_field_keys(kind, table->header) : std::vector<std::string>{};
  std::vector<std::size_t> fact_columns;

  for (std::size_t index = 0; index < header_fields.size(); ++index) {
    if (header_fields[index] == "fact") {
      fact_columns.push_back(index);
    }
  }

  std::vector<std::size_t> rendered_column;

  for (std::size_t index = 0; index < header_fields.size(); ++index) {
    rendered_column.push_back(index - static_cast<std::size_t>(std::ranges::count_if(fact_columns, [&](std::size_t fact) { return fact < index; })));
  }

  // The explicit binding of each node (by builder index): the cell or attribute.
  std::map<std::size_t, DocsSourceCell> fact_of;

  // Table rows.
  if (table != nullptr) {
    for (std::size_t row_index = 0; row_index < table->rows.size(); ++row_index) {
      const auto& row = table->rows[row_index];
      std::vector<DocsSourceCell> cells;

      for (std::size_t index = 0; index < table->header.size(); ++index) {
        cells.push_back(index < row.cells.size() ? row.cells[index] : DocsSourceCell{});
      }

      const auto name = collapse_whitespace(cells.empty() ? std::string{} : cells.front().text);

      if (name.empty() && std::ranges::all_of(cells, [](const DocsSourceCell& cell) { return cell.text.empty(); })) {
        continue;
      }

      const auto path = capped_path(builder, split_entry_name(name, tree), tree, row.place);
      const auto key = path_key(path);
      const auto existing = builder.by_path.find(key);
      const bool reuse = existing != builder.by_path.end() && builder.entries[existing->second].synthetic;

      if (existing != builder.by_path.end() && !reuse) {
        diagnostics.push_back({"duplicate-entry", "Duplicate entry " + quote(name) + " in \"" + directive + "\". Joins and links use the first one.", row.place, false});
      }

      std::size_t node_index = 0;

      if (reuse) {
        node_index = existing->second;
      } else {
        const auto parent = ensure_parent(builder, path);
        node_index = create_node(builder, path, parent).index;
      }

      if (existing == builder.by_path.end()) {
        builder.by_path[key] = node_index;
      }

      auto& node = builder.entries[node_index];
      node.synthetic = false;
      node.name = name;
      node.place = row.place;
      node.row = row_index;

      for (std::size_t index = 1; index < cells.size(); ++index) {
        const auto& field = header_fields[index];
        const auto& cell = cells[index];

        if (field.empty()) {
          continue;
        }

        if (field == "fact") {
          if (!fact_of.contains(node_index) && !cell.text.empty()) {
            fact_of[node_index] = cell;
          }

          continue;
        }

        auto value = make_field(DocsField::Origin::Cell, cell.raw, cell.text);
        value.column = rendered_column[index];
        value.location = cell.location;

        if (field == "summary") {
          builder.entries[node_index].summary = value;
        } else {
          set_field(builder.entries[node_index].fields, field, value);
        }
      }
    }
  }

  // Entry blocks, joined to rows by path.
  const bool has_rows = table != nullptr && !table->rows.empty();
  std::function<void(const DocsSourceEntry&, const std::vector<std::string>&)> add_entry;

  add_entry = [&](const DocsSourceEntry& entry, const std::vector<std::string>& parent_path) {
    const auto name = collapse_whitespace(entry.name);
    auto joined_path = parent_path;

    for (auto& segment : split_entry_name(name, tree)) {
      joined_path.push_back(std::move(segment));
    }

    const auto path = capped_path(builder, joined_path, tree, entry.place);
    const auto key = path_key(path);
    const auto existing = builder.by_path.find(key);
    const bool has_existing = existing != builder.by_path.end();
    std::size_t node_index = 0;

    for (auto& report : entry_attribute_typos(entry, kind, context)) {
      diagnostics.push_back(std::move(report));
    }

    if (has_rows && parent_path.empty() && !has_existing) {
      diagnostics.push_back({"entry-unmatched", "Entry " + quote(name) + " matches no row of the table in \"" + directive + "\"; it is added as a new row. Check the name if it was meant to join a row.", entry.place, true});
    }

    if (has_existing && builder.entries[existing->second].entry == nullptr) {
      // A table row or a synthetic parent: the entry joins it.
      node_index = existing->second;
      auto& node = builder.entries[node_index];
      node.entry = &entry;

      if (node.synthetic) {
        node.synthetic = false;
        node.name = name;
        node.place = entry.place;
      }

      for (auto& [field_key, field] : entry_attribute_fields(entry, kind, context)) {
        const auto* current = find_field(node.fields, field_key);

        if (current != nullptr && current->origin == DocsField::Origin::Cell && !current->text.empty()) {
          if (current->text != field.text) {
            diagnostics.push_back({"entry-field-conflict", "Entry " + quote(entry.name) + " sets \"" + field_key + "\" to " + quote(field.text) + ", but its row in \"" + directive + "\" says " + quote(current->text) + ". The table cell is rendered.", entry.place, false});
          }

          continue;
        }

        set_field(node.fields, field_key, std::move(field));
      }

      if (!node.summary || (node.summary->text.empty() && node.summary->raw.empty())) {
        if (auto body = summary_from_body(entry)) {
          body->column = node.summary ? node.summary->column : std::nullopt;
          node.summary = std::move(body);
        }
      }
    } else {
      if (has_existing) {
        diagnostics.push_back({"duplicate-entry", "Duplicate entry " + quote(name) + " in \"" + directive + "\". Joins and links use the first one.", entry.place, false});
      }

      const auto parent = ensure_parent(builder, path);
      auto& node = create_node(builder, path, parent);
      node.name = name;
      node.entry = &entry;
      node.place = entry.place;
      node_index = node.index;

      if (!has_existing) {
        builder.by_path[key] = node_index;
      }

      builder.entries[node_index].fields = entry_attribute_fields(entry, kind, context);
      builder.entries[node_index].summary = summary_from_body(entry);
    }

    if (const auto* entry_fact = attribute(entry.attributes, "fact")) {
      const auto cell = fact_of.find(node_index);

      if (cell != fact_of.end() && collapse_whitespace(*entry_fact) != cell->second.text) {
        diagnostics.push_back({"entry-field-conflict", "Entry " + quote(entry.name) + " sets \"fact\" to " + quote(*entry_fact) + ", but its row in \"" + directive + "\" says " + quote(cell->second.text) + ". The table cell is used.", entry.place, false});
      } else if (cell == fact_of.end()) {
        fact_of[node_index] = {*entry_fact, collapse_whitespace(*entry_fact), std::nullopt};
      }
    }

    for (const auto& child : entry.children) {
      add_entry(child, path);
    }
  };

  for (const auto& entry : source.entries) {
    add_entry(entry, {});
  }

  // Order (pre-order), depth, keys, kinds, facts.
  std::vector<DocsModelEntry> ordered;
  std::function<void(std::size_t, std::size_t, long)> visit;

  visit = [&](std::size_t index, std::size_t depth, long parent) {
    auto node = builder.entries[index];
    node.depth = depth;
    node.parent = parent;
    node.index = ordered.size();
    node.segment = node.path.empty() ? node.name : node.path.back();

    if (node.synthetic) {
      node.name = tree ? join(node.path, *tree) : node.segment;
    }

    node.key = entry_key(node.path, tree);

    const auto* entry_kind = node.entry != nullptr ? attribute(node.entry->attributes, "kind") : nullptr;
    const auto trimmed_kind = entry_kind != nullptr ? markdown::js_trim(*entry_kind) : std::string{};
    node.kind = !trimmed_kind.empty() ? trimmed_kind : row_kind(kind, node.name);
    node.open = read_open(node.entry, details_open).value_or(false);
    node.id_override = node.entry != nullptr ? read_id_override(attribute(node.entry->attributes, "id"), "entry", node.entry->place, diagnostics) : std::nullopt;

    if (const auto fact = fact_of.find(index); fact != fact_of.end()) {
      node.fact_raw = fact->second.raw;
      node.fact_location = fact->second.location;

      if (is_unbound_fact_marker(fact->second.text)) {
        node.unbound = true;
      } else {
        const auto resolved = resolve_fact_reference(fact->second.text, bindings.from, tree);

        if (resolved.ok) {
          node.fact = resolved.id;
        } else {
          diagnostics.push_back(invalid_binding("fact " + quote(fact->second.text) + " of " + quote(node.name) + " " + resolved.error + ".", node.entry != nullptr ? node.entry->place : node.place));
        }
      }
    }

    const auto children = node.children;
    node.children.clear();
    const auto own = node.index;
    ordered.push_back(std::move(node));

    if (parent >= 0) {
      ordered[static_cast<std::size_t>(parent)].children.push_back(own);
    }

    for (const auto child : children) {
      visit(child, depth + 1, static_cast<long>(own));
    }
  };

  for (const auto root : builder.roots) {
    visit(root, 0, -1);
  }

  if (builder.too_deep) {
    diagnostics.push_back({"docs-table-too-deep", "Rows in \"" + directive + "\" nest deeper than " + std::to_string(kMaxDepth) + " levels; deeper rows are attached at level " + std::to_string(kMaxDepth) + ".", builder.too_deep_place ? builder.too_deep_place : place, false});
  }

  if (bindings.from) {
    std::map<std::string, const DocsModelEntry*> keys;

    for (const auto& node : ordered) {
      if (node.synthetic || node.fact_raw) {
        continue;
      }

      const auto first = keys.find(node.key);

      if (first == keys.end()) {
        keys[node.key] = &node;
      } else if (first->second->name != node.name) {
        diagnostics.push_back({"duplicate-key", "Rows " + quote(first->second->name) + " and " + quote(node.name) + " in \"" + directive + "\" both bind to " + quote(node.key) + " (positionals are ignored). Give one of them an explicit fact.", node.entry != nullptr ? node.entry->place : node.place, false});
      }
    }
  }

  DocsTableModel model;
  model.caption = caption;
  model.columns = resolve_columns(source, kind, table, header_fields, ordered, place, diagnostics);
  model.complete = bindings.complete;
  model.diagnostics = std::move(diagnostics);
  model.entries = std::move(ordered);
  model.fact_columns = fact_columns;
  model.form = source.form;
  model.from = bindings.from;
  model.header_fields = header_fields;

  if (table != nullptr) {
    for (const auto& cell : table->header) {
      model.header_texts.push_back(cell.text);
    }
  }

  model.id = id;
  model.keep = bindings.keep;
  model.kind = kind;
  model.layout = layout;
  model.omit = bindings.omit;
  model.place = place;
  model.tree = tree;
  model.source = std::move(source_ptr);
  return model;
}

StandaloneEntryModel build_standalone_entry_model(std::shared_ptr<const DocsSourceEntry> entry_ptr, std::size_t child_count, const ModelContext& context) {
  const auto& entry = *entry_ptr;
  const auto& spec = context.spec();
  StandaloneEntryModel model;
  const auto name = collapse_whitespace(entry.name);
  read_id_override(attribute(entry.attributes, "id"), "entry", entry.place, model.diagnostics);
  const auto* kind_value = attribute(entry.attributes, "kind");
  const auto trimmed_kind = kind_value != nullptr ? markdown::js_trim(*kind_value) : std::string{};
  const auto* kind = !trimmed_kind.empty() ? spec.find_kind_for_entry(trimmed_kind) : nullptr;

  if (kind == nullptr) {
    kind = spec.find_kind(spec.default_kind);
  }

  if (child_count > 0) {
    model.diagnostics.push_back({"entry-outside-table-with-children", "Entry " + quote(name) + " has child entries but is not inside a \"docs-table\"; they render as separate reference blocks. Wrap them in :::docs-table for a tree.", entry.place, false});
  }

  if (const auto* fact_value = attribute(entry.attributes, "fact")) {
    model.fact_raw = *fact_value;

    if (is_unbound_fact_marker(collapse_whitespace(*fact_value))) {
      model.unbound = true;
    } else {
      const auto resolved = resolve_fact_reference(collapse_whitespace(*fact_value), std::nullopt, std::nullopt);

      if (resolved.ok) {
        model.fact = resolved.id;
      } else {
        model.diagnostics.push_back(invalid_binding("fact " + quote(*fact_value) + " of " + quote(name) + " must be a full \"<source>:<id>\" outside a docs-table with from.", entry.place));
      }
    }
  }

  for (auto& report : entry_attribute_typos(entry, *kind, context)) {
    model.diagnostics.push_back(std::move(report));
  }

  model.summary = summary_from_body(entry);
  model.fields = entry_attribute_fields(entry, *kind, context);
  model.name = name;
  model.key = entry_key({name}, std::nullopt);
  model.kind = *kind;
  model.row_kind = !trimmed_kind.empty() ? trimmed_kind : kind->entry;
  model.entry = std::move(entry_ptr);
  return model;
}

// --- Reading the tree (mdast.ts) ---------------------------------------------

class TreeReader {
public:
  TreeReader(const SourceText& source, const markdown::ReferenceDefinitions& definitions)
    : source_{source}, definitions_{definitions} {}

  std::optional<std::string> reference_label(const Block& node) const {
    if (!node.raw_label) {
      return std::nullopt;
    }

    auto label = markdown::reference_label_to_text(*node.raw_label);

    if (label.empty()) {
      return std::nullopt;
    }

    return label;
  }

  std::string paragraph_source(const Block& paragraph) const {
    if (paragraph.start_line == 0 || paragraph.lines.empty()) {
      return {};
    }

    const auto from = source_.line_starts[paragraph.start_line];
    const auto to = source_.line_starts[paragraph.end_line] + source_.lines[paragraph.end_line].size();
    return markdown::js_trim(source_.text.substr(from, to - from));
  }

  DocsSourceCell read_cell(const CellLocation& location, bool name_cell) const {
    DocsSourceCell cell;
    const auto content = source_.text.substr(location.content_begin, location.content_end - location.content_begin);
    auto nodes = markdown::parse_inline(content, {.table_cell = true, .definitions = &definitions_});
    // An inline directive in a cell counts as its label's text.
    transform_inline_directives(nodes, {content, nullptr});
    cell.raw = nodes.empty() ? std::string{} : markdown::js_trim(content);
    cell.text = name_cell ? markdown::name_cell_to_comparable(nodes) : markdown::phrasing_to_comparable(nodes);
    cell.location = location;
    return cell;
  }

  DocsSourceTable read_table(const Block& table) const {
    DocsSourceTable result;
    result.place = Place{table.header.line, table.header.column};

    for (std::size_t index = 0; index < table.header.cells.size(); ++index) {
      result.header.push_back(read_cell(table.header.cells[index], index == 0));
    }

    for (const auto& row : table.rows) {
      DocsSourceRow source_row;
      source_row.place = Place{row.line, row.column};

      for (std::size_t index = 0; index < row.cells.size(); ++index) {
        source_row.cells.push_back(read_cell(row.cells[index], index == 0));
      }

      result.rows.push_back(std::move(source_row));
    }

    return result;
  }

  DocsSourceEntry read_entry(const Block& node) const {
    DocsSourceEntry entry;
    entry.name = reference_label(node).value_or("");
    entry.attributes = node.attributes;
    entry.place = node.place;
    entry.marker_start_line = node.marker_start_line;
    entry.marker_end_line = node.marker_end_line;

    if (!node.children.empty() && node.children.front().kind == Block::Kind::Paragraph) {
      entry.summary = paragraph_source(node.children.front());
    }

    for (const auto& child : node.children) {
      if (is_entry(child)) {
        entry.children.push_back(read_entry(child));
      }
    }

    return entry;
  }

  DocsTableSource read_docs_table(const Block& node) const {
    DocsTableSource table;
    table.attributes = node.attributes;
    table.caption = reference_label(node);
    table.form = node.leaf_form ? "leaf" : "container";
    table.place = node.place;
    table.marker_start_line = node.marker_start_line;
    table.marker_end_line = node.marker_end_line;

    for (const auto& child : node.children) {
      if (is_entry(child)) {
        table.entries.push_back(read_entry(child));
      } else if (child.kind == Block::Kind::Table) {
        table.tables.push_back(read_table(child));
      }
    }

    return table;
  }

  static bool is_entry(const Block& node) {
    return node.kind == Block::Kind::Container && node.name == "entry";
  }

private:
  const SourceText& source_;
  const markdown::ReferenceDefinitions& definitions_;
};

// Every inline directive of the document (prose, headings, lists,
// blockquotes, cells): the :fact bindings and the inline diagnostics.
class InlineCollector {
public:
  InlineCollector(const SourceText& root, const markdown::ReferenceDefinitions& definitions, const DirectiveSpec& spec, DocsExtraction& out)
    : root_{root}, definitions_{definitions}, spec_{spec}, out_{out} {}

  void blocks(const SourceText& current, const std::vector<Block>& blocks) {
    for (const auto& block : blocks) {
      switch (block.kind) {
        case Block::Kind::Paragraph:
        case Block::Kind::Heading:
          if (!block.lines.empty()) {
            paragraph(current, block.lines);
          }
          break;
        case Block::Kind::Table:
          for (const auto& cell : block.header.cells) {
            this->cell(current, cell);
          }

          for (const auto& row : block.rows) {
            for (const auto& cell : row.cells) {
              this->cell(current, cell);
            }
          }
          break;
        case Block::Kind::Container:
          blocks_of(current, block.children);
          break;
        case Block::Kind::List:
        case Block::Kind::Blockquote:
          for (const auto& nested : container_documents(current, block)) {
            const auto nested_blocks = parse_blocks(nested->source, spec_, true);
            this->blocks(nested->source, nested_blocks);
          }
          break;
        default:
          break;
      }
    }
  }

private:
  const SourceText& root_;
  const markdown::ReferenceDefinitions& definitions_;
  const DirectiveSpec& spec_;
  DocsExtraction& out_;

  void blocks_of(const SourceText& current, const std::vector<Block>& children) {
    blocks(current, children);
  }

  Place place_of(std::size_t offset) const {
    const auto found = std::upper_bound(root_.line_starts.begin() + 1, root_.line_starts.end(), offset);
    const auto line = static_cast<std::size_t>(std::distance(root_.line_starts.begin(), found)) - 1;
    return {line, offset - root_.line_starts[line] + 1};
  }

  template <typename ToDocument>
  void record(const InlineScanResult& result, ToDocument to_document, bool in_cell) {
    for (const auto& item : result.records) {
      if (!item.fact) {
        continue;
      }

      const auto colon = to_document(item.offset);
      const auto end = to_document(item.end);
      const auto place = place_of(colon);
      InlineFact fact;
      fact.id = item.fact->id;
      fact.field = item.fact->field;
      fact.value = item.label_text;
      fact.raw = std::string{root_.text.substr(colon, end - colon)};
      fact.blank = item.fact->blank;
      fact.line = place.line;
      fact.column = place.column;
      fact.label_begin = to_document(item.label_begin);
      fact.label_end = to_document(item.label_end);
      fact.label_is_code = item.label_is_code;
      fact.in_table_cell = in_cell;
      out_.inline_facts.push_back(std::move(fact));
    }

    for (const auto& report : result.reports) {
      out_.diagnostics.push_back({report.code, report.message, place_of(to_document(report.offset)), report.info});
    }
  }

  void paragraph(const SourceText& current, const std::vector<ParagraphLine>& lines) {
    std::string text;
    std::vector<std::size_t> offsets;

    for (const auto& line : lines) {
      if (!offsets.empty()) {
        text += '\n';
      }

      offsets.push_back(text.size());
      text += line.content;
    }

    if (text.find(':') == std::string::npos) {
      return;
    }

    const auto to_document = [&](std::size_t joined) {
      const auto found = std::upper_bound(offsets.begin(), offsets.end(), joined);
      const auto index = static_cast<std::size_t>(std::distance(offsets.begin(), found)) - 1;
      return document_offset(current, root_.line_starts, lines[index].offset + (joined - offsets[index]));
    };
    const auto directive_line = [&](std::size_t joined) {
      return is_directive_marker_line(root_.lines[place_of(to_document(std::min(joined, text.size()))).line]);
    };

    auto nodes = markdown::parse_inline(text, {.table_cell = false, .definitions = &definitions_});
    const auto result = transform_inline_directives(nodes, {text, directive_line});
    record(result, to_document, false);
  }

  void cell(const SourceText& current, const CellLocation& location) {
    const auto content = current.text.substr(location.content_begin, location.content_end - location.content_begin);

    if (content.find(':') == std::string_view::npos) {
      return;
    }

    auto nodes = markdown::parse_inline(content, {.table_cell = true, .definitions = &definitions_});
    const auto result = transform_inline_directives(nodes, {content, nullptr});
    record(result, [&](std::size_t offset) { return document_offset(current, root_.line_starts, location.content_begin + offset); }, true);
  }
};

std::size_t count_entry_children(const Block& node) {
  return static_cast<std::size_t>(std::ranges::count_if(node.children, TreeReader::is_entry));
}

void collect(const Block& node, bool row, const TreeReader& reader, const ModelContext& context, DocsExtraction& out) {
  if (node.kind != Block::Kind::Container) {
    return;
  }

  bool children_are_rows = row;

  if (node.name == "docs-table") {
    auto source = std::make_shared<const DocsTableSource>(reader.read_docs_table(node));
    out.tables.push_back(build_docs_table_model(std::move(source), context));
    // Its entries (and their nested entries) are rows of this table.
    for (const auto& child : node.children) {
      collect(child, TreeReader::is_entry(child), reader, context, out);
    }

    return;
  }

  if (TreeReader::is_entry(node) && !row) {
    auto entry = std::make_shared<const DocsSourceEntry>(reader.read_entry(node));
    out.entries.push_back(build_standalone_entry_model(std::move(entry), count_entry_children(node), context));
    children_are_rows = false;
  }

  for (const auto& child : node.children) {
    collect(child, children_are_rows && TreeReader::is_entry(child), reader, context, out);
  }
}

} // namespace

const DocsField* find_field(const DocsFields& fields, std::string_view key) {
  const auto found = std::ranges::find_if(fields, [&](const auto& entry) { return entry.first == key; });
  return found == fields.end() ? nullptr : &found->second;
}

bool is_valid_from(std::string_view value) {
  // /^[A-Za-z0-9][\w.-]*:(?:\S(?:.*\S)?)?$/su
  const auto source = source_prefix_length(value);

  if (source == 0 || source >= value.size() || value[source] != ':') {
    return false;
  }

  const auto rest = value.substr(source + 1);
  return rest.empty() || (is_non_space(rest, 0) && is_non_space_before(rest, rest.size()));
}

bool is_full_fact_id(std::string_view value) {
  // /^[A-Za-z0-9][\w.-]*:\S(?:.*\S)?$/su
  const auto source = source_prefix_length(value);

  if (source == 0 || source >= value.size() || value[source] != ':') {
    return false;
  }

  const auto rest = value.substr(source + 1);
  return !rest.empty() && is_non_space(rest, 0) && is_non_space_before(rest, rest.size());
}

std::string join_fact_id(std::string_view from, std::string_view relative, const std::optional<std::string>& separator) {
  if (from.ends_with(":")) {
    return std::string{from} + std::string{relative};
  }

  return std::string{from} + (separator ? *separator : std::string{" "}) + std::string{relative};
}

std::string strip_positionals(std::string_view text) {
  // text.replace(/<[^<>]*>/g, ' ').replace(/\s+/g, ' ').trim()
  std::string out;

  for (std::size_t index = 0; index < text.size(); ++index) {
    if (text[index] == '<') {
      const auto close = text.find_first_of("<>", index + 1);

      if (close != std::string_view::npos && text[close] == '>') {
        out += ' ';
        index = close;
        continue;
      }
    }

    out += text[index];
  }

  return collapse_whitespace(out);
}

std::optional<bool> parse_binding_boolean(std::string_view value) {
  const auto normalized = lower_ascii(markdown::js_trim(value));

  if (normalized.empty() || normalized == "true" || normalized == "yes" || normalized == "on") {
    return true;
  }

  if (normalized == "false" || normalized == "no" || normalized == "off") {
    return false;
  }

  return std::nullopt;
}

bool is_unbound_fact_marker(std::string_view value) {
  return markdown::js_trim(value) == "-";
}

std::optional<std::string> implicit_fact_id(const DocsTableModel& model, const DocsModelEntry& entry) {
  if (!model.from || entry.fact_raw || entry.synthetic) {
    return std::nullopt;
  }

  return join_fact_id(*model.from, entry.key, model.tree);
}

KindField kind_field(const DocsKind& kind, std::string_view key) {
  if (key != "*") {
    if (const auto* field = kind.find_field(key)) {
      return *field;
    }
  }

  if (const auto* other = kind.find_field("*")) {
    KindField field = *other;
    field.aliases.clear();
    field.label = capitalise(key);
    return field;
  }

  KindField field;
  field.label = capitalise(key);
  return field;
}

DocsExtraction extract_docs_tables(std::string_view markdown_text, const DirectiveSpec& spec) {
  const auto source = index_source(markdown_text);
  const auto definitions = markdown::collect_reference_definitions(markdown_text);
  const auto tree = parse_document(source, spec, definitions);
  const TreeReader reader{source, definitions};
  const ModelContext context{spec};
  DocsExtraction out;

  for (const auto& node : tree) {
    collect(node, false, reader, context, out);
  }

  InlineCollector{source, definitions, spec, out}.blocks(source, tree);

  for (const auto& table : out.tables) {
    out.diagnostics.insert(out.diagnostics.end(), table.diagnostics.begin(), table.diagnostics.end());
  }

  for (const auto& entry : out.entries) {
    out.diagnostics.insert(out.diagnostics.end(), entry.diagnostics.begin(), entry.diagnostics.end());
  }

  std::ranges::stable_sort(out.diagnostics, [](const DocsReport& left, const DocsReport& right) {
    return (left.place ? left.place->line : 0) < (right.place ? right.place->line : 0);
  });

  return out;
}

} // namespace pmdocs::docs
