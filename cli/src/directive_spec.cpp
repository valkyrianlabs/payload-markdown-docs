#include "pmdocs/directive_spec.hpp"

#include "directive_spec_data.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace pmdocs::docs {
namespace {

using ordered_json = nlohmann::ordered_json;

const std::vector<std::string> kRenders = {"badge", "boolean", "code", "markdown", "type"};
const std::vector<std::string> kLayouts = {"table", "tree", "list"};

std::string normalize_header_text(std::string_view text) {
  // kinds.ts normalizeHeader: trim, collapse whitespace, lowercase.
  std::string out;
  bool space = false;

  for (const char ch : text) {
    if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v') {
      space = true;
      continue;
    }

    if (space && !out.empty()) {
      out += ' ';
    }

    space = false;
    out += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }

  return out;
}

std::string capitalise(std::string_view key) {
  std::string words;

  for (const char ch : key) {
    words += ch == '-' || ch == '_' ? ' ' : ch;
  }

  const auto first = words.find_first_not_of(' ');

  if (first == std::string::npos) {
    return std::string{key};
  }

  words = words.substr(first, words.find_last_not_of(' ') - first + 1);
  words[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(words[0])));
  return words;
}

std::string string_or(const ordered_json& object, const char* key, std::string fallback) {
  if (object.is_object() && object.contains(key) && object[key].is_string()) {
    return object[key].get<std::string>();
  }

  return fallback;
}

std::vector<std::string> string_list(const ordered_json& value) {
  std::vector<std::string> out;

  if (!value.is_array()) {
    return out;
  }

  for (const auto& item : value) {
    if (item.is_string()) {
      out.push_back(item.get<std::string>());
    }
  }

  return out;
}

// Layers a (possibly partial) field definition over `field`.
void layer_field(KindField& field, const ordered_json& definition, bool resolved) {
  if (!definition.is_object()) {
    return;
  }

  if (definition.contains("aliases") && definition["aliases"].is_array()) {
    field.aliases.clear();

    for (const auto& alias : string_list(definition["aliases"])) {
      field.aliases.push_back(resolved ? alias : normalize_header_text(alias));
    }
  }

  if (definition.contains("inline") && definition["inline"].is_boolean()) {
    field.inline_field = definition["inline"].get<bool>();
  }

  if (definition.contains("label") && definition["label"].is_string()) {
    field.label = definition["label"].get<std::string>();
  }

  if (definition.contains("prose") && definition["prose"].is_boolean()) {
    field.prose = definition["prose"].get<bool>();
  }

  if (definition.contains("render")) {
    const auto render = definition["render"].is_string() ? definition["render"].get<std::string>() : std::string{};
    field.render = std::ranges::find(kRenders, render) != kRenders.end() ? render : "markdown";
  }
}

void layer_kind(DocsKind& kind, const ordered_json& definition, bool resolved) {
  if (definition.contains("columns") && definition["columns"].is_array()) {
    kind.columns = string_list(definition["columns"]);
  }

  if (definition.contains("description") && definition["description"].is_string()) {
    kind.description = definition["description"].get<std::string>();
  }

  if (definition.contains("empty") && definition["empty"].is_array()) {
    kind.empty = string_list(definition["empty"]);
  }

  if (definition.contains("entry") && definition["entry"].is_string()) {
    kind.entry = definition["entry"].get<std::string>();
  }

  if (definition.contains("entryKinds") && definition["entryKinds"].is_array()) {
    kind.entry_kinds.clear();

    for (const auto& rule : definition["entryKinds"]) {
      if (rule.is_object() && rule.contains("kind") && rule["kind"].is_string() && rule.contains("prefix")
          && rule["prefix"].is_string() && !rule["prefix"].get<std::string>().empty()) {
        kind.entry_kinds.push_back({rule["kind"].get<std::string>(), rule["prefix"].get<std::string>()});
      }
    }
  }

  if (definition.contains("fields") && definition["fields"].is_object()) {
    for (const auto& [key, field_definition] : definition["fields"].items()) {
      auto found = std::ranges::find_if(kind.fields, [&](const auto& entry) { return entry.first == key; });

      if (found == kind.fields.end()) {
        KindField field;
        field.label = capitalise(key);
        kind.fields.emplace_back(key, field);
        found = std::prev(kind.fields.end());
      }

      layer_field(found->second, field_definition, resolved);
    }
  }

  if (definition.contains("layout")) {
    const auto layout = definition["layout"].is_string() ? definition["layout"].get<std::string>() : std::string{};
    kind.layout = std::ranges::find(kLayouts, layout) != kLayouts.end() ? layout : "table";
  }

  if (definition.contains("tree")) {
    if (definition["tree"].is_string() && !definition["tree"].get<std::string>().empty()) {
      kind.tree = definition["tree"].get<std::string>();
    } else {
      kind.tree.reset();
    }
  }
}

