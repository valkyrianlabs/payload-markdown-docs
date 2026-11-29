// Runs payload-markdown's docs-table vectors (contracts/payload-markdown/
// docs-table-vectors.json, published with payload-markdown 1.9.1) against the
// native reader: for every vector, the docs-table blocks pmdocs extracts must
// be the ones the renderer extracts (count, order, every table property, every
// row with its cells, summary, explicit fact and implicit id), and the binding
// diagnostics must have the same codes and lines.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "pmdocs/docs_blocks.hpp"
#include "pmdocs/docs_table.hpp"
#include "pmdocs/markdown_inline.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using json = nlohmann::json;
using ordered_json = nlohmann::ordered_json;
namespace docs = pmdocs::docs;
namespace markdown = pmdocs::markdown;

std::filesystem::path contract_dir() {
  if (const char* configured = std::getenv("PMDOCS_PM_CONTRACT_DIR"); configured != nullptr && *configured != '\0') {
    return configured;
  }

  return std::filesystem::path{__FILE__}.parent_path().parent_path().parent_path() / "contracts" / "payload-markdown";
}

ordered_json load(const std::string& name) {
  const auto path = contract_dir() / name;
  std::ifstream input{path, std::ios::binary};

  if (!input) {
    throw std::runtime_error{"Could not read " + path.string()};
  }

  std::ostringstream out;
  out << input.rdbuf();
  return ordered_json::parse(out.str());
}

// Vectors (or single properties) the native reader cannot match, with the
// reason. The target is none; the test fails if a listed one starts matching.
const std::map<std::string, std::string> kExclusions = {};

// Binding diagnostics the contract requires, and the other model diagnostics
// compared too (the leaf form's docs-table-no-table and the renderer-only
// codes such as nested-directive-marker are not docs-model output).
const std::set<std::string> kBindingCodes = {"invalid-binding", "duplicate-key"};
const std::set<std::string> kInlineCodes = {
  "blank-fact", "malformed-inline-directive", "unknown-inline-attribute", "empty-inline-label",
};
const std::set<std::string> kModelCodes = {
  "docs-table-multiple-tables", "duplicate-entry", "entry-field-conflict", "unknown-kind", "unknown-column",
  "entry-outside-table-with-children", "docs-table-too-deep", "entry-unmatched", "invalid-id", "entry-attribute-typo",
};

json describe_table(const docs::DocsTableModel& model) {
  json table = json::object();

  if (model.caption) {
    table["caption"] = *model.caption;
  }

  table["columns"] = model.columns;
  table["complete"] = model.complete;
  table["form"] = model.form;

  if (model.from) {
    table["from"] = *model.from;
  }

  json headers = json::array();

  for (std::size_t index = 0; index < model.header_fields.size(); ++index) {
    headers.push_back({{"field", model.header_fields[index]}, {"text", index < model.header_texts.size() ? model.header_texts[index] : ""}});
  }

  table["headers"] = headers;

  if (model.id) {
    table["id"] = *model.id;
  }

  json keep = json::array();

  for (const auto& item : model.keep) {
    keep.push_back({{"field", item.field}, {"row", item.row}});
  }

  table["keep"] = keep;
  table["kind"] = model.kind.name;
  table["layout"] = model.layout;

  if (model.place) {
    table["line"] = model.place->line;
  }

  table["omit"] = model.omit;
  std::set<std::string> empty_marks{model.kind.empty.begin(), model.kind.empty.end()};
  json rows = json::array();

  for (const auto& entry : model.entries) {
    json row = json::object();
    json cells = json::object();

    for (const auto& [key, field] : entry.fields) {
      cells[key] = {
        {"blank", field.text.empty()},
        {"empty", field.text.empty() || empty_marks.contains(field.text)},
        {"raw", field.raw},
        {"value", field.text},
      };
    }

    row["cells"] = cells;
    row["depth"] = entry.depth;

    if (entry.fact_raw) {
      json fact = {{"raw", *entry.fact_raw}};

      if (entry.fact) {
        fact["id"] = *entry.fact;
      }

      if (entry.unbound) {
        fact["unbound"] = true;
      }

      row["fact"] = fact;
    }

    if (const auto implicit = docs::implicit_fact_id(model, entry)) {
      row["implicit"] = *implicit;
    }

    row["key"] = entry.key;

    if (entry.place) {
      row["line"] = entry.place->line;
    }

    row["name"] = entry.name;

    if (entry.parent >= 0) {
      row["parent"] = entry.parent;
    }

    row["path"] = entry.path;
    row["source"] = entry.synthetic ? "synthetic" : entry.row ? (entry.entry != nullptr ? "row+entry" : "row") : "entry";

    if (entry.summary) {
      row["summary"] = {{"blank", markdown::js_trim(entry.summary->raw).empty()}, {"raw", entry.summary->raw}};
    }

    rows.push_back(row);
  }

  table["rows"] = rows;

  if (model.tree) {
    table["tree"] = *model.tree;
  }

  return table;
}

