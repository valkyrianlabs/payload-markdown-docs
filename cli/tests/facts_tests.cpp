// Unit tests of `pmdocs facts`: facts.toml, the @fact scanner, extractor
// failures (exit 3, nothing reported or written), the comparison rules
// (absent versus explicit values), fill / --fix / --dry-run edits (byte-exact,
// CRLF), complete / omit and unused.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "pmdocs/cli.hpp"
#include "pmdocs/facts.hpp"

#include <nlohmann/json.hpp>

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace facts = pmdocs::facts;

class Project {
public:
  Project() {
    static int counter = 0;
    root_ = fs::temp_directory_path() / ("pmdocs-facts-" + std::to_string(::getpid()) + "-" + std::to_string(counter++));
    fs::remove_all(root_);
    fs::create_directories(root_ / "docs");
  }

  ~Project() {
    std::error_code error;
    fs::remove_all(root_, error);
  }

  Project(const Project&) = delete;
  Project& operator=(const Project&) = delete;

  void write(const std::string& relative, std::string_view content) const {
    const auto path = root_ / relative;
    fs::create_directories(path.parent_path());
    std::ofstream output{path, std::ios::binary | std::ios::trunc};
    output << content;
  }

  std::string read(const std::string& relative) const {
    std::ifstream input{root_ / relative, std::ios::binary};
    std::ostringstream out;
    out << input.rdbuf();
    return out.str();
  }

  // A source "cli" printing `output` with sh.
  void cli_source(std::string_view output, std::string_view extra = {}) const {
    write("tools/cli.sh", std::string{"cat <<'JSON'\n"} + std::string{output} + "JSON\n" + std::string{extra});
    write("docs/facts.toml", "[[source]]\nname = \"cli\"\nrun = [\"sh\", \"tools/cli.sh\"]\ntimeout = 5\n");
  }

  pmdocs::CommandResult run(const std::string& command, std::vector<std::string> arguments = {}, bool fix = false, bool dry_run = false, bool json = false) const {
    facts::FactsCommandOptions options;
    options.command = command;
    options.paths.docs = root_ / "docs";
    options.arguments = std::move(arguments);
    options.fix = fix;
    options.dry_run = dry_run;
    options.json = json;
    return facts::run_facts_command(options);
  }

  const fs::path& root() const { return root_; }

private:
  fs::path root_;
};

const char* kOptions =
  "{\"id\":\"cli:x --mode\",\"kind\":\"option\",\"type\":\"off|on\",\"default\":null,\"summary\":\"Mode.\"}\n"
  "{\"id\":\"cli:x --yes\",\"kind\":\"option\",\"type\":\"flag\",\"default\":false}\n"
  "{\"id\":\"cli:x --count\",\"kind\":\"option\",\"type\":\"n\",\"default\":3}\n"
  "{\"id\":\"cli:x --version\",\"kind\":\"option\",\"since\":\"1.10\"}\n"
  "{\"id\":\"cli:x --json\",\"kind\":\"option\",\"type\":\"flag\"}\n";

int expect_error(std::string_view toml) {
  try {
    facts::parse_facts_config(toml, "docs/facts.toml", {});
  } catch (const facts::FactsError& error) {
    return error.exit_code();
  }

  return 0;
}

std::string error_message(std::string_view toml) {
  try {
    facts::parse_facts_config(toml, "docs/facts.toml", {});
  } catch (const facts::FactsError& error) {
    return error.what();
  }

  return {};
}

} // namespace

