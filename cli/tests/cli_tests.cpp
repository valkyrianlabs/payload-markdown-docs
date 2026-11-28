#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "pmdocs/cli.hpp"
#include "pmdocs/docs.hpp"

#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <unistd.h>
#include <vector>

namespace {

class TempDir {
public:
  explicit TempDir(std::string_view prefix) {
    const auto base = std::filesystem::temp_directory_path();

    for (int attempt = 0; attempt < 100; ++attempt) {
      const auto candidate = base / (
        std::string{prefix}
        + "-"
        + std::to_string(::getpid())
        + "-"
        + std::to_string(attempt)
      );
      std::error_code error;

      if (std::filesystem::create_directory(candidate, error)) {
        path_ = candidate;
        return;
      }

      if (error && !std::filesystem::exists(candidate)) {
        throw std::runtime_error{"Could not create temp directory: " + error.message()};
      }
    }

    throw std::runtime_error{"Could not allocate unique temp directory"};
  }

  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  ~TempDir() {
    if (!path_.empty()) {
      std::error_code error;
      std::filesystem::remove_all(path_, error);
    }
  }

  [[nodiscard]] const std::filesystem::path& path() const {
    return path_;
  }

private:
  std::filesystem::path path_;
};

class EnvGuard {
public:
  EnvGuard(std::string name, std::string value)
    : name_{std::move(name)}
  {
    if (const char* current = std::getenv(name_.c_str())) {
      previous_ = current;
    }

    ::setenv(name_.c_str(), value.c_str(), 1);
  }

  EnvGuard(const EnvGuard&) = delete;
  EnvGuard& operator=(const EnvGuard&) = delete;

  ~EnvGuard() {
    if (previous_.empty()) {
      ::unsetenv(name_.c_str());
    } else {
      ::setenv(name_.c_str(), previous_.c_str(), 1);
    }
  }

private:
  std::string name_;
  std::string previous_;
};

class CwdGuard {
public:
  explicit CwdGuard(const std::filesystem::path& next)
    : previous_{std::filesystem::current_path()}
  {
    std::filesystem::current_path(next);
  }

  CwdGuard(const CwdGuard&) = delete;
  CwdGuard& operator=(const CwdGuard&) = delete;

  ~CwdGuard() {
    std::error_code error;
    std::filesystem::current_path(previous_, error);
  }

private:
  std::filesystem::path previous_;
};

class SingleRequestServer {
public:
  explicit SingleRequestServer(int status, std::string body, std::string content_type = "application/json; charset=utf-8")
    : status_{status}
    , body_{std::move(body)}
    , content_type_{std::move(content_type)}
  {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
      throw std::runtime_error{"Could not create local test socket."};
    }

    int reuse = 1;
    if (::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) != 0) {
      close_listen_socket();
      throw std::runtime_error{"Could not configure local test socket."};
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(0);
    if (::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr) != 1) {
      close_listen_socket();
      throw std::runtime_error{"Could not configure local test address."};
    }

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
      close_listen_socket();
      throw std::runtime_error{"Could not bind local test server."};
    }

    if (::listen(listen_fd_, 1) != 0) {
      close_listen_socket();
      throw std::runtime_error{"Could not listen on local test server."};
    }

    sockaddr_in bound{};
    socklen_t length = sizeof(bound);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&bound), &length) != 0) {
      close_listen_socket();
      throw std::runtime_error{"Could not read local test server port."};
    }
    port_ = ntohs(bound.sin_port);

    worker_ = std::thread{[this]() { handle_request(); }};
  }

  SingleRequestServer(const SingleRequestServer&) = delete;
  SingleRequestServer& operator=(const SingleRequestServer&) = delete;

  ~SingleRequestServer() {
    close_listen_socket();
    if (worker_.joinable()) {
      worker_.join();
    }
  }

  [[nodiscard]] std::string url() const {
    return "http://127.0.0.1:" + std::to_string(port_) + "/api/documentation/sync";
  }

  [[nodiscard]] std::string captured_request() {
    if (worker_.joinable()) {
      worker_.join();
    }
    return request_;
  }

private:
  static std::string reason_phrase(int status) {
    if (status >= 200 && status < 300) {
      return "OK";
    }
    if (status == 422) {
      return "Unprocessable Content";
    }
    if (status >= 500) {
      return "Internal Server Error";
    }
    return "Error";
  }

  static std::size_t parse_content_length(std::string_view headers) {
    std::string lower{headers};
    for (auto& ch : lower) {
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }

    const auto marker = std::string{"content-length:"};
    const auto offset = lower.find(marker);
    if (offset == std::string::npos) {
      return 0;
    }

    const auto value_start = offset + marker.size();
    const auto value_end = lower.find("\r\n", value_start);
    const auto value = lower.substr(value_start, value_end == std::string::npos ? std::string::npos : value_end - value_start);
    return static_cast<std::size_t>(std::stoul(std::string{value}));
  }

  void handle_request() {
    const int client = ::accept(listen_fd_, nullptr, nullptr);
    if (client < 0) {
      return;
    }

    close_listen_socket();

    std::string request;
    std::array<char, 4096> buffer{};
    std::size_t expected_size = 0;

    while (true) {
      const auto read_count = ::recv(client, buffer.data(), buffer.size(), 0);
      if (read_count <= 0) {
        break;
      }

      request.append(buffer.data(), static_cast<std::size_t>(read_count));
      const auto header_end = request.find("\r\n\r\n");
      if (header_end != std::string::npos) {
        const auto body_start = header_end + 4;
        expected_size = body_start + parse_content_length(std::string_view{request}.substr(0, header_end));
        if (request.size() >= expected_size) {
          break;
        }
      }
    }

    request_ = std::move(request);

    const auto response = std::string{"HTTP/1.1 "}
      + std::to_string(status_)
      + " "
      + reason_phrase(status_)
      + "\r\nContent-Type: "
      + content_type_
      + "\r\nContent-Length: "
      + std::to_string(body_.size())
      + "\r\nConnection: close\r\n\r\n"
      + body_;
    (void)::send(client, response.data(), response.size(), 0);
    ::close(client);
  }

  void close_listen_socket() {
    if (listen_fd_ >= 0) {
      ::close(listen_fd_);
      listen_fd_ = -1;
    }
  }

  int listen_fd_ = -1;
  int port_ = 0;
  int status_;
  std::string body_;
  std::string content_type_;
  std::string request_;
  std::thread worker_;
};

void write_text(const std::filesystem::path& path, std::string_view content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream output{path, std::ios::binary | std::ios::trunc};
  REQUIRE(output.good());
  output.write(content.data(), static_cast<std::streamsize>(content.size()));
  REQUIRE(output.good());
}

std::string read_text(const std::filesystem::path& path) {
  std::ifstream input{path, std::ios::binary};
  REQUIRE(input.good());
  std::ostringstream out;
  out << input.rdbuf();
  return out.str();
}

std::vector<std::string_view> args(std::initializer_list<std::string_view> values) {
  return {values.begin(), values.end()};
}

std::filesystem::path create_skill_fixture(const std::filesystem::path& root) {
  const auto data_root = root / "data";
  const auto codex_skill_root = data_root / "skills" / "payload-markdown-docs" / "codex";
  const auto claude_skill_root = data_root / "skills" / "payload-markdown-docs" / "claude";
  const auto codex_markdown_skill_root = data_root / "skills" / "payload-markdown" / "codex";
  const auto claude_markdown_skill_root = data_root / "skills" / "payload-markdown" / "claude";

  write_text(
    codex_skill_root / "SKILL.md",
    "Docs root: {{docsRoot}}\nPackage manager: {{packageManager}}\n"
    "pmdocs validate {{docsRoot}}\n"
  );
  write_text(codex_skill_root / "reference" / "workflow.md", "Workflow for {{docsRoot}}\n");
  write_text(claude_skill_root / "SKILL.md", "Claude docs root: {{docsRoot}}\n");
  write_text(codex_markdown_skill_root / "SKILL.md", "Payload Markdown Codex skill\n");
  write_text(codex_markdown_skill_root / "reference" / "formatting.md", "Payload Markdown formatting\n");
  write_text(claude_markdown_skill_root / "SKILL.md", "Payload Markdown Claude skill\n");

  return data_root;
}

} // namespace

TEST_CASE("help, version, and doctor are available") {
  TempDir temp{"pmdocs-test-help"};
  const auto data_root = create_skill_fixture(temp.path());
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};

  const auto help = pmdocs::run(args({"--help"}));
  CHECK(help.exit_code == 0);
  CHECK(help.stdout_text.find("pmdocs install skill") != std::string::npos);
  CHECK(help.stdout_text.find("pmdocs skill install") != std::string::npos);

  const auto version = pmdocs::run(args({"--version"}));
  CHECK(version.exit_code == 0);
  CHECK(version.stdout_text.find("pmdocs ") != std::string::npos);

  const auto doctor = pmdocs::run(args({"doctor"}));
  CHECK(doctor.exit_code == 0);
  CHECK(doctor.stdout_text.find("skill_status: found") != std::string::npos);
  CHECK(doctor.stdout_text.find("skill_packages: payload-markdown-docs payload-markdown") != std::string::npos);
  CHECK(doctor.stdout_text.find("project_skill_path:") != std::string::npos);
}

TEST_CASE("skill install help is available") {
  TempDir temp{"pmdocs-test-install-help"};
  const auto data_root = create_skill_fixture(temp.path());
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};

  const auto result = pmdocs::run(args({"skill", "install", "--help"}));

  CHECK(result.exit_code == 0);
  CHECK(result.stdout_text.find("--docs-root") != std::string::npos);
  CHECK(result.stdout_text.find("--agent <codex|claude>") != std::string::npos);
  CHECK(result.stdout_text.find("--package-manager") != std::string::npos);
  CHECK(result.stdout_text.find("Bundled Codex skill sources:") != std::string::npos);
  CHECK(result.stdout_text.find("payload-markdown:") != std::string::npos);
}

TEST_CASE("skill install dry-run prints planned files without writing") {
  TempDir temp{"pmdocs-test-dry-run"};
  const auto data_root = create_skill_fixture(temp.path());
  const auto project_root = temp.path() / "project";
  std::filesystem::create_directory(project_root);
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};
  CwdGuard cwd{project_root};

  const auto result = pmdocs::run(args({"skill", "install", "--dry-run"}));

  CHECK(result.exit_code == 0);
  CHECK(result.stdout_text.find("dry-run") != std::string::npos);
  CHECK(result.stdout_text.find("payload-markdown-docs/SKILL.md") != std::string::npos);
  CHECK(result.stdout_text.find("payload-markdown/SKILL.md") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(project_root / ".agents"));
}

TEST_CASE("install skill copies bundled files to the default Codex project path") {
  TempDir temp{"pmdocs-test-install"};
  const auto data_root = create_skill_fixture(temp.path());
  const auto project_root = temp.path() / "project";
  std::filesystem::create_directory(project_root);
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};
  CwdGuard cwd{project_root};

  const auto result = pmdocs::run(args({"install", "skill", "--agent", "codex"}));
  const auto target = project_root / ".agents" / "skills" / "payload-markdown-docs";
  const auto markdown_target = project_root / ".agents" / "skills" / "payload-markdown";

  CHECK(result.exit_code == 0);
  CHECK(result.stdout_text.find("Agent: codex") != std::string::npos);
  CHECK(std::filesystem::exists(target / "SKILL.md"));
  CHECK(std::filesystem::exists(target / "reference" / "workflow.md"));
  CHECK(std::filesystem::exists(markdown_target / "SKILL.md"));
  CHECK(std::filesystem::exists(markdown_target / "reference" / "formatting.md"));
  CHECK(read_text(target / "SKILL.md").find("Docs root: ./docs") != std::string::npos);
  CHECK(read_text(target / "SKILL.md").find("Package manager: npm") != std::string::npos);
}