void compare(const json& expected, const json& actual, const std::string& where, std::vector<std::string>& problems) {
  if (expected.is_object() && actual.is_object()) {
    std::set<std::string> keys;

    for (const auto& [key, value] : expected.items()) {
      (void)value;
      keys.insert(key);
    }

    for (const auto& [key, value] : actual.items()) {
      (void)value;
      keys.insert(key);
    }

    for (const auto& key : keys) {
      if (!expected.contains(key)) {
        problems.push_back(where + "." + key + ": unexpected " + actual[key].dump());
      } else if (!actual.contains(key)) {
        problems.push_back(where + "." + key + ": missing, expected " + expected[key].dump());
      } else {
        compare(expected[key], actual[key], where + "." + key, problems);
      }
    }

    return;
  }

  if (expected.is_array() && actual.is_array()) {
    if (expected.size() != actual.size()) {
      problems.push_back(where + ": expected " + std::to_string(expected.size()) + " items, got " + std::to_string(actual.size()) + ": " + actual.dump());
      return;
    }

    for (std::size_t index = 0; index < expected.size(); ++index) {
      compare(expected[index], actual[index], where + "[" + std::to_string(index) + "]", problems);
    }

    return;
  }

  if (expected != actual) {
    problems.push_back(where + ": expected " + expected.dump() + ", got " + actual.dump());
  }
}

std::multiset<std::pair<std::string, std::size_t>> diagnostic_pairs(const json& diagnostics, const std::set<std::string>& codes) {
  std::multiset<std::pair<std::string, std::size_t>> pairs;

  for (const auto& diagnostic : diagnostics) {
    const auto code = diagnostic.value("code", "");

    if (codes.contains(code)) {
      pairs.insert({code, diagnostic.value("line", std::size_t{0})});
    }
  }

  return pairs;
}

std::vector<std::string> run_vector(const ordered_json& vector) {
  auto spec = docs::builtin_directive_spec();

  if (vector.contains("config")) {
    docs::apply_render_config(spec, vector["config"]);
  }

  const auto markdown_text = vector["markdown"].get<std::string>();
  const auto extraction = docs::extract_docs_tables(markdown_text, spec);
  std::vector<std::string> problems;
  json actual = json::array();

  for (const auto& table : extraction.tables) {
    actual.push_back(describe_table(table));
  }

  compare(json::parse(vector["tables"].dump()), actual, "tables", problems);

  json inline_facts = json::array();

  for (const auto& fact : extraction.inline_facts) {
    json item = {
      {"blank", fact.blank}, {"column", fact.column}, {"field", fact.field}, {"line", fact.line}, {"raw", fact.raw}, {"value", fact.value},
    };

    if (fact.id) {
      item["id"] = *fact.id;
    }

    inline_facts.push_back(item);
  }

  compare(vector.contains("inlineFacts") ? json::parse(vector["inlineFacts"].dump()) : json::array(), inline_facts, "inlineFacts", problems);

  json actual_diagnostics = json::array();

  for (const auto& report : extraction.diagnostics) {
    json item = {{"code", report.code}, {"message", report.message}};

    if (report.place) {
      item["line"] = report.place->line;
    }

    actual_diagnostics.push_back(item);
  }

  for (const auto* codes : {&kBindingCodes, &kModelCodes, &kInlineCodes}) {
    const auto expected = diagnostic_pairs(json::parse(vector["diagnostics"].dump()), *codes);
    const auto got = diagnostic_pairs(actual_diagnostics, *codes);

    if (expected != got) {
      std::ostringstream message;
      message << "diagnostics" << (codes == &kBindingCodes ? " (binding)" : codes == &kInlineCodes ? " (inline)" : " (model)") << ": expected";

      for (const auto& [code, line] : expected) {
        message << " " << code << "@" << line;
      }

      message << "; got";

      for (const auto& [code, line] : got) {
        message << " " << code << "@" << line;
      }

      problems.push_back(message.str());
    }
  }

  return problems;
}