TEST_CASE("facts.toml is strict") {
  const auto config = facts::parse_facts_config(
    "root = \"..\"\nspec = \"spec.json\"\n[[source]]\nname = \"cli\"\nrun = [\"python3\", \"x.py\"]\ntimeout = 9\n[[source]]\nname = \"config\"\nscan = [\"src/**/*.hpp\"]\n",
    "/p/docs/facts.toml", {.docs = "/p/docs"});
  CHECK(config.root == fs::path{"/p"});
  CHECK(*config.spec == fs::path{"/p/docs/spec.json"});
  REQUIRE(config.sources.size() == 2);
  CHECK(config.sources[0].timeout_seconds == 9);
  CHECK(config.sources[1].timeout_seconds == 120);
  CHECK(config.sources[1].scan.front() == "src/**/*.hpp");

  CHECK(expect_error("rot = \"..\"\n[[source]]\nname=\"a\"\nrun=[\"x\"]\n") == 2);
  CHECK(error_message("rot = \"..\"\n[[source]]\nname=\"a\"\nrun=[\"x\"]\n").find("unknown key \"rot\"") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\nrun=[\"x\"]\nshell=true\n").find("unknown key \"shell\"") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\nrun=[\"x\"]\nscan=[\"y\"]\n").find("exactly one of run") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\n").find("exactly one of run") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\nrun=[]\n").find("run must not be empty") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\nscan=[]\n").find("scan must not be empty") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\nrun=[\"x\"]\n[[source]]\nname=\"a\"\nscan=[\"y\"]\n").find("declared twice") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"-a\"\nrun=[\"x\"]\n").find("must match") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\nrun=[\"x\"]\ntimeout=0\n").find("timeout") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\nscan=[\"../x\"]\n").find("relative to root") != std::string::npos);
  CHECK(error_message("root = \"..\"\n").find("no [[source]]") != std::string::npos);
  CHECK(error_message("[[source]\n").find("line 1") != std::string::npos);
}

TEST_CASE("a missing facts.toml is exit 2 with a hint") {
  Project project;
  const auto result = project.run("ls");
  CHECK(result.exit_code == 2);
  CHECK(result.stdout_text.empty());
  CHECK(result.stderr_text.find("facts.toml") != std::string::npos);
}

TEST_CASE("the @fact scanner reads ids, pairs and plain literals") {
  const auto found = facts::scan_fact_markers("config", "src/c.hpp",
    "uint32_t max_parts = 4;            // @fact config:transfer.max_parts\n"
    "rhs.port = node[\"port\"].as<uint16_t>(8080);  // @fact config:ws.port default=8080\n"
    "auto chunk = 64ull << 20;          // @fact config:chunk value=67108864\n"
    "unsigned n = 4u;                   // @fact config:n\n"
    "name: \"orbit\"  # @fact config:name label=\"The \\\"name\\\"\" on=true off=false none=null ratio=0.5 word=hello\n"
    "<!-- @fact config:html note=x -->\n"
    "/* @fact config:block a=1 */\n"
    "x = -1.5, // @fact config:neg\n"
    "mode = '0750'; // @fact config:mode\n"
    "octal = 0750; // @fact config:octal\n"
    "nothing here @factory\n");
  REQUIRE(found.size() == 10);
  CHECK(found[0].id == "config:transfer.max_parts");
  CHECK(found[0].fields["value"] == 4);
  CHECK(*found[0].source_location() == "src/c.hpp:1");
  CHECK(found[1].fields["default"] == 8080);
  CHECK_FALSE(found[1].fields.contains("value"));
  CHECK(found[2].fields["value"] == 67108864);
  CHECK_FALSE(found[3].fields.contains("value"));
  CHECK(found[4].fields["value"] == "orbit");
  CHECK(found[4].fields["label"] == "The \"name\"");
  CHECK(found[4].fields["on"] == true);
  CHECK(found[4].fields["off"] == false);
  CHECK(found[4].fields["none"].is_null());
  CHECK(found[4].fields["ratio"] == 0.5);
  CHECK(found[4].fields["word"] == "hello");
  CHECK(found[5].fields["note"] == "x");
  CHECK(found[5].fields.size() == 1);
  CHECK(found[6].fields["a"] == 1);
  CHECK(found[7].fields["value"] == -1.5);
  CHECK(found[8].fields["value"] == "0750");
  CHECK_FALSE(found[9].fields.contains("value"));

  const auto fails = [](std::string_view text) {
    try {
      facts::scan_fact_markers("config", "f", text);
    } catch (const facts::FactsError& error) {
      return error.exit_code() == 3 && std::string{error.what()}.find("f:1") != std::string::npos;
    }

    return false;
  };

  CHECK(fails("// @fact other:x\n"));
  CHECK(fails("// @fact config:\n"));
  CHECK(fails("// @fact config:x some prose\n"));
  CHECK(fails("// @fact config:x a=\"open\n"));
  CHECK(fails("// @fact config:x a=1 a=2\n"));
}