void ensure_name_and_summary(DocsKind& kind) {
  if (!kind.has_field("name")) {
    kind.fields.emplace_back("name", KindField{{}, false, "Name", false, "code"});
  }

  if (!kind.has_field("summary")) {
    kind.fields.emplace_back("summary", KindField{{"summary", "description", "meaning", "what it does"}, false, "Summary", true, "markdown"});
  }
}

bool is_word_name(std::string_view name) {
  return !name.empty() && std::ranges::all_of(name, [](char ch) {
    return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_' || ch == '-';
  });
}

std::string escape_preset_value(std::string_view value) {
  std::string out;

  for (const char ch : value) {
    if (ch == '\\' || ch == '"' || ch == '&') {
      out += '\\';
    }

    out += ch;
  }

  return out;
}

// presets.ts serializePresetAttributes.
std::string serialize_preset_attributes(const ordered_json& attributes) {
  std::string out;

  if (!attributes.is_object()) {
    return out;
  }

  for (const auto& [name, value] : attributes.items()) {
    if (!is_word_name(name)) {
      continue;
    }

    std::string part;

    if (value.is_boolean() && value.get<bool>()) {
      part = name;
    } else if (value.is_boolean()) {
      part = name + "=\"false\"";
    } else if (value.is_string()) {
      part = name + "=\"" + escape_preset_value(value.get<std::string>()) + "\"";
    } else {
      part = name + "=\"" + escape_preset_value(value.dump()) + "\"";
    }

    if (!out.empty()) {
      out += ' ';
    }

    out += part;
  }

  return out;
}

void add_presets(DirectiveSpec& spec, const ordered_json& presets) {
  if (!presets.is_object()) {
    return;
  }

  for (const auto& [name, preset] : presets.items()) {
    if (!is_word_name(name) || spec.find_directive(name) != nullptr) {
      continue;
    }

    if (!preset.is_object() || !preset.contains("use") || !preset["use"].is_string()
        || spec.find_directive(preset["use"].get<std::string>()) == nullptr) {
      continue;
    }

    DirectivePreset resolved{preset["use"].get<std::string>(), serialize_preset_attributes(preset.value("attributes", ordered_json::object()))};
    const auto existing = std::ranges::find_if(spec.presets, [&](const auto& entry) { return entry.first == name; });

    if (existing != spec.presets.end()) {
      existing->second = std::move(resolved);
    } else {
      spec.presets.emplace_back(name, std::move(resolved));
    }
  }
}

} // namespace

const KindField* DocsKind::find_field(std::string_view key) const {
  const auto found = std::ranges::find_if(fields, [&](const auto& entry) { return entry.first == key; });
  return found == fields.end() ? nullptr : &found->second;
}

bool DocsKind::has_field(std::string_view key) const {
  return find_field(key) != nullptr;
}

const DirectiveInfo* DirectiveSpec::find_directive(std::string_view name) const {
  const auto found = std::ranges::find_if(directives, [&](const auto& directive) { return directive.name == name; });
  return found == directives.end() ? nullptr : &*found;
}

const DocsKind* DirectiveSpec::find_kind(std::string_view name) const {
  const auto found = std::ranges::find_if(kinds, [&](const auto& kind) { return kind.name == name; });
  return found == kinds.end() ? nullptr : &*found;
}

const DirectivePreset* DirectiveSpec::find_preset(std::string_view name) const {
  const auto found = std::ranges::find_if(presets, [&](const auto& entry) { return entry.first == name; });
  return found == presets.end() ? nullptr : &found->second;
}

const DocsKind* DirectiveSpec::find_kind_for_entry(std::string_view value) const {
  if (const auto* direct = find_kind(value)) {
    return direct;
  }

  for (const auto& kind : kinds) {
    if (kind.entry == value || std::ranges::any_of(kind.entry_kinds, [&](const auto& rule) { return rule.kind == value; })) {
      return &kind;
    }
  }

  return nullptr;
}