TEST_CASE("docs-table vectors match payload-markdown's renderer") {
  const auto vectors = load("docs-table-vectors.json");
  REQUIRE(vectors["format"] == "payload-markdown.docs-table-vectors/v1");
  REQUIRE(vectors["vectors"].size() >= 48);

  std::size_t matched = 0;
  std::size_t total = 0;

  for (const auto& vector : vectors["vectors"]) {
    const auto name = vector["name"].get<std::string>();
    ++total;
    const auto problems = run_vector(vector);
    const auto excluded = kExclusions.find(name);

    if (excluded != kExclusions.end()) {
      INFO("vector " << name << " is excluded (" << excluded->second << ") but now matches; remove the exclusion");
      CHECK_FALSE(problems.empty());
      continue;
    }

    if (problems.empty()) {
      ++matched;
      continue;
    }

    std::ostringstream message;
    message << "vector " << name << ":";

    for (const auto& problem : problems) {
      message << "\n  " << problem;
    }

    FAIL_CHECK(message.str());
  }

  MESSAGE("docs-table vectors: " << matched << "/" << total << " matched, " << kExclusions.size() << " excluded");
  CHECK(matched + kExclusions.size() == total);
}

TEST_CASE("the vector harness notices a difference") {
  const auto vectors = load("docs-table-vectors.json");

  for (const auto& vector : vectors["vectors"]) {
    if (vector["name"] != "leaf-form" && vector["name"] != "duplicate-keys") {
      continue;
    }

    auto changed = vector;
    auto markdown_text = changed["markdown"].get<std::string>();
    // leaf-form: a cell value; duplicate-keys: the explicit fact that resolves the duplicate.
    markdown_text.replace(markdown_text.find(vector["name"] == "leaf-form" ? "`n`" : "get-many"), vector["name"] == "leaf-form" ? 3 : 8, vector["name"] == "leaf-form" ? "`m`" : "");
    changed["markdown"] = markdown_text;
    CHECK_FALSE(run_vector(changed).empty());
  }
}

TEST_CASE("the embedded directive spec is the vendored file") {
  const auto vendored = load("directive-spec.json");
  CHECK(ordered_json::parse(docs::builtin_directive_spec_json()) == vendored);
  const auto& spec = docs::builtin_directive_spec();
  CHECK(spec.find_kind("options") != nullptr);
  CHECK(spec.find_directive("docs-table")->leaf_wraps_table);
  CHECK(spec.find_directive("2col")->grid);
  CHECK(spec.find_directive("section")->section);
}