TEST_CASE("extractor output is strict JSON Lines") {
  const auto parsed = facts::parse_extractor_output("cli", "\n{\"id\":\"cli:a\",\"x\":1,\"_source\":\"a.c:3\",\"_note\":[1]}\n  \n{\"id\":\"cli:b\"}\n");
  REQUIRE(parsed.size() == 2);
  CHECK(parsed[0].fields.size() == 1);
  CHECK(*parsed[0].source_location() == "a.c:3");

  const auto message = [](std::string_view output) {
    try {
      facts::parse_extractor_output("cli", output);
    } catch (const facts::FactsError& error) {
      CHECK(error.exit_code() == 3);
      return std::string{error.what()};
    }

    return std::string{};
  };

  CHECK(message("").find("printed no facts") != std::string::npos);
  CHECK(message("{\"id\":\"cli:a\"}\nnot json\n").find("line 2") != std::string::npos);
  CHECK(message("{\"id\":\"cli:a\"}\n{\"id\":\"cli:a\"}\n").find("duplicate id") != std::string::npos);
  CHECK(message("{\"id\":\"cfg:a\"}\n").find("must be a full fact id starting with \"cli:\"") != std::string::npos);
  CHECK(message("{\"id\":\"cli:a\",\"v\":[1]}\n").find("JSON scalars") != std::string::npos);
  CHECK(message("{\"id\":\"cli:a\",\"v\":{}}\n").find("an object") != std::string::npos);
  CHECK(message("[1]\n").find("not a JSON object") != std::string::npos);
  CHECK(message("{\"x\":1}\n").find("no string \"id\"") != std::string::npos);
}

TEST_CASE("every extractor failure is exit 3 with nothing reported or written") {
  const std::string page =
    "::docs-table{kind=\"options\" from=\"cli:x\"}\n| Option | Default |\n| --- | --- |\n| `--count` | |\n";

  struct Case {
    std::string name;
    std::string script;
    std::string expected;
  };

  const std::vector<Case> cases = {
    {"non-zero exit", "echo '{\"id\":\"cli:x --count\",\"default\":3}'\necho oops >&2\nexit 4\n", "exited with status 4"},
    {"empty output", "true\n", "printed no facts"},
    {"malformed line", "echo '{\"id\":\"cli:x --count\"}'\necho '{broken'\n", "line 2"},
    {"duplicate id", "echo '{\"id\":\"cli:x --count\"}'\necho '{\"id\":\"cli:x --count\"}'\n", "duplicate id"},
    {"timeout", "echo '{\"id\":\"cli:x --count\",\"default\":3}'\nsleep 5\n", "timed out after 1 s"},
  };

  for (const auto& item : cases) {
    CAPTURE(item.name);
    Project project;
    project.write("tools/cli.sh", item.script);
    project.write("docs/facts.toml", "[[source]]\nname = \"cli\"\nrun = [\"sh\", \"tools/cli.sh\"]\ntimeout = 1\n");
    project.write("docs/page.md", page);

    for (const std::string command : {"check", "fill", "ls", "export", "unused"}) {
      CAPTURE(command);
      const auto result = project.run(command);
      CHECK(result.exit_code == 3);
      CHECK(result.stdout_text.empty());
      CHECK(result.stderr_text.find(item.expected) != std::string::npos);
    }

    CHECK(project.read("docs/page.md") == page);
  }

  Project missing;
  missing.write("docs/facts.toml", "[[source]]\nname = \"cli\"\nrun = [\"pmdocs-no-such-extractor\"]\n");
  const auto result = missing.run("check");
  CHECK(result.exit_code == 3);
  CHECK(result.stdout_text.empty());
  CHECK(result.stderr_text.find("program not found") != std::string::npos);

  Project stale;
  stale.write("docs/facts.toml", "[[source]]\nname = \"config\"\nscan = [\"src/*.hpp\"]\n");
  CHECK(stale.run("export").exit_code == 3);
}