TEST_CASE("install skill supports Claude target and validates agent flags") {
  TempDir temp{"pmdocs-test-install-agent"};
  const auto data_root = create_skill_fixture(temp.path());
  const auto project_root = temp.path() / "project";
  std::filesystem::create_directory(project_root);
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};
  CwdGuard cwd{project_root};

  const auto missing_agent = pmdocs::run(args({"install", "skill"}));
  CHECK(missing_agent.exit_code == 1);
  CHECK(missing_agent.stderr_text.find("--agent codex|claude") != std::string::npos);

  const auto bad_agent = pmdocs::run(args({"install", "skill", "--agent", "cursor"}));
  CHECK(bad_agent.exit_code == 1);
  CHECK(bad_agent.stderr_text.find("codex or claude") != std::string::npos);

  const auto multiple_agents = pmdocs::run(args({"install", "skill", "--codex", "--claude"}));
  CHECK(multiple_agents.exit_code == 1);
  CHECK(multiple_agents.stderr_text.find("one agent target") != std::string::npos);

  const auto result = pmdocs::run(args({"install", "skill", "--claude"}));
  const auto target = project_root / ".claude" / "skills" / "payload-markdown-docs";
  const auto markdown_target = project_root / ".claude" / "skills" / "payload-markdown";

  CHECK(result.exit_code == 0);
  CHECK(result.stdout_text.find("Agent: claude") != std::string::npos);
  CHECK(std::filesystem::exists(target / "SKILL.md"));
  CHECK(std::filesystem::exists(markdown_target / "SKILL.md"));
  CHECK(read_text(target / "SKILL.md").find("Claude docs root: ./docs") != std::string::npos);
}

TEST_CASE("legacy skill install remains a Codex alias") {
  TempDir temp{"pmdocs-test-legacy-install"};
  const auto data_root = create_skill_fixture(temp.path());
  const auto project_root = temp.path() / "project";
  std::filesystem::create_directory(project_root);
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};
  CwdGuard cwd{project_root};

  const auto result = pmdocs::run(args({"skill", "install"}));
  const auto target = project_root / ".agents" / "skills" / "payload-markdown-docs";
  const auto markdown_target = project_root / ".agents" / "skills" / "payload-markdown";

  CHECK(result.exit_code == 0);
  CHECK(std::filesystem::exists(target / "SKILL.md"));
  CHECK(std::filesystem::exists(markdown_target / "SKILL.md"));
}

TEST_CASE("install skill prefers the project's payload-markdown skill and copies it unrendered") {
  TempDir temp{"pmdocs-test-project-companion"};
  const auto data_root = create_skill_fixture(temp.path());
  const auto project_root = temp.path() / "project";
  const auto app_root = project_root / "apps" / "site";
  std::filesystem::create_directories(app_root);
  // Hoisted like a workspace install, under the scoped name: found by walking up.
  const auto package_skill =
    project_root / "node_modules" / "@valkyrianlabs" / "payload-markdown" / "skills" / "payload-markdown" / "codex";
  write_text(package_skill / "SKILL.md", "Installed payload-markdown skill for {{docsRoot}}\n");
  write_text(package_skill / "skill.json", "{\"name\":\"payload-markdown\"}\n");
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};
  CwdGuard cwd{app_root};

  const auto dry_run = pmdocs::run(args({"install", "skill", "--agent", "codex", "--dry-run"}));
  CHECK(dry_run.exit_code == 0);
  CHECK(dry_run.stdout_text.find("(project node_modules)") != std::string::npos);

  const auto result = pmdocs::run(args({"install", "skill", "--agent", "codex"}));
  const auto markdown_target = app_root / ".agents" / "skills" / "payload-markdown";

  CHECK(result.exit_code == 0);
  CHECK(read_text(markdown_target / "SKILL.md") == "Installed payload-markdown skill for {{docsRoot}}\n");
  CHECK(std::filesystem::exists(markdown_target / "skill.json"));
  CHECK_FALSE(std::filesystem::exists(markdown_target / "reference" / "formatting.md"));
  CHECK(read_text(app_root / ".agents" / "skills" / "payload-markdown-docs" / "SKILL.md").find("Docs root: ./docs")
        != std::string::npos);
}

TEST_CASE("install skill fails when the payload-markdown skill is unavailable") {
  TempDir temp{"pmdocs-test-missing-companion"};
  const auto data_root = create_skill_fixture(temp.path());
  std::filesystem::remove_all(data_root / "skills" / "payload-markdown");
  const auto project_root = temp.path() / "project";
  std::filesystem::create_directory(project_root);
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};
  CwdGuard cwd{project_root};

  const auto result = pmdocs::run(args({"install", "skill", "--agent", "codex"}));
  CHECK(result.exit_code != 0);
  CHECK(result.stderr_text.find("payload-markdown skill was not found") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(project_root / ".agents"));

  const auto doctor = pmdocs::run(args({"doctor"}));
  CHECK(doctor.exit_code == 1);
  CHECK(doctor.stdout_text.find("status: degraded") != std::string::npos);
  CHECK(doctor.stdout_text.find("companion_skill_source: missing") != std::string::npos);
}

TEST_CASE("skill check and update gate stale installed skills") {
  TempDir temp{"pmdocs-test-skill-gate"};
  const auto data_root = create_skill_fixture(temp.path());
  const auto project_root = temp.path() / "project";
  std::filesystem::create_directory(project_root);
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};
  CwdGuard cwd{project_root};
  const auto target = project_root / ".claude" / "skills" / "payload-markdown-docs";
  const auto markdown_target = project_root / ".claude" / "skills" / "payload-markdown";

  const auto none = pmdocs::run(args({"skill", "check"}));
  CHECK(none.exit_code == 1);
  CHECK(none.stdout_text.find("No payload-markdown-docs skill is installed") != std::string::npos);

  REQUIRE(pmdocs::run(args({"install", "skill", "--claude", "--docs-root", "content/docs"})).exit_code == 0);
  const auto manifest = nlohmann::json::parse(read_text(target / "skill.json"));
  CHECK(manifest["name"] == "payload-markdown-docs");
  CHECK(manifest["variant"] == "claude");
  CHECK(manifest["docsRoot"] == "content/docs");
  CHECK(std::filesystem::exists(markdown_target / "skill.json"));

  const auto current = pmdocs::run(args({"skill", "check"}));
  CHECK(current.exit_code == 0);
  CHECK(current.stdout_text.find("claude payload-markdown-docs: current") != std::string::npos);
  CHECK(current.stdout_text.find("claude payload-markdown: current") != std::string::npos);
  CHECK(pmdocs::stale_skill_notice().empty());

  // Re-running install over an unmodified install needs no --force.
  CHECK(pmdocs::run(args({"install", "skill", "--claude", "--docs-root", "content/docs"})).exit_code == 0);

  // A newer pmdocs ships a changed skill: the install is now outdated.
  write_text(data_root / "skills" / "payload-markdown-docs" / "claude" / "SKILL.md", "Claude docs root v2: {{docsRoot}}\n");
  write_text(data_root / "skills" / "payload-markdown" / "claude" / "SKILL.md", "Payload Markdown Claude skill v2\n");

  const auto stale = pmdocs::run(args({"skill", "check", "--json"}));
  CHECK(stale.exit_code == 1);
  const auto report = nlohmann::json::parse(stale.stdout_text);
  CHECK(report["status"] == "stale");
  CHECK(report["skills"][0]["status"] == "outdated");
  CHECK(report["skills"][1]["status"] == "outdated");
  CHECK(pmdocs::stale_skill_notice().find("pmdocs skill update") != std::string::npos);

  const auto dry_run = pmdocs::run(args({"skill", "update", "--dry-run"}));
  CHECK(dry_run.exit_code == 0);
  CHECK(dry_run.stdout_text.find("would update") != std::string::npos);
  CHECK(read_text(target / "SKILL.md") == "Claude docs root: content/docs\n");

  const auto updated = pmdocs::run(args({"skill", "update"}));
  CHECK(updated.exit_code == 0);
  CHECK(read_text(target / "SKILL.md") == "Claude docs root v2: content/docs\n");
  CHECK(read_text(markdown_target / "SKILL.md") == "Payload Markdown Claude skill v2\n");
  CHECK(pmdocs::run(args({"skill", "check"})).exit_code == 0);
  CHECK(pmdocs::run(args({"skill", "update"})).stdout_text.find("claude: already current") != std::string::npos);

  // Local edits are never replaced without --force.
  write_text(target / "SKILL.md", "my notes\n");
  const auto modified = pmdocs::run(args({"skill", "check"}));
  CHECK(modified.exit_code == 1);
  CHECK(modified.stdout_text.find("payload-markdown-docs: modified") != std::string::npos);
  CHECK(pmdocs::stale_skill_notice().empty());
  const auto refused = pmdocs::run(args({"skill", "update"}));
  CHECK(refused.exit_code == 1);
  CHECK(refused.stderr_text.find("--force") != std::string::npos);
  CHECK(read_text(target / "SKILL.md") == "my notes\n");
  CHECK(pmdocs::run(args({"skill", "update", "--force"})).exit_code == 0);
  CHECK(read_text(target / "SKILL.md") == "Claude docs root v2: content/docs\n");

  // Installs from before skill.json manifests count as outdated and update cleanly.
  std::filesystem::remove(target / "skill.json");
  write_text(target / "SKILL.md", "old unversioned skill\n");
  CHECK(pmdocs::run(args({"skill", "check"})).stdout_text.find("outdated (installed unversioned") != std::string::npos);
  CHECK(pmdocs::run(args({"install", "skill", "--claude"})).exit_code == 1);
  CHECK(pmdocs::run(args({"skill", "update"})).exit_code == 0);
  CHECK(read_text(target / "SKILL.md") == "Claude docs root v2: ./docs\n");

  {
    EnvGuard silence{"PMDOCS_SKILL_CHECK", "0"};
    write_text(data_root / "skills" / "payload-markdown-docs" / "claude" / "SKILL.md", "v3\n");
    CHECK(pmdocs::stale_skill_notice().empty());
  }
}

TEST_CASE("skill install renders placeholders from flags") {
  TempDir temp{"pmdocs-test-render"};
  const auto data_root = create_skill_fixture(temp.path());
  const auto project_root = temp.path() / "project";
  const auto out = project_root / "custom-skill";
  const auto out_string = out.string();
  std::filesystem::create_directory(project_root);
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};
  CwdGuard cwd{project_root};

  const auto result = pmdocs::run(args({
    "skill",
    "install",
    "--out",
    out_string,
    "--docs-root",
    "content/docs",
    "--package-manager",
    "pnpm",
  }));

  CHECK(result.exit_code == 0);
  const auto skill = read_text(out / "SKILL.md");
  CHECK(std::filesystem::exists(project_root / "payload-markdown" / "SKILL.md"));
  CHECK(skill.find("Docs root: content/docs") != std::string::npos);
  CHECK(skill.find("Package manager: pnpm") != std::string::npos);
  CHECK(skill.find("pmdocs validate content/docs") != std::string::npos);
}

TEST_CASE("skill install reports conflicts without force and overwrites with force") {
  TempDir temp{"pmdocs-test-conflict"};
  const auto data_root = create_skill_fixture(temp.path());
  const auto project_root = temp.path() / "project";
  const auto out = project_root / "skill";
  const auto out_string = out.string();
  std::filesystem::create_directory(project_root);
  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};
  CwdGuard cwd{project_root};

  const auto first = pmdocs::run(args({"skill", "install", "--out", out_string}));
  REQUIRE(first.exit_code == 0);

  write_text(out / "SKILL.md", "stale\n");

  const auto conflict = pmdocs::run(args({"skill", "install", "--out", out_string}));
  CHECK(conflict.exit_code == 1);
  CHECK(conflict.stderr_text.find("Use --force") != std::string::npos);
  CHECK(read_text(out / "SKILL.md") == "stale\n");

  const auto forced = pmdocs::run(args({"skill", "install", "--out", out_string, "--force"}));
  CHECK(forced.exit_code == 0);
  CHECK(read_text(out / "SKILL.md") != "stale\n");
}

