#pragma once

// `pmdocs facts`: source-backed reference tables (payload-markdown-docs
// proposal, section 6.5). Facts are extracted afresh by every command from the
// sources declared in docs/facts.toml (project extractors run without a shell,
// and the built-in `@fact` marker scanner); bindings are read from the docs'
// docs-table blocks with the same grammar as payload-markdown's renderer.

#include "pmdocs/cli.hpp"
#include "pmdocs/directive_spec.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace CLI {
class App;
}

namespace pmdocs::facts {

// Exit codes of every facts command.
inline constexpr int kExitOk = 0;
inline constexpr int kExitFindings = 1;
inline constexpr int kExitUsage = 2;
inline constexpr int kExitExtraction = 3;

// A failure with the exit code it maps to (2: usage/configuration, 3: extraction).
class FactsError : public std::runtime_error {
public:
  FactsError(int exit_code, const std::string& message) : std::runtime_error{message}, exit_code_{exit_code} {}
  int exit_code() const { return exit_code_; }

private:
  int exit_code_;
};

struct Fact {
  std::string id;
  // Fields with JSON scalar values (no id, no `_` metadata), in printed order.
  nlohmann::ordered_json fields = nlohmann::ordered_json::object();
  // `_`-prefixed metadata as printed (`_source` included).
  nlohmann::ordered_json metadata = nlohmann::ordered_json::object();

  std::optional<std::string> source_location() const;
  const nlohmann::ordered_json* field(std::string_view key) const;
};

using FactMap = std::map<std::string, Fact>;

struct SourceConfig {
  std::string name;
  std::vector<std::string> run;
  std::vector<std::string> scan;
  // scan: the field a marker line's plain literal fills.
  std::string literal = "value";
  int timeout_seconds = 120;
};

struct FactsConfig {
  std::filesystem::path file;
  std::filesystem::path root;
  std::filesystem::path docs;
  std::optional<std::filesystem::path> spec;
  std::vector<SourceConfig> sources;

  const SourceConfig* find_source(std::string_view name) const;
};

struct FactsPaths {
  std::filesystem::path docs = "docs";
  std::optional<std::filesystem::path> config;
  std::optional<std::filesystem::path> root;
};

// Reads facts.toml (strict). Throws FactsError(2).
FactsConfig load_facts_config(const FactsPaths& paths);
FactsConfig parse_facts_config(std::string_view toml, const std::filesystem::path& file, const FactsPaths& paths);

// Extracts every source afresh. Throws FactsError(3) on any failure.
FactMap extract_facts(const FactsConfig& config);

// One extractor's stdout (JSON Lines). Throws FactsError(3).
std::vector<Fact> parse_extractor_output(const std::string& source, std::string_view output);

// The `@fact` markers of one file's text. Throws FactsError(3).
// `literal_field` is the field the line's plain literal fills (facts.toml `literal`).
std::vector<Fact> scan_fact_markers(const std::string& source, const std::string& display_path, std::string_view text, const std::string& literal_field = "value");

// Glob relative to root (`*`, `?`, `**`); sorted relative paths of regular files.
std::vector<std::string> glob_files(const std::filesystem::path& root, std::string_view pattern);

struct FactsCommandOptions {
  std::string command;
  FactsPaths paths;
  bool json = false;
  std::vector<std::string> arguments;
  bool fix = false;
  bool dry_run = false;
  bool exit_code = false;
  std::optional<std::string> kind;
  std::optional<std::string> columns;
};

CommandResult run_facts_command(const FactsCommandOptions& options);

// CLI wiring: adds `facts` and its subcommands to the app; `requested` is set
// when one of them was parsed.
void add_facts_commands(CLI::App& app, FactsCommandOptions& options, bool& requested);
std::string facts_help_text(std::string_view command);

} // namespace pmdocs::facts
