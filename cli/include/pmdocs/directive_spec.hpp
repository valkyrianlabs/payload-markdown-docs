#pragma once

// payload-markdown's directive spec (contracts/payload-markdown/directive-spec.json,
// embedded at build time): the directives, their close markers, presets, and the
// reference-table kinds `pmdocs facts` reads docs tables with.

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pmdocs::docs {

struct KindField {
  std::vector<std::string> aliases;
  bool inline_field = false;
  std::string label;
  bool prose = false;
  // badge, boolean, code, markdown or type.
  std::string render = "markdown";
};

struct EntryKindRule {
  std::string kind;
  std::string prefix;
};

struct DocsKind {
  std::string name;
  std::optional<std::vector<std::string>> columns;
  std::string description;
  std::vector<std::string> empty;
  std::string entry = "entry";
  std::vector<EntryKindRule> entry_kinds;
  // In the spec's order; "*" sets the rendering of fields the kind does not list.
  std::vector<std::pair<std::string, KindField>> fields;
  std::string layout = "table";
  std::optional<std::string> tree;

  const KindField* find_field(std::string_view key) const;
  bool has_field(std::string_view key) const;
};

struct DirectiveInfo {
  std::string name;
  bool container = false;
  bool leaf = false;
  // The leaf form wraps the next block (`::docs-table` above a pipe table).
  bool leaf_wraps_table = false;
  bool supports_attributes = true;
  bool grid = false;
  bool section = false;
  bool cell = false;
};

struct DirectivePreset {
  std::string use;
  // Serialized attributes inserted before the authored ones (presets.ts).
  std::string attributes;
};

struct DirectiveSpec {
  std::vector<DirectiveInfo> directives;
  std::vector<DocsKind> kinds;
  std::string default_kind = "generic";
  std::vector<std::pair<std::string, DirectivePreset>> presets;
  std::vector<std::string> entry_reserved_attributes;
  int spec_version = 0;

  const DirectiveInfo* find_directive(std::string_view name) const;
  const DocsKind* find_kind(std::string_view name) const;
  const DirectivePreset* find_preset(std::string_view name) const;
  // A kind name, else a kind whose entry or entry-kind rule names it (findDocsKindForEntry).
  const DocsKind* find_kind_for_entry(std::string_view value) const;
};

// Reads a directive-spec.json (payload-markdown's published shape). Throws
// std::runtime_error naming what is wrong.
DirectiveSpec parse_directive_spec(const nlohmann::ordered_json& spec);
// The spec vendored in contracts/payload-markdown/, embedded in the binary.
const DirectiveSpec& builtin_directive_spec();
std::string_view builtin_directive_spec_json();

// Applies payload-markdown render config (`{ docs: { kinds }, directives: { presets } }`)
// the way the renderer does: kinds are layered over the spec's kinds (a new kind
// extends `extends`, default generic), presets are validated and serialized.
void apply_render_config(DirectiveSpec& spec, const nlohmann::ordered_json& config);

} // namespace pmdocs::docs