TEST_CASE("skill install skips bundled symlinks") {
  TempDir temp{"pmdocs-test-symlink"};
  const auto data_root = create_skill_fixture(temp.path());
  const auto skill_root = data_root / "skills" / "payload-markdown-docs" / "codex";
  const auto project_root = temp.path() / "project";
  const auto out = project_root / "skill";
  const auto out_string = out.string();
  std::filesystem::create_directory(project_root);

  std::error_code error;
  std::filesystem::create_symlink(skill_root / "SKILL.md", skill_root / "linked.md", error);

  EnvGuard env{"PMDOCS_DATA_DIR", data_root.string()};
  CwdGuard cwd{project_root};

  const auto result = pmdocs::run(args({"skill", "install", "--out", out_string}));

  CHECK(result.exit_code == 0);
  CHECK_FALSE(std::filesystem::exists(out / "linked.md"));
}

TEST_CASE("install routes writes public Next asset route files") {
  TempDir temp{"pmdocs-test-install-routes"};
  const auto project_root = temp.path() / "project";
  const auto payload_app = project_root / "src" / "app" / "(payload)";
  const auto payload_app_string = payload_app.string();
  std::filesystem::create_directories(payload_app);
  CwdGuard cwd{project_root};

  const auto dry_run = pmdocs::run(args({"install", "routes", "--payload-app", payload_app_string, "--dry-run"}));
  CHECK(dry_run.exit_code == 0);
  CHECK(dry_run.stdout_text.find("pmdocs install routes dry-run") != std::string::npos);
  CHECK(dry_run.stdout_text.find("/llms.txt") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(payload_app / "llms.txt" / "route.ts"));

  const auto installed = pmdocs::run(args({"install", "routes", "--payload-app", payload_app_string}));
  CHECK(installed.exit_code == 0);
  CHECK(std::filesystem::exists(payload_app / "payloadMarkdownDocsAssetRoute.ts"));
  CHECK(std::filesystem::exists(payload_app / "llms.txt" / "route.ts"));
  CHECK(std::filesystem::exists(payload_app / "plugins" / "[docsSetSlug]" / "skills" / "[agent]" / "[[...assetPath]]" / "route.ts"));
  // No package.json lists the plugin: the unscoped name.
  CHECK(read_text(payload_app / "payloadMarkdownDocsAssetRoute.ts").find("from 'payload-markdown-docs/next'") != std::string::npos);

  write_text(payload_app / "llms.txt" / "route.ts", "stale\n");
  const auto conflict = pmdocs::run(args({"install", "routes", "--payload-app", payload_app_string}));
  CHECK(conflict.exit_code == 1);
  CHECK(conflict.stderr_text.find("Use --force") != std::string::npos);

  const auto forced = pmdocs::run(args({"install", "routes", "--payload-app", payload_app_string, "--force"}));
  CHECK(forced.exit_code == 0);
  CHECK(read_text(payload_app / "llms.txt" / "route.ts").find("force-dynamic") != std::string::npos);
}

TEST_CASE("install routes imports the plugin under the name the app depends on") {
  TempDir temp{"pmdocs-test-install-routes-name"};
  const auto project_root = temp.path() / "project";
  const auto payload_app = project_root / "src" / "app" / "(payload)";
  const auto payload_app_string = payload_app.string();
  std::filesystem::create_directories(payload_app);
  CwdGuard cwd{project_root};

  write_text(project_root / "package.json", "{\"dependencies\":{\"@valkyrianlabs/payload-markdown-docs\":\"^1.2.0\"}}\n");
  REQUIRE(pmdocs::run(args({"install", "routes", "--payload-app", payload_app_string})).exit_code == 0);
  CHECK(read_text(payload_app / "payloadMarkdownDocsAssetRoute.ts").find("from '@valkyrianlabs/payload-markdown-docs/next'") != std::string::npos);

  write_text(project_root / "package.json", "{\"dependencies\":{\"payload-markdown-docs\":\"^1.2.0\"}}\n");
  REQUIRE(pmdocs::run(args({"install", "routes", "--payload-app", payload_app_string, "--force"})).exit_code == 0);
  CHECK(read_text(payload_app / "payloadMarkdownDocsAssetRoute.ts").find("from 'payload-markdown-docs/next'") != std::string::npos);
}

TEST_CASE("install routes detects default Payload app route group") {
  TempDir temp{"pmdocs-test-install-routes-detect"};
  const auto project_root = temp.path() / "project";
  const auto payload_app = project_root / "src" / "app" / "(payload)";
  std::filesystem::create_directories(payload_app);
  CwdGuard cwd{project_root};

  const auto result = pmdocs::run(args({"install", "routes"}));

  CHECK(result.exit_code == 0);
  CHECK(std::filesystem::exists(payload_app / "llms-full.txt" / "route.ts"));
}