DirectiveSpec parse_directive_spec(const ordered_json& json) {
  if (!json.is_object()) {
    throw std::runtime_error{"directive spec must be a JSON object"};
  }

  if (!json.contains("directives") || !json["directives"].is_array()) {
    throw std::runtime_error{"directive spec has no \"directives\" array"};
  }

  if (!json.contains("docsTable") || !json["docsTable"].is_object() || !json["docsTable"].contains("kinds")
      || !json["docsTable"]["kinds"].is_object()) {
    throw std::runtime_error{"directive spec has no \"docsTable.kinds\" (payload-markdown 1.9.1 or later publishes it)"};
  }

  DirectiveSpec spec;
  spec.spec_version = json.value("specVersion", 0);

  for (const auto& directive : json["directives"]) {
    if (!directive.is_object() || !directive.contains("name") || !directive["name"].is_string()) {
      continue;
    }

    DirectiveInfo info;
    info.name = directive["name"].get<std::string>();
    const auto kind = string_or(directive, "kind", "");
    const auto forms = string_list(directive.value("forms", ordered_json::array()));
    info.container = kind == "container" || std::ranges::find(forms, "container") != forms.end();
    info.leaf = kind == "leaf" || std::ranges::find(forms, "leaf") != forms.end();

    if (directive.contains("leaf") && directive["leaf"].is_object()) {
      info.leaf = true;
      info.leaf_wraps_table = string_or(directive["leaf"], "wraps", "") == "table";
    }

    info.supports_attributes = !directive.contains("supportsAttributes") || directive["supportsAttributes"] != false;

    const auto close_markers = string_list(directive.value("closeMarkers", ordered_json::array()));
    info.grid = std::ranges::find(close_markers, ":::endcol") != close_markers.end();
    info.section = std::ranges::find(close_markers, ":::endsection") != close_markers.end();
    info.cell = info.name == "cell";
    spec.directives.push_back(std::move(info));
  }

  const auto& docs_table = json["docsTable"];
  spec.default_kind = string_or(docs_table, "defaultKind", "generic");

  for (const auto& [name, definition] : docs_table["kinds"].items()) {
    DocsKind kind;
    kind.name = name;
    kind.empty = {"\xe2\x80\x94", "\xe2\x80\x93", "-"};
    layer_kind(kind, definition, true);
    ensure_name_and_summary(kind);
    spec.kinds.push_back(std::move(kind));
  }

  if (spec.find_kind(spec.default_kind) == nullptr) {
    throw std::runtime_error{"directive spec has no kind \"" + spec.default_kind + "\""};
  }

  if (docs_table.contains("entry") && docs_table["entry"].is_object()) {
    spec.entry_reserved_attributes = string_list(docs_table["entry"].value("reservedAttributes", ordered_json::array()));
  }

  if (spec.entry_reserved_attributes.empty()) {
    spec.entry_reserved_attributes = {"class", "fact", "id", "kind", "open", "palette", "theme"};
  }

  if (json.contains("presets") && json["presets"].is_object()) {
    add_presets(spec, json["presets"]);
  }

  return spec;
}

std::string_view builtin_directive_spec_json() {
  return {reinterpret_cast<const char*>(kDirectiveSpecJson), kDirectiveSpecJson_size};
}

const DirectiveSpec& builtin_directive_spec() {
  static const DirectiveSpec spec = parse_directive_spec(ordered_json::parse(builtin_directive_spec_json()));
  return spec;
}

void apply_render_config(DirectiveSpec& spec, const ordered_json& config) {
  if (!config.is_object()) {
    return;
  }

  if (config.contains("docs") && config["docs"].is_object() && config["docs"].contains("kinds")
      && config["docs"]["kinds"].is_object()) {
    for (const auto& [name, definition] : config["docs"]["kinds"].items()) {
      if (!definition.is_object()) {
        continue;
      }

      if (auto* existing = const_cast<DocsKind*>(spec.find_kind(name))) {
        layer_kind(*existing, definition, false);
        continue;
      }

      const auto base_name = string_or(definition, "extends", spec.default_kind);
      const auto* base = spec.find_kind(base_name);
      DocsKind kind = base != nullptr ? *base : *spec.find_kind(spec.default_kind);
      kind.name = name;
      layer_kind(kind, definition, false);
      ensure_name_and_summary(kind);
      spec.kinds.push_back(std::move(kind));
    }
  }

  if (config.contains("directives") && config["directives"].is_object() && config["directives"].contains("presets")) {
    add_presets(spec, config["directives"]["presets"]);
  }
}

} // namespace pmdocs::docs