TEST_CASE("comparable values of inline Markdown") {
  const auto value = [](std::string_view source) {
    return markdown::phrasing_to_comparable(markdown::parse_inline(source, {.table_cell = true}));
  };

  CHECK(value("`a \\| b`") == "a | b");
  CHECK(value("*in USD*") == "in USD");
  CHECK(value("**--quiet**") == "--quiet");
  CHECK(value("a &amp; b &#x41; &copy;") == "a & b A \xc2\xa9");
  CHECK(value("\\*not emphasis\\*") == "*not emphasis*");
  CHECK(value("~~gone~~ and ~one~") == "gone and one");
  CHECK(value("[link *text*](https://example.com \"title\")") == "link text");
  CHECK(value("![alt `x`](i.png)") == "alt x");
  CHECK(value("a <span>b</span> c") == "a b c");
  CHECK(value("<https://example.com>") == "https://example.com");
  CHECK(value("`unclosed") == "`unclosed");
  CHECK(value("**a* b") == "*a b");
  CHECK(value("snake_case_name") == "snake_case_name");
  CHECK(value("__init__") == "init");
  CHECK(value("[x]") == "[x]");
  CHECK(markdown::name_cell_to_comparable(markdown::parse_inline("set <remote>")) == "set <remote>");
  CHECK(markdown::reference_label_to_text("set <remote> `--x`") == "set <remote> --x");
  CHECK(markdown::attribute_to_comparable("*a*  b") == "a b");
  CHECK(markdown::decode_directive_attribute_value("a\\\"b &amp; c", '"') == "a\"b & c");
}

std::vector<docs::DocsTableModel> tables_of(const docs::DirectiveSpec& spec, std::string_view markdown_text) {
  return docs::extract_docs_tables(markdown_text, spec).tables;
}

TEST_CASE("block structure beyond the vectors") {
  const auto& spec = docs::builtin_directive_spec();
  const auto tables = [&](std::string_view markdown_text) { return docs::extract_docs_tables(markdown_text, spec).tables; };

  // A fence inside an entry body hides its markers; the entry keeps its rows.
  {
    const auto found = tables(":::docs-table{from=\"cli:x\"}\n:::entry[a]\nA.\n\n```md\n:::\n:::entry[b]\n```\n:::\n:::entry[c]\nC.\n:::\n:::\n");
    REQUIRE(found.size() == 1);
    REQUIRE(found[0].entries.size() == 2);
    CHECK(found[0].entries[0].name == "a");
    CHECK(found[0].entries[1].name == "c");
  }

  // Frontmatter is skipped; lines are the file's own.
  {
    const auto found = tables("---\ntitle: T\n---\n\n::docs-table{kind=\"env\"}\n| A | B |\n| - | - |\n| `X` | y |\n");
    REQUIRE(found.size() == 1);
    CHECK(found[0].place->line == 5);
    CHECK(found[0].entries[0].place->line == 8);
  }

  // An HTML block swallows the lines up to a blank line.
  CHECK(tables("<div>\n::docs-table\n| A | B |\n| - | - |\n| a | b |\n</div>\n").empty());

  // A heading underline turns the marker paragraph into a heading.
  CHECK(tables("::docs-table\n---\n\n| A | B |\n| - | - |\n| a | b |\n").empty());

  // Indented code is not a marker; a blockquote holds its markers.
  CHECK(tables("    ::docs-table\n| A | B |\n| - | - |\n| a | b |\n").empty());
  CHECK(tables("> ::docs-table\n> | A | B |\n> | - | - |\n> | a | b |\n").empty());

  // Cells: escaped pipes, a trailing cell without its pipe, fewer cells than headers.
  {
    const auto found = tables("::docs-table\n| A | B | C |\n| - | - | - |\n| a | `x\\|y` | z\n| b |\n");
    REQUIRE(found.size() == 1);
    REQUIRE(found[0].entries.size() == 2);
    CHECK(docs::find_field(found[0].entries[0].fields, "b")->text == "x|y");
    CHECK(docs::find_field(found[0].entries[0].fields, "c")->text == "z");
    CHECK(docs::find_field(found[0].entries[1].fields, "c")->raw.empty());
  }

  // The unbound marker: no explicit, no implicit id, no duplicate-key.
  {
    const auto extraction = docs::extract_docs_tables("::docs-table{from=\"cli:x\"}\n| A | fact |\n| - | - |\n| `set <a>` | - |\n| `set <b>` | |\n", spec);
    REQUIRE(extraction.tables.size() == 1);
    const auto& rows = extraction.tables[0].entries;
    CHECK(rows[0].unbound);
    CHECK_FALSE(rows[0].fact);
    CHECK_FALSE(docs::implicit_fact_id(extraction.tables[0], rows[0]));
    CHECK(*docs::implicit_fact_id(extraction.tables[0], rows[1]) == "cli:x set");
    CHECK(extraction.diagnostics.empty());
  }
}