TEST_CASE("sha256 matches known test vector") {
  CHECK(pmdocs::sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE("keygen prints and writes Ed25519 keys") {
  const auto printed = pmdocs::run(args({"keygen"}));
  REQUIRE(printed.exit_code == 0);
  CHECK(printed.stdout_text.find("-----BEGIN PUBLIC KEY-----") != std::string::npos);
  CHECK(printed.stdout_text.find("-----BEGIN PRIVATE KEY-----") != std::string::npos);

  TempDir temp{"pmdocs-test-keygen"};
  const auto out = temp.path() / "keys";
  const auto out_string = out.string();
  const auto first = pmdocs::run(args({"keygen", "--out", out_string}));
  const auto second = pmdocs::run(args({"keygen", "--out", out_string}));
  const auto forced = pmdocs::run(args({"keygen", "--out", out_string, "--force"}));

  CHECK(first.exit_code == 0);
  CHECK(second.exit_code == 1);
  CHECK(second.stderr_text.find("Key files already exist.") != std::string::npos);
  CHECK(forced.exit_code == 0);
  CHECK(read_text(out / "docs-sync-public.pem").find("BEGIN PUBLIC KEY") != std::string::npos);
  CHECK(read_text(out / "docs-sync-private.pem").find("BEGIN PRIVATE KEY") != std::string::npos);
}

TEST_CASE("signing builds canonical headers for PEM and base64 keys") {
  const auto pem_keys = pmdocs::generate_ed25519_key_pair("pem");
  const auto base64_keys = pmdocs::generate_ed25519_key_pair("base64");
  const auto canonical = pmdocs::build_canonical_signing_string(
    "ABCDEF",
    "post",
    "/api/documentation/sync/",
    "2026-01-01T00:00:00.000Z",
    "nonce-1"
  );

  CHECK(canonical == "v1\nPOST\n/api/documentation/sync\n2026-01-01T00:00:00.000Z\nnonce-1\nabcdef");

  const auto signed_pem = pmdocs::sign_docs_sync_request(
    "{\"version\":1}",
    "https://example.com/api/documentation/sync?ignored=true",
    "github-actions-main",
    pem_keys.private_key,
    "nonce-1",
    "2026-01-01T00:00:00.000Z"
  );
  const auto signed_base64 = pmdocs::sign_docs_sync_request(
    "{\"version\":1}",
    "https://example.com/api/documentation/sync",
    "github-actions-main",
    base64_keys.private_key,
    "nonce-1",
    "2026-01-01T00:00:00.000Z"
  );

  CHECK(signed_pem.headers.at("X-VL-MD-DOCS-Body-SHA256") == pmdocs::sha256_hex("{\"version\":1}"));
  CHECK(signed_pem.headers.at("X-VL-MD-DOCS-Key-Id") == "github-actions-main");
  CHECK(signed_pem.headers.at("X-VL-MD-DOCS-Nonce") == "nonce-1");
  CHECK_FALSE(signed_pem.headers.at("X-VL-MD-DOCS-Signature").empty());
  CHECK_FALSE(signed_base64.headers.at("X-VL-MD-DOCS-Signature").empty());
}

TEST_CASE("push command parses help and rejects invalid auth combinations before networking") {
  TempDir temp{"pmdocs-test-push-options"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  const auto keys = pmdocs::generate_ed25519_key_pair("pem");
  const auto key_path = temp.path() / "docs-sync-private.pem";
  const auto key_path_string = key_path.string();
  write_text(root / "index.md", "---\ndependencies:\n  - '@valkyrianlabs/payload-markdown'\ntags:\n  - overview\n---\n# Home\n");
  write_text(key_path, keys.private_key);

  const auto help = pmdocs::run(args({"push", "--help"}));
  CHECK(help.exit_code == 0);
  CHECK(help.stdout_text.find("--github-oidc") != std::string::npos);
  CHECK(help.stdout_text.find("sync.allowHardDelete") != std::string::npos);

  const auto unknown_sync = pmdocs::run(args({
    "push",
    root_string,
    "--endpoint",
    "https://example.com/api/documentation/sync",
    "--key-id",
    "github-actions-main",
    "--private-key-file",
    key_path_string,
    "--sync",
  }));
  CHECK(unknown_sync.exit_code != 0);

  const auto missing_endpoint = pmdocs::run(args({
    "push",
    root_string,
    "--key-id",
    "github-actions-main",
    "--private-key-file",
    key_path_string,
  }));
  CHECK(missing_endpoint.exit_code == 1);
  CHECK(missing_endpoint.stderr_text.find("Push requires --endpoint") != std::string::npos);

  const auto invalid_endpoint = pmdocs::run(args({
    "push",
    root_string,
    "--endpoint",
    "ftp://example.com/sync",
    "--key-id",
    "github-actions-main",
    "--private-key-file",
    key_path_string,
  }));
  CHECK(invalid_endpoint.exit_code == 1);
  CHECK(invalid_endpoint.stderr_text.find("http:// or https://") != std::string::npos);

  const auto oidc_conflict = pmdocs::run(args({
    "push",
    root_string,
    "--endpoint",
    "https://example.com/api/documentation/sync",
    "--github-oidc",
    "--private-key-file",
    key_path_string,
  }));
  CHECK(oidc_conflict.exit_code == 1);
  CHECK(oidc_conflict.stderr_text.find("Do not use Ed25519 private key flags") != std::string::npos);

  {
    EnvGuard oidc_url{"ACTIONS_ID_TOKEN_REQUEST_URL", "not-a-url"};
    EnvGuard oidc_request_token{"ACTIONS_ID_TOKEN_REQUEST_TOKEN", "request-token"};
    const auto oidc_invalid_url = pmdocs::run(args({
      "push",
      root_string,
      "--endpoint",
      "https://example.com/api/documentation/sync",
      "--github-oidc",
    }));
    CHECK(oidc_invalid_url.exit_code == 1);
    CHECK(oidc_invalid_url.stderr_text.find("ACTIONS_ID_TOKEN_REQUEST_URL is not a valid URL.") != std::string::npos);
  }

  const auto bad_key_path = temp.path() / "not-a-key";
  const auto bad_key_path_string = bad_key_path.string();
  write_text(bad_key_path, "not a private key\n");
  const auto bad_key = pmdocs::run(args({
    "push",
    root_string,
    "--endpoint",
    "https://example.com/api/documentation/sync",
    "--key-id",
    "github-actions-main",
    "--private-key-file",
    bad_key_path_string,
  }));
  CHECK(bad_key.exit_code == 1);
  CHECK(bad_key.stderr_text.find("Private key must be an Ed25519") != std::string::npos);

  const auto llms_path = temp.path() / "llms.txt";
  const auto llms_path_string = llms_path.string();
  write_text(llms_path, "# llms\n");
  const auto project_root = temp.path();
  CwdGuard cwd{project_root};
  const auto strict_routes = pmdocs::run(args({
    "push",
    "--docs",
    root_string,
    "--llms",
    llms_path_string,
    "--endpoint",
    "https://example.com/api/documentation/sync",
    "--key-id",
    "github-actions-main",
    "--private-key-file",
    key_path_string,
    "--strict-routes",
  }));
  CHECK(strict_routes.exit_code == 1);
  CHECK(strict_routes.stderr_text.find("public asset route files were not found") != std::string::npos);
}

TEST_CASE("push posts docs to a local HTTP endpoint with GitHub OIDC and publish intent") {
  TempDir temp{"pmdocs-test-push-http"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "---\ndependencies:\n  - '@valkyrianlabs/payload-markdown'\ntags:\n  - overview\n---\n# Home\n");
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};
  SingleRequestServer server{
    200,
    R"({"ok":true,"summary":{"create":1,"warnings":0},"syncRunId":"sync_1","deleteBehavior":"archive","publishRequested":true})",
  };
  const auto endpoint = server.url();

  const auto result = pmdocs::run(args({
    "push",
    root_string,
    "--endpoint",
    endpoint,
    "--source",
    "payload-markdown-docs",
    "--github-oidc",
    "--oidc-token-env",
    "PMDOCS_TEST_OIDC_TOKEN",
    "--dry-run",
    "--publish",
  }));

  CHECK(result.exit_code == 0);
  CHECK(result.stdout_text.find("Status: accepted") != std::string::npos);
  CHECK(result.stdout_text.find("Publish requested: yes") != std::string::npos);
  CHECK(result.stdout_text.find("Sync run: sync_1") != std::string::npos);

  const auto request = server.captured_request();
  CHECK(request.find("POST /api/documentation/sync HTTP/1.1") != std::string::npos);
  CHECK(request.find("Authorization: Bearer oidc-token") != std::string::npos);
  CHECK(request.find("\"source\":{\"id\":\"payload-markdown-docs\"}") != std::string::npos);
  CHECK(request.find("\"mode\":\"dry-run\"") != std::string::npos);
  CHECK(request.find("\"publish\":true") != std::string::npos);
}

TEST_CASE("push JSON output returns server response metadata") {
  TempDir temp{"pmdocs-test-push-json"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};
  SingleRequestServer server{
    200,
    R"({"ok":true,"summary":{"create":1},"syncRunId":"sync_json","publishRequested":false})",
  };
  const auto endpoint = server.url();

  const auto result = pmdocs::run(args({
    "push",
    root_string,
    "--endpoint",
    endpoint,
    "--source",
    "payload-markdown-docs",
    "--github-oidc",
    "--oidc-token-env",
    "PMDOCS_TEST_OIDC_TOKEN",
    "--dry-run",
    "--json",
  }));

  REQUIRE(result.exit_code == 0);
  const auto output = nlohmann::json::parse(result.stdout_text);
  CHECK(output["status"] == 200);
  CHECK(output["sourceId"] == "payload-markdown-docs");
  CHECK(output["response"]["ok"] == true);
  CHECK(output["response"]["syncRunId"] == "sync_json");
  CHECK(output["package"]["docs"] == 1);
  (void)server.captured_request();
}

TEST_CASE("push reports JSON and non-JSON server failures") {
  TempDir temp{"pmdocs-test-push-failures"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};

  {
    SingleRequestServer server{
      422,
      R"({"error":{"message":"No writes allowed"}})",
    };
    const auto endpoint = server.url();
    const auto result = pmdocs::run(args({
      "push",
      root_string,
      "--endpoint",
      endpoint,
      "--source",
      "payload-markdown-docs",
      "--github-oidc",
      "--oidc-token-env",
      "PMDOCS_TEST_OIDC_TOKEN",
      "--dry-run",
    }));

    CHECK(result.exit_code == 1);
    CHECK(result.stderr_text.find("No writes allowed") != std::string::npos);
    (void)server.captured_request();
  }

  {
    SingleRequestServer server{500, "server exploded", "text/plain; charset=utf-8"};
    const auto endpoint = server.url();
    const auto result = pmdocs::run(args({
      "push",
      root_string,
      "--endpoint",
      endpoint,
      "--source",
      "payload-markdown-docs",
      "--github-oidc",
      "--oidc-token-env",
      "PMDOCS_TEST_OIDC_TOKEN",
      "--dry-run",
    }));

    CHECK(result.exit_code == 1);
    CHECK(result.stderr_text.find("HTTP status 500") != std::string::npos);
    CHECK(result.stderr_text.find("server exploded") != std::string::npos);
    (void)server.captured_request();
  }
}

TEST_CASE("validate succeeds for valid docs and reports invalid frontmatter") {
  TempDir temp{"pmdocs-test-validate"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  write_text(root / "bad.md", "---\norder: nope\n---\n# Bad\n");

  const auto invalid = pmdocs::run(args({"validate", root_string, "--source", "main-docs"}));
  CHECK(invalid.exit_code == 1);
  CHECK(invalid.stdout_text.find("Status: invalid") != std::string::npos);
  CHECK(invalid.stdout_text.find("Frontmatter field \"order\" must be a number.") != std::string::npos);

  std::filesystem::remove(root / "bad.md");
  const auto valid = pmdocs::run(args({"validate", root_string, "--source", "main-docs"}));
  CHECK(valid.exit_code == 0);
  CHECK(valid.stdout_text.find("Source: main-docs") != std::string::npos);
  CHECK(valid.stdout_text.find("Status: valid") != std::string::npos);
}

TEST_CASE("validate JSON output includes warnings") {
  TempDir temp{"pmdocs-test-validate-json"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "---\nunknown: value\n---\n# Home\n");

  const auto result = pmdocs::run(args({"validate", root_string, "--json"}));
  REQUIRE(result.exit_code == 0);

  const auto output = nlohmann::json::parse(result.stdout_text);
  CHECK(output["fileCount"] == 1);
  CHECK(output["validation"]["ok"] == true);
  CHECK(output["validation"]["warnings"].size() == 1);
  CHECK(output["validation"]["warnings"][0]["message"].get<std::string>().find("Unknown frontmatter field") != std::string::npos);
}

TEST_CASE("validate JSON output includes dependencies frontmatter") {
  TempDir temp{"pmdocs-test-validate-dependencies"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "---\ndependencies:\n  - '@valkyrianlabs/payload-markdown'\ntags:\n  - overview\n---\n# Home\n");

  const auto result = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--json"}));
  REQUIRE(result.exit_code == 0);

  const auto output = nlohmann::json::parse(result.stdout_text);
  const auto& frontmatter = output["validation"]["data"]["files"][0]["frontmatter"];
  CHECK(frontmatter["dependencies"][0] == "@valkyrianlabs/payload-markdown");
  CHECK(frontmatter["tags"][0] == "overview");
}

TEST_CASE("manifest includes skill and llms assets") {
  TempDir temp{"pmdocs-test-assets"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  const auto skills = temp.path() / "skills";
  const auto skills_string = skills.string();
  const auto llms = temp.path() / "llms.txt";
  const auto llms_string = llms.string();
  write_text(root / "index.md", "# Home\n");
  write_text(root / "index.ai.yml", "version: 1\norder:\n  - ./missing.md\n");
  write_text(skills / "main-docs" / "codex" / "SKILL.md", "# Skill\n");
  write_text(skills / "main-docs" / "codex" / "config.json", "{}\n");
  write_text(llms, "# llms\n");

  const auto validate = pmdocs::run(args({
    "validate",
    root_string,
    "--source",
    "main-docs",
    "--skills",
    skills_string,
    "--llms",
    llms_string,
  }));
  CHECK(validate.exit_code == 0);
  CHECK(validate.stdout_text.find("Assets: 3") != std::string::npos);
  CHECK(validate.stdout_text.find("Skills: 2") != std::string::npos);
  CHECK(validate.stdout_text.find("llms.txt: present") != std::string::npos);

  const auto manifest_result = pmdocs::run(args({
    "manifest",
    root_string,
    "--source",
    "main-docs",
    "--skills",
    skills_string,
    "--llms",
    llms_string,
  }));
  REQUIRE(manifest_result.exit_code == 0);
  const auto manifest = nlohmann::json::parse(manifest_result.stdout_text);
  CHECK(manifest["files"].size() == 1);
  CHECK(manifest["assets"].size() == 3);
  CHECK(manifest["assets"][0]["kind"] == "llms");
  CHECK(manifest["assets"][0]["route"] == "/llms.txt");

  bool found_skill = false;
  for (const auto& asset : manifest["assets"]) {
    if (asset["path"] == "skills/main-docs/codex/SKILL.md") {
      found_skill = true;
      CHECK_FALSE(asset.contains("route"));
    }
  }
  CHECK(found_skill);

  const auto plan_result = pmdocs::run(args({
    "plan",
    root_string,
    "--source",
    "main-docs",
    "--skills",
    skills_string,
    "--llms",
    llms_string,
    "--json",
  }));
  REQUIRE(plan_result.exit_code == 0);
  const auto plan = nlohmann::json::parse(plan_result.stdout_text);
  CHECK(plan["docs"]["create"].size() == 1);
  CHECK(plan["assets"]["create"].size() == 3);
  CHECK(plan["package"]["assets"] == 3);
}

TEST_CASE("manifest fails when generated manifest is invalid") {
  TempDir temp{"pmdocs-test-manifest-invalid"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "---\nstatus: live\n---\n# Home\n");

  const auto result = pmdocs::run(args({"manifest", root_string}));

  CHECK(result.exit_code == 1);
  CHECK(result.stderr_text.find("Manifest is invalid.") != std::string::npos);
}

TEST_CASE("plan supports existing records and delete behavior") {
  TempDir temp{"pmdocs-test-plan"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  const auto existing_path = temp.path() / "existing.json";
  const auto existing_string = existing_path.string();
  write_text(root / "index.md", "# Home\n");
  write_text(
    existing_path,
    R"([
      {
        "route": "/docs",
        "sourceHash": "old-hash",
        "sourcePath": "index.md",
        "title": "Home"
      },
      {
        "route": "/docs/old",
        "sourceHash": "old-hash",
        "sourcePath": "old.md",
        "title": "Old"
      }
    ])"
  );

  const auto result = pmdocs::run(args({"plan", root_string, "--existing", existing_string}));
  CHECK(result.exit_code == 0);
  CHECK(result.stdout_text.find("Update: 1") != std::string::npos);
  CHECK(result.stdout_text.find("Archive: 1") != std::string::npos);

  const auto ignored = pmdocs::run(args({"plan", root_string, "--existing", existing_string, "--delete-behavior", "ignore"}));
  CHECK(ignored.exit_code == 0);
  CHECK(ignored.stdout_text.find("Archive: 0") != std::string::npos);

  const auto json_result = pmdocs::run(args({"plan", root_string, "--json"}));
  REQUIRE(json_result.exit_code == 0);
  const auto plan = nlohmann::json::parse(json_result.stdout_text);
  CHECK(plan["docs"]["create"].size() == 1);
  CHECK(plan["assets"]["create"].size() == 0);
}

namespace {

bool has_issue(const nlohmann::json& issues, std::string_view code, std::string_view path) {
  for (const auto& issue : issues) {
    if (issue["code"] == code && issue.contains("path") && issue["path"] == path) {
      return true;
    }
  }

  return false;
}

std::vector<std::string> manifest_paths(const nlohmann::json& manifest) {
  std::vector<std::string> paths;

  for (const auto& file : manifest["files"]) {
    paths.push_back(file["path"].get<std::string>());
  }

  return paths;
}

bool contains_path(const std::vector<std::string>& paths, std::string_view path) {
  return std::find(paths.begin(), paths.end(), path) != paths.end();
}

} // namespace

TEST_CASE("docs walk applies build exclusions only at the root and reports every skipped path") {
  TempDir temp{"pmdocs-test-walk"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  write_text(root / "guides" / "build" / "index.md", "# Build guide\n");
  write_text(root / "guides" / "dist" / "page.md", "# Dist guide\n");
  write_text(root / "dist" / "generated.md", "# Generated\n");
  write_text(root / "build" / "out.md", "# Out\n");
  write_text(root / "guides" / "node_modules" / "pkg" / "readme.md", "# Dependency\n");
  write_text(root / "README.MD", "# Upper\n");
  write_text(root / "notes.markdown", "# Notes\n");
  write_text(root / ".draft.md", "# Draft\n");
  write_text(root / ".hidden" / "secret.md", "# Secret\n");
  write_text(root / "image.png", "png");
  std::filesystem::create_symlink(root / "index.md", root / "link.md");

  const auto result = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--json", "--no-skills", "--no-llms", "--no-llms-full"}));
  REQUIRE(result.exit_code == 0);
  const auto output = nlohmann::json::parse(result.stdout_text);
  const auto& warnings = output["validation"]["warnings"];
  std::vector<std::string> paths;
  for (const auto& file : output["validation"]["data"]["files"]) {
    paths.push_back(file["path"].get<std::string>());
  }

  CHECK(contains_path(paths, "guides/build/index.md"));
  CHECK(contains_path(paths, "guides/dist/page.md"));
  CHECK(contains_path(paths, ".draft.md"));
  CHECK(contains_path(paths, ".hidden/secret.md"));
  CHECK_FALSE(contains_path(paths, "dist/generated.md"));
  CHECK_FALSE(contains_path(paths, "build/out.md"));
  CHECK_FALSE(contains_path(paths, "guides/node_modules/pkg/readme.md"));
  CHECK_FALSE(contains_path(paths, "link.md"));
  CHECK(has_issue(warnings, "skipped_path", "dist"));
  CHECK(has_issue(warnings, "skipped_path", "build"));
  CHECK(has_issue(warnings, "skipped_path", "guides/node_modules"));
  CHECK(has_issue(warnings, "skipped_path", "README.MD"));
  CHECK(has_issue(warnings, "skipped_path", "notes.markdown"));
  CHECK(has_issue(warnings, "skipped_path", "link.md"));
  CHECK(has_issue(warnings, "hidden_path", ".draft.md"));
  CHECK(has_issue(warnings, "hidden_path", ".hidden/secret.md"));
  CHECK_FALSE(has_issue(warnings, "skipped_path", "image.png"));

  const auto skip_hidden = pmdocs::run(args({"manifest", root_string, "--source", "main-docs", "--skip-hidden", "--no-skills", "--no-llms", "--no-llms-full"}));
  REQUIRE(skip_hidden.exit_code == 0);
  const auto manifest_without_hidden = manifest_paths(nlohmann::json::parse(skip_hidden.stdout_text));
  CHECK_FALSE(contains_path(manifest_without_hidden, ".draft.md"));
  CHECK_FALSE(contains_path(manifest_without_hidden, ".hidden/secret.md"));
  CHECK(skip_hidden.stderr_text.find(".hidden: Skipped hidden directory (--skip-hidden).") != std::string::npos);

  const auto text = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills", "--no-llms", "--no-llms-full"}));
  CHECK(text.stdout_text.find("- README.MD: Skipped Markdown file with extension \".MD\"") != std::string::npos);
}

TEST_CASE("non-UTF-8 docs are reported with their path instead of crashing") {
  TempDir temp{"pmdocs-test-encoding"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  write_text(root / "latin1.md", std::string{"# Caf\xe9\n"});

  const auto validate = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills", "--no-llms", "--no-llms-full"}));
  CHECK(validate.exit_code == 1);
  CHECK(validate.stdout_text.find("- latin1.md: File content is not valid UTF-8") != std::string::npos);

  const auto json_result = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--json", "--no-skills", "--no-llms", "--no-llms-full"}));
  CHECK(json_result.exit_code == 1);
  const auto output = nlohmann::json::parse(json_result.stdout_text);
  CHECK(has_issue(output["validation"]["issues"], "invalid_encoding", "latin1.md"));

  const auto manifest = pmdocs::run(args({"manifest", root_string, "--source", "main-docs", "--no-skills", "--no-llms", "--no-llms-full"}));
  CHECK(manifest.exit_code == 1);
  CHECK(manifest.stderr_text.find("latin1.md: File content is not valid UTF-8") != std::string::npos);
  CHECK(manifest.stderr_text.find("type_error") == std::string::npos);

  const auto push = pmdocs::run(args({
    "push",
    root_string,
    "--source",
    "main-docs",
    "--endpoint",
    "https://example.invalid/api/documentation/sync",
    "--github-oidc",
    "--oidc-token-env",
    "PMDOCS_TEST_UNUSED_TOKEN",
    "--no-skills",
    "--no-llms",
    "--no-llms-full",
  }));
  CHECK(push.exit_code == 1);
  CHECK(push.stderr_text.find("latin1.md: File content is not valid UTF-8") != std::string::npos);
}

TEST_CASE("trailing separators in path arguments are handled") {
  TempDir temp{"pmdocs-test-trailing"};
  const auto docs = temp.path() / "mydocs";
  write_text(docs / "index.md", "# Home\n");
  const auto data_root = create_skill_fixture(temp.path());
  EnvGuard data_dir{"PMDOCS_DATA_DIR", data_root.string()};
  // The source id prefers GITHUB_REPOSITORY, which GitHub Actions always sets.
  EnvGuard repository{"GITHUB_REPOSITORY", ""};
  CwdGuard cwd{temp.path()};

  const auto validate = pmdocs::run(args({"validate", "./mydocs/", "--no-skills"}));
  CHECK(validate.exit_code == 0);
  CHECK(validate.stdout_text.find("Source: mydocs\n") != std::string::npos);

  const auto skill = pmdocs::run(args({"install", "skill", "--codex", "--out", "skillsout/", "--dry-run"}));
  CHECK(skill.exit_code == 0);
  CHECK(skill.stdout_text.find("payload-markdown: " + (temp.path() / "payload-markdown").lexically_normal().string()) != std::string::npos);

  std::filesystem::create_directories(temp.path() / "app" / "(payload)");
  const auto routes = pmdocs::run(args({"install", "routes", "--payload-app", "app/(payload)/", "--dry-run"}));
  CHECK(routes.exit_code == 0);
  CHECK(routes.stderr_text.empty());
}

TEST_CASE("validate, plan and push check the serialized request body size") {
  TempDir temp{"pmdocs-test-body-size"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  // 300 content bytes become 600+ body bytes because every quote is escaped.
  write_text(root / "index.md", std::string(300, '"'));

  const auto small = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills", "--no-llms", "--no-llms-full", "--max-total-bytes", "1000", "--max-body-bytes", "500", "--json"}));
  CHECK(small.exit_code == 1);
  const auto output = nlohmann::json::parse(small.stdout_text);
  CHECK(output["requestBodyBytes"].get<std::size_t>() > 600);
  CHECK(output["validation"]["issues"][0]["code"] == "body_too_large");

  const auto plan = pmdocs::run(args({"plan", root_string, "--source", "main-docs", "--no-skills", "--no-llms", "--no-llms-full", "--max-body-bytes", "500"}));
  CHECK(plan.exit_code == 1);
  CHECK(plan.stderr_text.find("above the server limit of 500 bytes") != std::string::npos);

  const auto push = pmdocs::run(args({
    "push", root_string, "--source", "main-docs", "--no-skills", "--no-llms", "--no-llms-full",
    "--endpoint", "https://example.invalid/api/documentation/sync",
    "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_UNUSED_TOKEN",
    "--max-body-bytes", "500",
  }));
  CHECK(push.exit_code == 1);
  CHECK(push.stderr_text.find("Sync request body is ") != std::string::npos);

  const auto large = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills", "--no-llms", "--no-llms-full", "--max-body-bytes", "10000"}));
  CHECK(large.exit_code == 0);
}

TEST_CASE("validate reports in-manifest route collisions per file") {
  TempDir temp{"pmdocs-test-collisions"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  write_text(root / "Index.md", "# Home again\n");
  write_text(root / "sub.md", "# Sub\n");
  write_text(root / "sub" / "index.md", "# Sub index\n");
  write_text(root / "Guide.md", "# Guide\n");
  write_text(root / "guide.md", "# guide\n");

  const auto result = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--json", "--no-skills", "--no-llms", "--no-llms-full"}));
  CHECK(result.exit_code == 1);
  const auto output = nlohmann::json::parse(result.stdout_text);
  const auto& issues = output["validation"]["issues"];
  CHECK(has_issue(issues, "route_collision", "index.md"));
  CHECK(has_issue(issues, "route_collision", "Index.md"));
  CHECK(has_issue(issues, "route_collision", "sub.md"));
  CHECK(has_issue(issues, "route_collision", "sub/index.md"));
  CHECK(has_issue(output["validation"]["warnings"], "route_case_collision", "Guide.md"));
  CHECK_FALSE(has_issue(issues, "route_collision", "Guide.md"));

  const auto text = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills", "--no-llms", "--no-llms-full"}));
  CHECK(text.stdout_text.find("- Index.md: Route \"/main-docs\" is also derived by index.md.") != std::string::npos);
}

TEST_CASE("push prints server issues, route collisions and conflicts per file") {
  TempDir temp{"pmdocs-test-push-details"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};
  const auto push = [&](const std::string& endpoint, bool json_output) {
    std::vector<std::string_view> arguments = {
      "push", root_string, "--endpoint", endpoint, "--source", "main-docs",
      "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--dry-run",
      "--no-skills", "--no-llms", "--no-llms-full",
    };
    if (json_output) {
      arguments.emplace_back("--json");
    }
    return pmdocs::run(arguments);
  };

  {
    SingleRequestServer server{
      400,
      R"({"ok":false,"error":{"code":"invalid_manifest","message":"Sync manifest is invalid.","issues":[{"code":"invalid_frontmatter","message":"Frontmatter field \"order\" must be a number.","path":"bad.md","severity":"error"},{"code":"route_whitespace","message":"Route segment has whitespace.","path":"a b.md","severity":"warning"}]}})",
    };
    const auto result = push(server.url(), false);
    CHECK(result.exit_code == 1);
    CHECK(result.stderr_text.find("Sync manifest is invalid.\n") != std::string::npos);
    CHECK(result.stderr_text.find("- bad.md: Frontmatter field \"order\" must be a number. [invalid_frontmatter]") != std::string::npos);
    CHECK(result.stderr_text.find("- a b.md: Route segment has whitespace. [warning: route_whitespace]") != std::string::npos);
    (void)server.captured_request();
  }

  {
    SingleRequestServer server{
      409,
      R"({"ok":false,"error":{"code":"route_collision","message":"One or more docs routes collide with an existing route reservation."},"routeCollisions":[{"reason":"exact_route_collision","route":"/main-docs/sub"},{"reason":"existing_doc_route_collision","route":"/main-docs","paths":["index.md"]}]})",
    };
    const auto result = push(server.url(), false);
    CHECK(result.exit_code == 1);
    CHECK(result.stderr_text.find("- /main-docs/sub (exact_route_collision)") != std::string::npos);
    CHECK(result.stderr_text.find("- /main-docs (existing_doc_route_collision): index.md") != std::string::npos);
    (void)server.captured_request();
  }

  {
    SingleRequestServer server{
      409,
      R"({"ok":false,"error":{"code":"manual_edit_conflict","message":"One or more docs were modified outside the docs sync workflow."},"conflicts":[{"reason":"manual_edit","route":"/main-docs","sourcePath":"index.md"}]})",
    };
    const auto result = push(server.url(), true);
    CHECK(result.exit_code == 1);
    const auto output = nlohmann::json::parse(result.stdout_text);
    CHECK(output["failure"]["code"] == "manual_edit_conflict");
    CHECK(output["failure"]["conflicts"][0]["sourcePath"] == "index.md");
    CHECK(output["failure"]["issues"].empty());
    CHECK(output["failure"]["routeCollisions"].empty());
    (void)server.captured_request();
  }
}

TEST_CASE("push refuses plain http endpoints on non-loopback hosts") {
  TempDir temp{"pmdocs-test-insecure-http"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  const auto keys = pmdocs::generate_ed25519_key_pair("pem");
  const auto key_path = temp.path() / "key.pem";
  const auto key_path_string = key_path.string();
  write_text(root / "index.md", "# Home\n");
  write_text(key_path, keys.private_key);
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};

  for (const auto* endpoint : {"http://docs.example.invalid/api/documentation/sync", "http://127.example.invalid/api/documentation/sync", "http://10.0.0.5/api/documentation/sync"}) {
    INFO(endpoint);
    const auto oidc = pmdocs::run(args({"push", root_string, "--endpoint", endpoint, "--source", "main-docs", "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--no-skills", "--no-llms", "--no-llms-full"}));
    CHECK(oidc.exit_code == 1);
    CHECK(oidc.stderr_text.find("Refusing to send docs sync credentials over plain http://") != std::string::npos);

    const auto signed_push = pmdocs::run(args({"push", root_string, "--endpoint", endpoint, "--source", "main-docs", "--key-id", "k", "--private-key-file", key_path_string, "--no-skills", "--no-llms", "--no-llms-full"}));
    CHECK(signed_push.exit_code == 1);
    CHECK(signed_push.stderr_text.find("Refusing to send docs sync credentials over plain http://") != std::string::npos);
  }

  // The explicit override reaches the network layer (and fails to resolve).
  const auto allowed = pmdocs::run(args({"push", root_string, "--endpoint", "http://docs.example.invalid/api/documentation/sync", "--source", "main-docs", "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--allow-insecure-http", "--no-skills", "--no-llms", "--no-llms-full"}));
  CHECK(allowed.exit_code == 1);
  CHECK(allowed.stderr_text.find("Refusing") == std::string::npos);
  CHECK(allowed.stderr_text.find("HTTP request failed") != std::string::npos);

  // Loopback stays allowed without the flag.
  SingleRequestServer server{200, R"({"ok":true,"summary":{}})"};
  const auto loopback = pmdocs::run(args({"push", root_string, "--endpoint", server.url(), "--source", "main-docs", "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--dry-run", "--no-skills", "--no-llms", "--no-llms-full"}));
  CHECK(loopback.exit_code == 0);
  (void)server.captured_request();
}

namespace {

class UmaskGuard {
public:
  explicit UmaskGuard(mode_t mask)
    : previous_{::umask(mask)}
  {}

  UmaskGuard(const UmaskGuard&) = delete;
  UmaskGuard& operator=(const UmaskGuard&) = delete;

  ~UmaskGuard() {
    ::umask(previous_);
  }

private:
  mode_t previous_;
};

mode_t file_mode(const std::filesystem::path& path) {
  struct stat info {};
  REQUIRE(::stat(path.c_str(), &info) == 0);
  return info.st_mode & 0777;
}

} // namespace

TEST_CASE("keygen creates the private key 0600 regardless of umask and on --force") {
  TempDir temp{"pmdocs-test-keygen-mode"};
  const auto out = temp.path() / "nested" / "keys";
  const auto out_string = out.string();
  UmaskGuard umask{0};

  const auto first = pmdocs::run(args({"keygen", "--out", out_string}));
  REQUIRE(first.exit_code == 0);
  CHECK(file_mode(out / "docs-sync-private.pem") == 0600);
  CHECK(file_mode(out) == 0700);
  CHECK(read_text(out / "docs-sync-private.pem").find("BEGIN PRIVATE KEY") != std::string::npos);

  std::filesystem::permissions(out / "docs-sync-private.pem", std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::group_read | std::filesystem::perms::others_read);
  REQUIRE(file_mode(out / "docs-sync-private.pem") == 0644);
  const auto forced = pmdocs::run(args({"keygen", "--out", out_string, "--force"}));
  REQUIRE(forced.exit_code == 0);
  CHECK(file_mode(out / "docs-sync-private.pem") == 0600);

  for (const auto& entry : std::filesystem::directory_iterator{out}) {
    CHECK(entry.path().filename().string().find(".tmp-") == std::string::npos);
  }
}

TEST_CASE("push warns when the private key file is readable by other users") {
  TempDir temp{"pmdocs-test-key-mode-warning"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  const auto keys = pmdocs::generate_ed25519_key_pair("pem");
  const auto key_path = temp.path() / "key.pem";
  const auto key_path_string = key_path.string();
  write_text(root / "index.md", "# Home\n");
  write_text(key_path, keys.private_key);
  std::filesystem::permissions(key_path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::group_read | std::filesystem::perms::others_read);

  SingleRequestServer server{200, R"({"ok":true,"summary":{}})"};
  const auto result = pmdocs::run(args({"push", root_string, "--endpoint", server.url(), "--source", "main-docs", "--key-id", "k", "--private-key-file", key_path_string, "--dry-run", "--no-skills", "--no-llms", "--no-llms-full"}));
  CHECK(result.exit_code == 0);
  CHECK(result.stderr_text.find("is accessible by other users (mode 0644)") != std::string::npos);
  (void)server.captured_request();

  std::filesystem::permissions(key_path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  SingleRequestServer second{200, R"({"ok":true,"summary":{}})"};
  const auto quiet = pmdocs::run(args({"push", root_string, "--endpoint", second.url(), "--source", "main-docs", "--key-id", "k", "--private-key-file", key_path_string, "--dry-run", "--no-skills", "--no-llms", "--no-llms-full"}));
  CHECK(quiet.exit_code == 0);
  CHECK(quiet.stderr_text.find("accessible by other users") == std::string::npos);
  (void)second.captured_request();
}

TEST_CASE("plan matches server route bases, publish state and existing assets") {
  TempDir temp{"pmdocs-test-plan-server"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  const auto llms = temp.path() / "llms.txt";
  const auto llms_string = llms.string();
  write_text(root / "b.md", "# B\n");
  write_text(root / "fx1" / "a.md", "# A\n");
  write_text(llms, "# llms\n");

  const auto routes_of = [](const nlohmann::json& plan) {
    std::map<std::string, std::string> routes;
    for (const auto& change : plan["docs"]["create"]) {
      routes[change["sourcePath"].get<std::string>()] = change["desired"]["route"].get<std::string>();
    }
    return routes;
  };

  const auto default_plan = nlohmann::json::parse(pmdocs::run(args({"plan", root_string, "--source", "fx1", "--no-skills", "--no-llms", "--no-llms-full", "--json"})).stdout_text);
  CHECK(default_plan["routeBase"] == "/fx1");
  CHECK(routes_of(default_plan)["fx1/a.md"] == "/fx1/a");

  const auto grouped = pmdocs::run(args({"plan", root_string, "--source", "fx1", "--route-base", "/grp/fx1", "--no-skills", "--no-llms", "--no-llms-full", "--json"}));
  REQUIRE(grouped.exit_code == 0);
  const auto grouped_plan = nlohmann::json::parse(grouped.stdout_text);
  CHECK(routes_of(grouped_plan)["b.md"] == "/grp/fx1/b");
  CHECK(routes_of(grouped_plan)["fx1/a.md"] == "/grp/fx1/fx1/a");

  const auto b_hash = pmdocs::sha256_hex("# B\n");
  const auto llms_hash = pmdocs::sha256_hex("# llms\n");
  write_text(temp.path() / "existing.json", R"([{"route":"/fx1/b","sourcePath":"b.md","sourceHash":")" + b_hash + R"(","status":"published"}])");
  write_text(temp.path() / "existing-assets.json", R"([{"sourcePath":"llms.txt","contentType":"text/plain; charset=utf-8","kind":"llms","route":"/llms.txt","sourceHash":")" + llms_hash + R"("},{"sourcePath":"old.txt","contentType":"text/plain; charset=utf-8","kind":"static"}])");
  const auto existing = (temp.path() / "existing.json").string();
  const auto existing_assets = (temp.path() / "existing-assets.json").string();

  const auto draft_plan = nlohmann::json::parse(pmdocs::run(args({"plan", root_string, "--source", "fx1", "--existing", existing, "--no-skills", "--no-llms", "--no-llms-full", "--json"})).stdout_text);
  CHECK(draft_plan["docs"]["update"].size() == 1);

  const auto published = pmdocs::run(args({"plan", root_string, "--source", "fx1", "--existing", existing, "--existing-assets", existing_assets, "--publish", "--llms", llms_string, "--no-skills", "--no-llms-full", "--json"}));
  REQUIRE(published.exit_code == 0);
  const auto published_plan = nlohmann::json::parse(published.stdout_text);
  CHECK(published_plan["publish"] == true);
  CHECK(published_plan["docs"]["unchanged"].size() == 1);
  CHECK(published_plan["docs"]["update"].empty());
  CHECK(published_plan["assets"]["unchanged"].size() == 1);
  CHECK(published_plan["assets"]["archive"].size() == 1);
  CHECK(published_plan["assets"]["create"].empty());

  const auto help = pmdocs::run(args({"plan", "--help"}));
  CHECK(help.stdout_text.find("--route-base") != std::string::npos);
  CHECK(help.stdout_text.find("--publish") != std::string::npos);
}

TEST_CASE("doctor reports missing skill data as degraded with a non-zero exit") {
  TempDir temp{"pmdocs-test-doctor-degraded"};
  const auto data_root = temp.path() / "empty-data";
  std::filesystem::create_directories(data_root);
  // Away from any node_modules/payload-markdown (the repository's own would count).
  CwdGuard cwd{temp.path()};

  {
    EnvGuard data_dir{"PMDOCS_DATA_DIR", data_root.string()};
    const auto degraded = pmdocs::run(args({"doctor"}));
    CHECK(degraded.exit_code == 1);
    CHECK(degraded.stdout_text.find("status: degraded") != std::string::npos);
    CHECK(degraded.stdout_text.find("cannot work") != std::string::npos);
  }

  {
    write_text(data_root / "skills" / "payload-markdown-docs" / "codex" / "SKILL.md", "# Skill\n");
    EnvGuard data_dir{"PMDOCS_DATA_DIR", data_root.string()};
    const auto primary_only = pmdocs::run(args({"doctor"}));
    CHECK(primary_only.exit_code == 1);
    CHECK(primary_only.stdout_text.find("status: degraded") != std::string::npos);
    CHECK(primary_only.stdout_text.find("payload-markdown skill was found neither") != std::string::npos);
  }

  {
    write_text(temp.path() / "node_modules" / "payload-markdown" / "skills" / "payload-markdown" / "codex" / "SKILL.md", "# PM\n");
    EnvGuard data_dir{"PMDOCS_DATA_DIR", data_root.string()};
    const auto from_project = pmdocs::run(args({"doctor"}));
    CHECK(from_project.exit_code == 0);
    CHECK(from_project.stdout_text.find("companion_skill_source: project: ") != std::string::npos);
    std::filesystem::remove_all(temp.path() / "node_modules");
  }

  {
    const auto full_data = create_skill_fixture(temp.path());
    EnvGuard data_dir{"PMDOCS_DATA_DIR", full_data.string()};
    const auto full = pmdocs::run(args({"doctor"}));
    CHECK(full.exit_code == 0);
    CHECK(full.stdout_text.find("diagnostics:") == std::string::npos);
  }
}

namespace {

constexpr std::string_view kStackToml = R"([project]
title = "Vaulthalla"

[[stack.languages]]
name = "C++23"

[[stack.libraries]]
name = "libpqxx"
)";

} // namespace

TEST_CASE("stack.toml adds project metadata to the manifest right after source") {
  TempDir temp{"pmdocs-test-stack-manifest"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");

  const auto without = pmdocs::run(args({"manifest", root_string, "--source", "main-docs", "--no-skills"}));
  REQUIRE(without.exit_code == 0);
  CHECK(without.stdout_text.find("\"project\"") == std::string::npos);

  write_text(root / "stack.toml", kStackToml);
  const auto with = pmdocs::run(args({"manifest", root_string, "--source", "main-docs", "--no-skills"}));
  REQUIRE(with.exit_code == 0);
  CHECK(with.stdout_text.find(R"("source":{"id":"main-docs"},"project":{"title":"Vaulthalla","stack":[{"category":"languages","items":[{"name":"C++23"}]},{"category":"libraries","items":[{"name":"libpqxx"}]}]},)") != std::string::npos);

  const auto manifest = nlohmann::json::parse(with.stdout_text);
  CHECK(manifest["files"].size() == 1);
  CHECK(manifest["files"][0]["path"] == "index.md");
}

TEST_CASE("stack.toml is never a docs page and adds no skipped-path warning") {
  TempDir temp{"pmdocs-test-stack-not-a-page"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  write_text(root / "stack.toml", kStackToml);

  const auto result = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills", "--json"}));
  REQUIRE(result.exit_code == 0);

  const auto output = nlohmann::json::parse(result.stdout_text);
  CHECK(output["fileCount"] == 1);
  CHECK(output["validation"]["warnings"].empty());
  CHECK(output["package"]["stackToml"] == "present");
  CHECK(output["project"]["title"] == true);
  CHECK(output["project"]["description"] == false);
  CHECK(output["project"]["technologies"] == 2);
  CHECK(output["validation"]["data"]["project"]["stack"].size() == 2);

  for (const auto& file : output["validation"]["data"]["files"]) {
    CHECK(file["path"] != "stack.toml");
  }

  const auto text = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills"}));
  CHECK(text.stdout_text.find("stack.toml: present (title, 2 technologies in 2 categories)\nStack: languages (1), libraries (1)\n") != std::string::npos);

  const auto plan = pmdocs::run(args({"plan", root_string, "--source", "main-docs", "--no-skills"}));
  REQUIRE(plan.exit_code == 0);
  CHECK(plan.stdout_text.find("stack.toml: present") != std::string::npos);
}

TEST_CASE("validate reports missing, empty and invalid stack.toml") {
  TempDir temp{"pmdocs-test-stack-invalid"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");

  const auto missing = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills"}));
  CHECK(missing.exit_code == 0);
  CHECK(missing.stdout_text.find("stack.toml: missing\n") != std::string::npos);

  write_text(root / "stack.toml", "[stack]\n");
  const auto empty = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills"}));
  CHECK(empty.exit_code == 0);
  CHECK(empty.stdout_text.find("stack.toml: present (empty stack, clears the synchronized stack)") != std::string::npos);

  write_text(root / "stack.toml", "[project]\ntitle = \"Only a title\"\n");
  const auto no_stack = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills", "--json"}));
  CHECK(no_stack.exit_code == 0);
  const auto no_stack_output = nlohmann::json::parse(no_stack.stdout_text);
  REQUIRE(no_stack_output["validation"]["warnings"].size() == 1);
  CHECK(no_stack_output["validation"]["warnings"][0]["code"] == "missing_stack");
  CHECK(no_stack_output["validation"]["warnings"][0]["path"] == "stack.toml");

  write_text(root / "stack.toml", "[[stack.languages]]\nname = \"\"\n\n[stack.tooling]\nname = \"Meson\"\n");
  const auto invalid = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills"}));
  CHECK(invalid.exit_code == 1);
  CHECK(invalid.stdout_text.find("stack.toml: invalid\n") != std::string::npos);
  CHECK(invalid.stdout_text.find("- stack.toml: stack.languages[0].name must not be empty.") != std::string::npos);
  CHECK(invalid.stdout_text.find("[[stack.tooling]]") != std::string::npos);

  const auto manifest = pmdocs::run(args({"manifest", root_string, "--source", "main-docs", "--no-skills"}));
  CHECK(manifest.exit_code == 1);

  write_text(root / "stack.toml", "[[stack.languages]\n");
  const auto syntax = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills"}));
  CHECK(syntax.exit_code == 1);
  CHECK(syntax.stdout_text.find("- stack.toml: stack.toml is not valid TOML (line 1, column") != std::string::npos);

  write_text(root / "stack.toml", std::string{"[project]\ntitle = \"\xff\"\n"});
  const auto encoding = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills"}));
  CHECK(encoding.exit_code == 1);
  CHECK(encoding.stdout_text.find("stack.toml is not valid UTF-8") != std::string::npos);
}

TEST_CASE("a symlinked stack.toml is not followed") {
  TempDir temp{"pmdocs-test-stack-symlink"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  write_text(temp.path() / "elsewhere.toml", kStackToml);
  std::filesystem::create_symlink(temp.path() / "elsewhere.toml", root / "stack.toml");

  const auto result = pmdocs::run(args({"validate", root_string, "--source", "main-docs", "--no-skills", "--json"}));
  REQUIRE(result.exit_code == 0);
  const auto output = nlohmann::json::parse(result.stdout_text);
  CHECK(output["package"]["stackToml"] == "missing");
  CHECK(output["project"].is_null());
  REQUIRE(output["validation"]["warnings"].size() == 1);
  CHECK(output["validation"]["warnings"][0]["path"] == "stack.toml");
}

TEST_CASE("push reports the server's project metadata result") {
  TempDir temp{"pmdocs-test-push-project"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  write_text(root / "stack.toml", kStackToml);
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};
  SingleRequestServer server{
    200,
    R"({"ok":true,"summary":{"update":1},"project":{"applied":true,"stack":"updated","title":"manual","description":"not_provided"}})",
  };

  const auto result = pmdocs::run(args({"push", root_string, "--endpoint", server.url(), "--source", "main-docs", "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--no-skills"}));
  CHECK(result.exit_code == 0);
  CHECK(result.stdout_text.find("Project metadata: stack updated, title manual, description not_provided\n") != std::string::npos);
  CHECK(result.stderr_text.find("predates project metadata") == std::string::npos);

  const auto request = server.captured_request();
  CHECK(request.find(R"("source":{"id":"main-docs"},"project":{"title":"Vaulthalla")") != std::string::npos);
}

TEST_CASE("push warns when an older server ignores stack.toml") {
  TempDir temp{"pmdocs-test-push-project-old"};
  const auto root = temp.path() / "docs";
  const auto root_string = root.string();
  write_text(root / "index.md", "# Home\n");
  write_text(root / "stack.toml", kStackToml);
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};

  {
    SingleRequestServer server{200, R"({"ok":true,"summary":{"update":1}})"};
    const auto result = pmdocs::run(args({"push", root_string, "--endpoint", server.url(), "--source", "main-docs", "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--no-skills"}));
    CHECK(result.exit_code == 0);
    CHECK(result.stdout_text.find("Project metadata: not synchronized (server too old)") != std::string::npos);
    CHECK(result.stderr_text.find("predates project metadata support (payload-markdown-docs < 1.3.0)") != std::string::npos);
    CHECK(result.stderr_text.find("were NOT") != std::string::npos);
    (void)server.captured_request();
  }

  {
    SingleRequestServer server{200, R"({"ok":true,"summary":{"update":1}})"};
    const auto result = pmdocs::run(args({"push", root_string, "--endpoint", server.url(), "--source", "main-docs", "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--no-skills", "--json"}));
    CHECK(result.exit_code == 0);
    const auto output = nlohmann::json::parse(result.stdout_text);
    CHECK(output["project"]["sent"] == true);
    CHECK(output["project"]["acknowledged"] == false);
    REQUIRE(output["warnings"].size() == 1);
    CHECK(output["warnings"][0]["code"] == "project_not_acknowledged");
    CHECK(result.stderr_text.find("predates project metadata") != std::string::npos);
    (void)server.captured_request();
  }

  // Without stack.toml there is nothing to acknowledge.
  std::filesystem::remove(root / "stack.toml");
  {
    SingleRequestServer server{200, R"({"ok":true,"summary":{"update":1}})"};
    const auto result = pmdocs::run(args({"push", root_string, "--endpoint", server.url(), "--source", "main-docs", "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--no-skills", "--json"}));
    CHECK(result.exit_code == 0);
    const auto output = nlohmann::json::parse(result.stdout_text);
    CHECK_FALSE(output.contains("project"));
    CHECK_FALSE(output.contains("warnings"));
    CHECK(result.stderr_text.find("predates project metadata") == std::string::npos);
    const auto request = server.captured_request();
    CHECK(request.find("\"project\"") == std::string::npos);
  }
}

namespace {

// A sync response body from a server with diagnostics (payload-markdown-docs >= 1.4).
std::string diagnostics_response(bool passed, bool strict, std::string_view extra = "") {
  return std::string{R"({"ok":true,"dryRun":true,"summary":{"create":2,"warnings":0},"syncRunId":"sync_d",)"}
    + std::string{extra}
    + R"("diagnostics":{"counts":{"error":0,"info":1,"warning":2},"items":[)"
      R"({"code":"unknown-theme","column":1,"line":7,"message":"Unknown theme \"warning\" on \"callout\".","path":"index.md","severity":"warning","source":"theme"},)"
      R"({"code":"broken_link","column":11,"line":9,"message":"Link \"./gone.md\" goes to /docs/gone, which no page or file of this docs set serves after this sync.","path":"index.md","severity":"warning","source":"link"},)"
      R"({"line":3,"message":"Unknown code language.","path":"z/last.md","severity":"info","source":"code"}],)"
      R"("omitted":0,"pages":{"checked":2,"total":2},"passed":)" + std::string{passed ? "true" : "false"}
    + R"(,"scope":"full","status":"checked","strict":)" + std::string{strict ? "true" : "false"} + R"(,"version":1}})";
}

void write_diagnostics_fixture(const std::filesystem::path& root) {
  write_text(root / "index.md", "# Home\n");
  write_text(root / "z" / "last.md", "# Last\n");
}

} // namespace

TEST_CASE("push prints server diagnostics grouped by file and keeps exit 0 without --strict") {
  TempDir temp{"pmdocs-test-push-diagnostics"};
  const auto root = temp.path() / "docs";
  write_diagnostics_fixture(root);
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};
  SingleRequestServer server{200, diagnostics_response(true, false)};
  const auto endpoint = server.url();

  const auto result = pmdocs::run(args({
    "push", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
    "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--dry-run",
  }));

  CHECK(result.exit_code == 0);
  CHECK(result.stdout_text.find(
    "Diagnostics: 2 warnings, 1 info (full check, 2 of 2 pages checked)\n"
    "\n"
    "index.md:7:1 warning unknown-theme Unknown theme \"warning\" on \"callout\".\n"
    "index.md:9:11 warning broken_link Link \"./gone.md\" goes to /docs/gone, which no page or file of this docs set serves after this sync.\n"
    "\n"
    "z/last.md:3 info code Unknown code language.\n"
  ) != std::string::npos);
  CHECK(result.stdout_text.find("Strict checks") == std::string::npos);
  // No --strict / --full-check: the request carries no checks key, exactly like older clients.
  CHECK(server.captured_request().find("\"checks\"") == std::string::npos);
}

TEST_CASE("push --strict and --full-check send manifest checks; a failed strict verdict exits 1") {
  TempDir temp{"pmdocs-test-push-strict"};
  const auto root = temp.path() / "docs";
  write_diagnostics_fixture(root);
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};

  {
    SingleRequestServer server{200, diagnostics_response(false, true)};
    const auto endpoint = server.url();
    const auto result = pmdocs::run(args({
      "push", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
      "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--dry-run", "--strict",
    }));

    CHECK(result.exit_code == 1);
    CHECK(result.stdout_text.find("Strict checks: failed\n") != std::string::npos);
    CHECK(result.stderr_text.find("Strict checks failed: 0 errors and 2 warnings. A sync of these docs would be rejected.") != std::string::npos);
    const auto request = server.captured_request();
    CHECK(request.find("\"publish\":false,\"checks\":{\"strict\":true},\"assets\"") != std::string::npos);
    CHECK(request.find("{\"version\":2,") != std::string::npos);
  }

  {
    SingleRequestServer server{200, diagnostics_response(true, false)};
    const auto endpoint = server.url();
    const auto result = pmdocs::run(args({
      "push", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
      "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--dry-run", "--full-check",
    }));

    CHECK(result.exit_code == 0);
    CHECK(server.captured_request().find("\"checks\":{\"full\":true}") != std::string::npos);
  }
}

TEST_CASE("push shows a rejected strict sync with its diagnostics and exits 1") {
  TempDir temp{"pmdocs-test-push-rejected"};
  const auto root = temp.path() / "docs";
  write_diagnostics_fixture(root);
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};
  const auto body = std::string{R"({"ok":false,"error":{"code":"diagnostics_failed","message":"Strict checks failed: 0 error(s) and 2 warning(s) in 1 file(s). No docs were written.","issues":[{"code":"unknown-theme","message":"line 7:1: x","path":"index.md","severity":"error"}]},)"}
    + diagnostics_response(false, true).substr(1);
  SingleRequestServer server{422, body};
  const auto endpoint = server.url();

  const auto result = pmdocs::run(args({
    "push", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
    "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--strict",
  }));

  CHECK(result.exit_code == 1);
  CHECK(result.stderr_text.find("Strict checks failed: 0 error(s) and 2 warning(s) in 1 file(s). No docs were written.\n\nDiagnostics:") != std::string::npos);
  CHECK(result.stderr_text.find("index.md:9:11 warning broken_link") != std::string::npos);
  // The per-issue list for older clients is not repeated.
  CHECK(result.stderr_text.find("Issues:") == std::string::npos);
  CHECK(server.captured_request().find("\"mode\":\"sync\"") != std::string::npos);
}