TEST_CASE("extractors run without a shell, in root, with the facts environment") {
  Project project;
  project.write("tools/env.sh", "printf '{\"id\":\"cli:env\",\"root\":\"%s\",\"source\":\"%s\",\"cwd\":\"%s\",\"arg\":\"%s\"}\\n' \"$PMDOCS_FACTS_ROOT\" \"$PMDOCS_FACTS_SOURCE\" \"$(pwd)\" \"$1\"\n");
  project.write("docs/facts.toml", "[[source]]\nname = \"cli\"\nrun = [\"sh\", \"tools/env.sh\", \"a b;$(echo x)\"]\n");
  const auto result = project.run("export");
  REQUIRE(result.exit_code == 0);
  const auto fact = nlohmann::json::parse(result.stdout_text);
  const auto root = fs::weakly_canonical(project.root()).string();
  CHECK(fs::weakly_canonical(fact["cwd"].get<std::string>()).string() == root);
  CHECK(fs::weakly_canonical(fact["root"].get<std::string>()).string() == root);
  CHECK(fact["source"] == "cli");
  CHECK(fact["arg"] == "a b;$(echo x)");
}

TEST_CASE("check: absent fields are the author's, explicit values are checked") {
  Project project;
  project.cli_source(kOptions);
  project.write("docs/page.md",
    "::docs-table{kind=\"options\" from=\"cli:x\"}\n"
    "| Option | Type | Default | Since | Summary |\n"
    "| --- | --- | --- | --- | --- |\n"
    "| `--mode` | `off\\|on` | — | anything | Whatever the author says. |\n"
    "| `--yes` | `flag` | no | | |\n"
    "| `--count` | `n` | `3.0` | | |\n"
    "| `--version` | | | `1.10` | |\n"
    "| `--json` | `flag` | `false` | | |\n");
  const auto clean = project.run("check");
  CHECK(clean.exit_code == 0);
  CHECK(clean.stdout_text.find("0 errors") != std::string::npos);
  // --json has no default in the source: the cell is the author's, no note either.
  CHECK(clean.stdout_text.find("fillable") == std::string::npos);

  project.write("docs/page.md",
    "::docs-table{kind=\"options\" from=\"cli:x\"}\n"
    "| Option | Type | Default | Since |\n"
    "| --- | --- | --- | --- |\n"
    "| `--mode` | `off\\|on` | `off` | |\n"
    "| `--yes` | `flag` | `true` | |\n"
    "| `--count` | `n` | | |\n"
    "| `--version` | | | `1.1` |\n");
  const auto drift = project.run("check");
  CHECK(drift.exit_code == 1);
  CHECK(drift.stdout_text.find("page.md:4:") != std::string::npos);
  CHECK(drift.stdout_text.find("drift: --mode default: the docs say \"off\", the source says null") != std::string::npos);
  CHECK(drift.stdout_text.find("drift: --yes default") != std::string::npos);
  CHECK(drift.stdout_text.find("drift: --version since: the docs say \"1.1\", the source says \"1.10\"") != std::string::npos);
  CHECK(drift.stdout_text.find("fill by hand") == std::string::npos);
  CHECK(drift.stdout_text.find("fillable: --count default is blank; the source has 3") != std::string::npos);
  CHECK(drift.stdout_text.find("fix the source registry") != std::string::npos);
  // Errors before notes.
  CHECK(drift.stdout_text.find("drift") < drift.stdout_text.find("fillable"));

  const auto json = project.run("check", {}, false, false, true);
  CHECK(json.exit_code == 1);
  const auto report = nlohmann::json::parse(json.stdout_text);
  CHECK(report["ok"] == false);
  CHECK(report["errors"] == 3);
  CHECK(report["notes"] == 1);

  project.write("docs/page.md",
    "::docs-table{kind=\"options\" from=\"cli:x\" keep=\"--mode:default\"}\n"
    "| Option | Default |\n"
    "| --- | --- |\n"
    "| `--mode` | `off` |\n");
  CHECK(project.run("check").exit_code == 0);
}