TEST_CASE("inline directives beyond the vectors") {
  const auto& spec = docs::builtin_directive_spec();
  const auto facts = [&](std::string_view markdown_text) { return docs::extract_docs_tables(markdown_text, spec).inline_facts; };

  // Nested roles; a label continuing on the next line of its paragraph.
  {
    const auto found = facts(":ref[:fact[1]{id=\"a:b\"}] and :fact[two\nwords]{id=\"a:c\"}\n");
    REQUIRE(found.size() == 2);
    CHECK(found[0].value == "1");
    CHECK(found[1].value == "two words");
    CHECK(found[1].line == 1);
  }

  // Not prose: fences, code spans, raw HTML, autolinks, link text kept, marker lines.
  CHECK(facts("```\n:fact[1]{id=\"a:b\"}\n```\n").empty());
  CHECK(facts("<span title=\":fact[1]{id='a:b'}\">x</span>\n").empty());
  CHECK(facts("<https://x.example/:fact[1]>\n").empty());
  CHECK(facts(":fact[x](https://example.com)\n").empty());
  CHECK(facts("10:fact[1]{id=\"a:b\"} &#58;fact[2]{id=\"a:b\"}\n").empty());

  // Nested containers keep document lines and columns.
  {
    const auto found = facts("> - item :fact[*on*]{id=\"a:b\" field=\"enabled\"}\n");
    REQUIRE(found.size() == 1);
    CHECK(found[0].column == 10);
    CHECK(found[0].field == "enabled");
    CHECK(found[0].value == "on");
    CHECK(found[0].raw == ":fact[*on*]{id=\"a:b\" field=\"enabled\"}");
  }

  // The attribute block must close on its line.
  {
    const auto extraction = docs::extract_docs_tables(":fact[1]{id=\"a:b\"\nx}\n", spec);
    CHECK(extraction.inline_facts.empty());
    REQUIRE(extraction.diagnostics.size() == 1);
    CHECK(extraction.diagnostics[0].code == "malformed-inline-directive");
  }

  // A role in a cell is its label's text; a role that needs a label and has none stays text.
  {
    const auto found = tables_of(spec, "::docs-table\n| A | B |\n| - | - |\n| a | :kbd[Ctrl+C] :kbd[] |\n");
    REQUIRE(found.size() == 1);
    CHECK(docs::find_field(found[0].entries[0].fields, "b")->text == "Ctrl+C :kbd[]");
  }
}

TEST_CASE("directive attribute lines") {
  const auto parsed = docs::parse_directive_line(":::entry[set <remote>]{#id .x type=\"a|b\" required kind='option'}");
  REQUIRE(parsed);
  CHECK(parsed->name == "entry");
  CHECK(*parsed->raw_label == "set <remote>");
  CHECK(*parsed->attributes.get("id") == "id");
  CHECK(*parsed->attributes.get("class") == "x");
  CHECK(*parsed->attributes.get("type") == "a|b");
  CHECK(*parsed->attributes.get("required") == "true");
  CHECK(*parsed->attributes.get("kind") == "option");
  CHECK(docs::has_unclosed_directive_attribute_block("::docs-table{"));
  CHECK_FALSE(docs::has_unclosed_directive_attribute_block("::docs-table{a=\"}\"}"));
  CHECK_FALSE(docs::parse_container_line(":::docs-table some prose", docs::builtin_directive_spec()));
  CHECK(docs::parse_container_line(":::docs-table{kind=\"x\"}", docs::builtin_directive_spec()));
}

} // namespace