TEST_CASE("push against a server without diagnostics: unchanged without --strict, refused before writing with it") {
  TempDir temp{"pmdocs-test-push-old-server"};
  const auto root = temp.path() / "docs";
  write_diagnostics_fixture(root);
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};
  const auto old_body = R"({"ok":true,"summary":{"create":2},"syncRunId":"sync_old","deleteBehavior":"archive","publishRequested":false})";

  {
    SingleRequestServer server{200, old_body};
    const auto endpoint = server.url();
    const auto result = pmdocs::run(args({
      "push", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
      "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN",
    }));

    CHECK(result.exit_code == 0);
    CHECK(result.stdout_text.find("Diagnostics") == std::string::npos);
    CHECK(result.stderr_text.empty());
    const auto request = server.captured_request();
    // Without --strict the manifest stays version 1, exactly what older servers accept.
    CHECK(request.find("{\"version\":1,") != std::string::npos);
  }

  {
    // What a server before 1.4 answers to a strict (version 2) request: nothing is written.
    SingleRequestServer server{
      400,
      R"({"ok":false,"error":{"code":"invalid_manifest","message":"Sync manifest is invalid.","issues":[{"code":"invalid_version","message":"Manifest version must be 1.","severity":"error"}]}})",
    };
    const auto endpoint = server.url();
    const auto result = pmdocs::run(args({
      "push", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
      "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--strict",
    }));

    CHECK(result.exit_code == 1);
    CHECK(result.stderr_text.find("refused the strict request (manifest version 2) before doing anything: nothing was written.") != std::string::npos);
    CHECK(result.stderr_text.find("Manifest version must be 1.") == std::string::npos);
    const auto request = server.captured_request();
    CHECK(request.find("{\"version\":2,") != std::string::npos);
    CHECK(request.find("\"checks\":{\"strict\":true}") != std::string::npos);
  }

  {
    SingleRequestServer server{
      400,
      R"({"ok":false,"error":{"code":"invalid_manifest","message":"Sync manifest is invalid.","issues":[{"code":"invalid_version","message":"Manifest version must be 1.","severity":"error"}]}})",
    };
    const auto endpoint = server.url();
    const auto result = pmdocs::run(args({
      "plan", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
      "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--strict", "--json",
    }));

    CHECK(result.exit_code == 1);
    const auto output = nlohmann::json::parse(result.stdout_text);
    CHECK(output["diagnostics"].is_null());
    CHECK(output["warnings"][0]["code"] == "diagnostics_unavailable");
    CHECK(output["failure"]["code"] == "invalid_manifest");
    (void)server.captured_request();
  }
}