TEST_CASE("check: unknown facts and sources, binding diagnostics, the unbound marker") {
  Project project;
  project.cli_source(kOptions);
  project.write("docs/page.md",
    "::docs-table{kind=\"options\" from=\"cli:x\"}\n"
    "| Option | Default | fact |\n"
    "| --- | --- | --- |\n"
    "| `--typo` | | |\n"
    "| Mine | | - |\n"
    "| Other | | `api:GET /x` |\n"
    "| `set <a>` | | |\n"
    "| `set <b>` | | |\n"
    "\n"
    "::docs-table{from=\"nocolon\"}\n"
    "| A | B |\n"
    "| - | - |\n"
    "| a | b |\n");
  const auto result = project.run("check");
  CHECK(result.exit_code == 1);
  CHECK(result.stdout_text.find("page.md:4:1: unknown-fact: Row \"--typo\" binds \"cli:x --typo\" (implicit: from=\"cli:x\" + key \"--typo\")") != std::string::npos);
  CHECK(result.stdout_text.find("fact \"-\"") != std::string::npos);
  CHECK(result.stdout_text.find("Mine") == std::string::npos);
  CHECK(result.stdout_text.find("unknown-source: Row \"Other\" binds \"api:GET /x\"") != std::string::npos);
  CHECK(result.stdout_text.find("duplicate-key") != std::string::npos);
  CHECK(result.stdout_text.find("page.md:10:1: invalid-binding") != std::string::npos);
}

TEST_CASE("fill writes blank cells, --fix drifted ones, byte-exact, CRLF kept") {
  Project project;
  project.cli_source(kOptions);
  const std::string page =
    "Intro.\r\n"
    "\r\n"
    "::docs-table{kind=\"options\" from=\"cli:x\" keep=\"--version:since\"}\r\n"
    "| Option   | Type | Default | Since | Summary |\r\n"
    "|:---------|------|---------|-------|---------|\r\n"
    "| `--mode` |      |         |       |         |\r\n"
    "| `--yes`  | `flag` | `true` |     | Keep me. |\r\n"
    "| `--count` | `n` | `4`     |       | |\r\n"
    "| `--version` | | | `9` | |\r\n"
    "\r\n"
    ":::entry[--json]{fact=\"cli:x --json\" type=\"\"}\r\n"
    "Body.\r\n"
    ":::\r\n";
  project.write("docs/page.md", page);

  const auto dry = project.run("fill", {}, true, true);
  CHECK(dry.exit_code == 0);
  CHECK(dry.stdout_text.find("would fill --mode type = `off\\|on`") != std::string::npos);
  CHECK(project.read("docs/page.md") == page);

  const auto filled = project.run("fill");
  CHECK(filled.exit_code == 0);
  CHECK(filled.stdout_text.find("page.md:6: fill --mode type = `off\\|on`") != std::string::npos);
  CHECK(filled.stdout_text.find("page.md:6: fill --mode summary = Mode.") != std::string::npos);
  CHECK(filled.stdout_text.find("--yes default") == std::string::npos);
  CHECK(project.read("docs/page.md") ==
    "Intro.\r\n"
    "\r\n"
    "::docs-table{kind=\"options\" from=\"cli:x\" keep=\"--version:since\"}\r\n"
    "| Option   | Type | Default | Since | Summary |\r\n"
    "|:---------|------|---------|-------|---------|\r\n"
    "| `--mode` | `off\\|on` |         |       | Mode. |\r\n"
    "| `--yes`  | `flag` | `true` |     | Keep me. |\r\n"
    "| `--count` | `n` | `4`     |       | |\r\n"
    "| `--version` | | | `9` | |\r\n"
    "\r\n"
    ":::entry[--json]{fact=\"cli:x --json\" type=\"flag\"}\r\n"
    "Body.\r\n"
    ":::\r\n");

  const auto fixed = project.run("fill", {}, true);
  CHECK(fixed.exit_code == 0);
  CHECK(fixed.stdout_text.find("fix --yes default: `true` -> no") != std::string::npos);
  CHECK(fixed.stdout_text.find("fix --count default: `4` -> `3`") != std::string::npos);
  CHECK(fixed.stdout_text.find("--version") == std::string::npos);
  CHECK(fixed.stdout_text.find("Keep me") == std::string::npos);
  const auto after = project.read("docs/page.md");
  CHECK(after.find("| `--yes`  | `flag` | no |     | Keep me. |\r\n") != std::string::npos);
  CHECK(after.find("| `--count` | `n` | `3`     |       | |\r\n") != std::string::npos);
  CHECK(after.find("| `--version` | | | `9` | |\r\n") != std::string::npos);
  CHECK(project.run("check").exit_code == 0);
}