TEST_CASE("--full-check alone reports no strict verdict; budget and ignored checks are shown") {
  TempDir temp{"pmdocs-test-full-check-output"};
  const auto root = temp.path() / "docs";
  write_diagnostics_fixture(root);
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};
  const auto body = std::string{R"({"ok":true,"summary":{"create":2},"diagnostics":{"counts":{"error":0,"info":1,"warning":0},"ignored":["checks.full"],)"}
    + R"("items":[{"code":"full_check_ignored","message":"Ignored \u001b[2Jfull.","severity":"info","source":"sync"}],)"
    + R"("omitted":0,"pages":{"checked":3,"total":9,"unchecked":2},"passed":true,"scope":"changed","status":"checked","strict":false,"version":1}})";
  SingleRequestServer server{200, body};
  const auto endpoint = server.url();

  const auto result = pmdocs::run(args({
    "plan", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
    "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--full-check",
  }));

  CHECK(result.exit_code == 0);
  CHECK(result.stdout_text.find("Strict checks") == std::string::npos);
  CHECK(result.stdout_text.find("Diagnostics: 1 info (changed pages, 3 of 9 pages checked, 2 not checked (render budget))\n") != std::string::npos);
  CHECK(result.stdout_text.find("Ignored by the server: checks.full\n") != std::string::npos);
  // Control sequences from the server are never printed.
  CHECK(result.stdout_text.find("\x1b") == std::string::npos);
  CHECK(result.stdout_text.find("(docs set) info full_check_ignored Ignored ?[2Jfull.") != std::string::npos);
  const auto request = server.captured_request();
  CHECK(request.find("{\"version\":1,") != std::string::npos);
  CHECK(request.find("\"checks\":{\"full\":true}") != std::string::npos);
}

TEST_CASE("server error text is printed without control sequences") {
  TempDir temp{"pmdocs-test-safe-errors"};
  const auto root = temp.path() / "docs";
  write_diagnostics_fixture(root);
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};
  SingleRequestServer server{
    409,
    R"({"ok":false,"error":{"code":"manual_edit_conflict","message":"Bad \u001b]0;title\u0007 thing","issues":[{"code":"x","message":"m\u001b[31m","path":"index.md","severity":"error"}]}})",
  };
  const auto endpoint = server.url();
  const auto result = pmdocs::run(args({
    "push", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
    "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN",
  }));

  CHECK(result.exit_code == 1);
  CHECK(result.stderr_text.find('\x1b') == std::string::npos);
  CHECK(result.stderr_text.find('\x07') == std::string::npos);
  CHECK(result.stderr_text.find("Bad ?]0;title? thing") != std::string::npos);
  (void)server.captured_request();
}

TEST_CASE("plan --endpoint asks the server for a dry-run plan with diagnostics") {
  TempDir temp{"pmdocs-test-plan-endpoint"};
  const auto root = temp.path() / "docs";
  write_diagnostics_fixture(root);
  EnvGuard oidc{"PMDOCS_TEST_OIDC_TOKEN", "oidc-token"};

  {
    SingleRequestServer server{200, diagnostics_response(true, false)};
    const auto endpoint = server.url();
    const auto result = pmdocs::run(args({
      "plan", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
      "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--publish",
    }));

    CHECK(result.exit_code == 0);
    CHECK(result.stdout_text.rfind("pmdocs plan\n", 0) == 0);
    CHECK(result.stdout_text.find("Mode: dry-run\n") != std::string::npos);
    CHECK(result.stdout_text.find("Status: accepted\n") != std::string::npos);
    CHECK(result.stdout_text.find("z/last.md:3 info code Unknown code language.") != std::string::npos);
    const auto request = server.captured_request();
    CHECK(request.find("\"mode\":\"dry-run\"") != std::string::npos);
    CHECK(request.find("\"publish\":true") != std::string::npos);
  }

  {
    SingleRequestServer server{200, diagnostics_response(false, true)};
    const auto endpoint = server.url();
    const auto result = pmdocs::run(args({
      "plan", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
      "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN", "--strict", "--json",
    }));

    CHECK(result.exit_code == 1);
    const auto output = nlohmann::json::parse(result.stdout_text);
    CHECK(output["mode"] == "dry-run");
    CHECK(output["diagnosticsFailed"] == true);
    CHECK(output["diagnostics"]["counts"]["warning"] == 2);
    CHECK(output["diagnostics"]["items"][1]["code"] == "broken_link");
    CHECK(server.captured_request().find("\"checks\":{\"strict\":true}") != std::string::npos);
  }

  {
    // The docs set's own strict setting fails the plan even without --strict.
    SingleRequestServer server{200, diagnostics_response(false, true)};
    const auto endpoint = server.url();
    const auto result = pmdocs::run(args({
      "plan", root.string(), "--endpoint", endpoint, "--source", "payload-markdown-docs",
      "--github-oidc", "--oidc-token-env", "PMDOCS_TEST_OIDC_TOKEN",
    }));

    CHECK(result.exit_code == 1);
    CHECK(result.stdout_text.find("Strict checks: failed") != std::string::npos);
    (void)server.captured_request();
  }
}