TEST_CASE("fill keeps a missing trailing newline and reports what it cannot write") {
  Project project;
  project.cli_source(kOptions);
  project.write("docs/page.md",
    ":::docs-table{kind=\"options\" from=\"cli:x\"}\n"
    ":::entry[--mode]{\n  type=\"\"\n}\nMode.\n:::\n"
    ":::entry[--count]{default=\"9\"}\nCount.\n:::\n"
    ":::\n"
    "\n"
    "::docs-table{kind=\"options\" from=\"cli:x\"}\n| Option | Type |\n| --- | --- |\n| `--yes` | |");
  const auto result = project.run("fill", {}, true);
  CHECK(result.exit_code == 0);
  CHECK(result.stdout_text.find("fill by hand: --mode type") != std::string::npos);
  CHECK(result.stdout_text.find("fill by hand: --count default") != std::string::npos);
  CHECK(project.read("docs/page.md").ends_with("| `--yes` | `flag` |"));
}

TEST_CASE("complete tables, omit and unused") {
  Project project;
  project.cli_source(kOptions + std::string{"{\"id\":\"cli:x sub\",\"kind\":\"command\"}\n{\"id\":\"cli:x sub --deep\",\"kind\":\"option\"}\n"});
  project.write("docs/page.md",
    "::docs-table{kind=\"options\" from=\"cli:x\" complete omit=\"--json\"}\n"
    "| Option | Default |\n"
    "| --- | --- |\n"
    "| `--mode` | |\n"
    "| `--yes` | |\n");
  const auto result = project.run("check");
  CHECK(result.exit_code == 1);
  CHECK(result.stdout_text.find("page.md:1:1: incomplete: ") != std::string::npos);
  CHECK(result.stdout_text.find("does not list 2 of 4 source rows: --count, --version") != std::string::npos);

  const auto unused = project.run("unused");
  CHECK(unused.exit_code == 0);
  CHECK(unused.stdout_text.find("cli:x --count") != std::string::npos);
  CHECK(unused.stdout_text.find("cli:x sub --deep") != std::string::npos);
  CHECK(unused.stdout_text.find("cli:x --json") == std::string::npos);
  CHECK(unused.stdout_text.find("cli:x --mode") == std::string::npos);

  facts::FactsCommandOptions options;
  options.command = "unused";
  options.paths.docs = project.root() / "docs";
  options.exit_code = true;
  options.arguments = {"cli:x sub"};
  const auto gated = facts::run_facts_command(options);
  CHECK(gated.exit_code == 1);
  CHECK(gated.stdout_text.find("cli:x --count") == std::string::npos);

  project.write("docs/page.md",
    "::docs-table{kind=\"options\" from=\"cli:x\" complete omit=\"--json\"}\n"
    "| Option | Default |\n"
    "| --- | --- |\n"
    "| `--mode` | |\n| `--yes` | |\n| `--count` | |\n| `--version` | |\n");
  CHECK(project.run("check").exit_code == 0);
}

TEST_CASE("ls, show, scaffold and export") {
  Project project;
  project.cli_source(kOptions);
  project.write("docs/page.md", "::docs-table{kind=\"options\" from=\"cli:x\"}\n| Option | Default |\n| --- | --- |\n| `--count` | `3` |\n");

  const auto ls = project.run("ls", {"cli:x --c"});
  CHECK(ls.exit_code == 0);
  CHECK(ls.stdout_text == "cli:x --count\n");

  const auto show = project.run("show", {"cli:x --count"});
  CHECK(show.exit_code == 0);
  CHECK(show.stdout_text.find("default  3") != std::string::npos);
  CHECK(show.stdout_text.find("page.md:4 (implicit)") != std::string::npos);
  CHECK(project.run("show", {"cli:x --nope"}).exit_code == 1);

  const auto scaffold = project.run("scaffold", {"cli:x"});
  CHECK(scaffold.exit_code == 0);
  CHECK(scaffold.stdout_text.find("::docs-table[x]{kind=\"options\" from=\"cli:x\"}\n| Name | Type | Default | Since | Summary |\n") == 0);
  CHECK(scaffold.stdout_text.find("| `--mode` | `off\\|on` | | | Mode. |\n") != std::string::npos);
  CHECK(scaffold.stdout_text.find("| `--yes` | `flag` | no | | |\n") != std::string::npos);

  const auto exported = project.run("export");
  CHECK(exported.exit_code == 0);
  CHECK(nlohmann::json::parse(exported.stdout_text.substr(0, exported.stdout_text.find('\n')))["id"] == "cli:x --count");
  CHECK(nlohmann::json::parse(project.run("export", {}, false, false, true).stdout_text).size() == 5);
}