TEST_CASE("plan without --endpoint keeps planning locally and refuses server-only checks") {
  TempDir temp{"pmdocs-test-plan-local-strict"};
  const auto root = temp.path() / "docs";
  write_diagnostics_fixture(root);

  const auto local = pmdocs::run(args({"plan", root.string(), "--source", "payload-markdown-docs", "--no-skills"}));
  CHECK(local.exit_code == 0);
  CHECK(local.stdout_text.find("Diagnostics") == std::string::npos);

  const auto strict = pmdocs::run(args({"plan", root.string(), "--source", "payload-markdown-docs", "--strict"}));
  CHECK(strict.exit_code == 1);
  CHECK(strict.stderr_text.find("--strict needs --endpoint") != std::string::npos);

  const auto full = pmdocs::run(args({"plan", root.string(), "--source", "payload-markdown-docs", "--full-check"}));
  CHECK(full.exit_code == 1);
  CHECK(full.stderr_text.find("--full-check needs --endpoint") != std::string::npos);

  const auto mixed = pmdocs::run(args({
    "plan", root.string(), "--source", "payload-markdown-docs", "--endpoint", "http://127.0.0.1:9/api/documentation/sync",
    "--existing", (root / "existing.json").string(),
  }));
  CHECK(mixed.exit_code == 1);
  CHECK(mixed.stderr_text.find("--existing and --existing-assets plan against local records") != std::string::npos);
}