TEST_CASE("the CLI surface") {
  const auto help = pmdocs::run({"facts", "--help"});
  CHECK(help.exit_code == 0);
  CHECK(help.stdout_text.find("pmdocs facts check") != std::string::npos);
  CHECK(pmdocs::run({"facts", "check", "--help"}).stdout_text.find("The CI gate") != std::string::npos);
  CHECK(pmdocs::run({"facts"}).stdout_text.find("pmdocs facts ls") != std::string::npos);
  CHECK(pmdocs::run({"facts", "show"}).exit_code != 0);
  CHECK(pmdocs::run({"--help"}).stdout_text.find("facts") != std::string::npos);
}

TEST_CASE("scan sources: literal names the field a marker line's literal fills") {
  const auto config = facts::parse_facts_config("[[source]]\nname = \"config\"\nscan = [\"src/config.hpp\"]\nliteral = \"default\"\n", "/p/docs/facts.toml", {.docs = "/p/docs"});
  CHECK(config.sources.front().literal == "default");
  CHECK(facts::parse_facts_config("[[source]]\nname = \"c\"\nscan = [\"x\"]\n", "/p/docs/facts.toml", {.docs = "/p/docs"}).sources.front().literal == "value");
  CHECK(error_message("[[source]]\nname=\"a\"\nrun=[\"x\"]\nliteral=\"default\"\n").find("scan sources only") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\nscan=[\"x\"]\nliteral=\"id\"\n").find("literal must be a field name") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\nscan=[\"x\"]\nliteral=\"_x\"\n").find("literal must be a field name") != std::string::npos);
  CHECK(error_message("[[source]]\nname=\"a\"\nscan=[\"x\"]\nliteral=\"two words\"\n").find("literal must be a field name") != std::string::npos);

  const auto found = facts::scan_fact_markers("config", "src/config.hpp",
    "uint32_t worker_threads = 0;  // @fact config:sync.worker_threads\n"
    "uint32_t port = 8080;  // @fact config:sync.port default=9090\n"
    "uint32_t x = 1;  // @fact config:sync.x value=2\n",
    "default");
  REQUIRE(found.size() == 3);
  CHECK(found[0].fields["default"] == 0);
  CHECK_FALSE(found[0].fields.contains("value"));
  CHECK(found[1].fields["default"] == 9090);
  CHECK(found[2].fields["default"] == 1);
  CHECK(found[2].fields["value"] == 2);

  Project project;
  project.write("src/config.hpp", "uint32_t worker_threads = 0;  // @fact config:sync.worker_threads\n");
  project.write("docs/facts.toml", "[[source]]\nname = \"config\"\nscan = [\"src/config.hpp\"]\nliteral = \"default\"\n");
  project.write("docs/page.md", "::docs-table{kind=\"fields\" from=\"config:\"}\n| Key | Default |\n| --- | --- |\n| `sync.worker_threads` | `4` |\n");
  const auto result = project.run("check");
  CHECK(result.exit_code == 1);
  CHECK(result.stdout_text.find("drift: sync.worker_threads default: the docs say \"4\", the source says 0 (src/config.hpp:1)") != std::string::npos);
}

TEST_CASE(":fact bindings: check, fill, unused and show") {
  Project project;
  project.cli_source(kOptions);
  const std::string page =
    "# Count is :fact[3]{id=\"cli:x --count\" field=\"default\"}\r\n"
    "\r\n"
    "The default is :fact[`4`]{id=\"cli:x --count\" field=\"default\"} and the type\r\n"
    ":fact[]{id=\"cli:x --count\" field=\"type\"}; since :fact[1.10]{id=\"cli:x --version\" field=\"since\"}.\r\n"
    "\r\n"
    "- Missing: :fact[x]{id=\"cli:x --nope\"}\r\n"
    "- Other: :fact[y]{id=\"api:thing\"}\r\n"
    "\r\n"
    "> Unchecked: :fact[z]{id=\"cli:x --mode\" field=\"range\"}\r\n"
    "\r\n"
    "| Setting | Value |\r\n"
    "| --- | --- |\r\n"
    "| Yes | :fact[]{id=\"cli:x --yes\" field=\"type\"} |\r\n"
    "| Mode | :fact[]{id=\"cli:x --mode\" field=\"type\"} |\r\n"
    "\r\n"
    "Bad: :fact[1]{id=\"relative\"}\r\n";
  project.write("docs/page.md", page);

  const auto check = project.run("check");
  CHECK(check.exit_code == 1);
  CHECK(check.stdout_text.find("page.md:3:16: drift: :fact \"cli:x --count\" default: the docs say \"4\", the source says 3") != std::string::npos);
  CHECK(check.stdout_text.find("page.md:1:") == std::string::npos);
  CHECK(check.stdout_text.find("page.md:4:1: fillable: :fact \"cli:x --count\" is blank; the source has \"n\"") != std::string::npos);
  CHECK(check.stdout_text.find("since") == check.stdout_text.rfind("since"));
  CHECK(check.stdout_text.find("page.md:6:12: unknown-fact: :fact binds \"cli:x --nope\"") != std::string::npos);
  CHECK(check.stdout_text.find("page.md:7:10: unknown-source: :fact binds \"api:thing\"") != std::string::npos);
  CHECK(check.stdout_text.find("page.md:9:14: unchecked-fact: :fact \"cli:x --mode\" binds field \"range\", which the fact does not have, so nothing is compared. Its fields: kind, type, default, summary") != std::string::npos);
  CHECK(check.stdout_text.find("page.md:16:6: invalid-binding") != std::string::npos);
  CHECK(check.stdout_text.find("4 errors, 4 notes") != std::string::npos);

  const auto filled = project.run("fill");
  CHECK(filled.exit_code == 0);
  CHECK(filled.stdout_text.find("page.md:4: fill :fact cli:x --count type = n") != std::string::npos);
  const auto after_fill = project.read("docs/page.md");
  CHECK(after_fill.find(":fact[n]{id=\"cli:x --count\" field=\"type\"}; since") != std::string::npos);
  CHECK(after_fill.find("| Yes | :fact[flag]{id=\"cli:x --yes\" field=\"type\"} |\r\n") != std::string::npos);
  CHECK(after_fill.find("| Mode | :fact[off\\|on]{id=\"cli:x --mode\" field=\"type\"} |\r\n") != std::string::npos);
  CHECK(after_fill.find(":fact[`4`]") != std::string::npos);

  const auto fixed = project.run("fill", {}, true);
  CHECK(fixed.stdout_text.find("fix :fact cli:x --count default: \"4\" -> `3`") != std::string::npos);
  const auto after_fix = project.read("docs/page.md");
  CHECK(after_fix.find("The default is :fact[`3`]{id=\"cli:x --count\" field=\"default\"} and the type\r\n") != std::string::npos);
  CHECK(after_fix.starts_with("# Count is :fact[3]{"));
  CHECK(after_fix.ends_with("Bad: :fact[1]{id=\"relative\"}\r\n"));

  const auto unused = project.run("unused");
  CHECK(unused.stdout_text.find("cli:x --count") == std::string::npos);
  CHECK(unused.stdout_text.find("cli:x --json") != std::string::npos);

  const auto show = project.run("show", {"cli:x --version"});
  CHECK(show.stdout_text.find("page.md:4 (inline)") != std::string::npos);
}

TEST_CASE("a :fact inside a bound table cell is written through the :fact") {
  Project project;
  project.cli_source(kOptions);
  project.write("docs/page.md",
    "::docs-table{kind=\"options\" from=\"cli:x\"}\n"
    "| Option | Default |\n"
    "| --- | --- |\n"
    "| `--count` | :fact[]{id=\"cli:x --count\" field=\"default\"} |\n"
    "| `--mode` | |\n");
  const auto filled = project.run("fill");
  CHECK(filled.exit_code == 0);
  CHECK(project.read("docs/page.md").find("| `--count` | :fact[3]{id=\"cli:x --count\" field=\"default\"} |\n") != std::string::npos);
  CHECK(project.run("check").exit_code == 0);
}
