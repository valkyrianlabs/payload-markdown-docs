// `pmdocs facts` (see pmdocs/facts.hpp).

#include "pmdocs/facts.hpp"

#include "pmdocs/docs.hpp"
#include "pmdocs/docs_table.hpp"
#include "pmdocs/markdown_inline.hpp"

#include <CLI/CLI.hpp>
#include <toml++/toml.hpp>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <thread>
#include <tuple>
#include <utility>

extern char** environ;

namespace pmdocs::facts {
namespace {

using ordered_json = nlohmann::ordered_json;
namespace fs = std::filesystem;

constexpr std::size_t kMaxExtractorOutput = 64U * 1024U * 1024U;

std::string read_text_file(const fs::path& path) {
  std::ifstream input{path, std::ios::binary};

  if (!input) {
    throw std::runtime_error{"Could not read " + path.string()};
  }

  std::ostringstream out;
  out << input.rdbuf();
  return out.str();
}

bool is_source_name(std::string_view name) {
  // ^[A-Za-z0-9][A-Za-z0-9_.-]*$
  if (name.empty() || std::isalnum(static_cast<unsigned char>(name.front())) == 0) {
    return false;
  }

  return std::ranges::all_of(name, [](char ch) {
    return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_' || ch == '.' || ch == '-';
  });
}

std::string source_of(std::string_view id) {
  const auto colon = id.find(':');
  return colon == std::string_view::npos ? std::string{} : std::string{id.substr(0, colon)};
}

std::string json_quote(std::string_view value) {
  return ordered_json(std::string{value}).dump();
}

std::string display_path(const fs::path& path) {
  std::error_code error;
  const auto cwd = fs::current_path(error);

  if (!error) {
    const auto relative = path.lexically_normal().lexically_relative(cwd);

    if (!relative.empty() && !relative.string().starts_with("..")) {
      return relative.generic_string();
    }
  }

  return path.lexically_normal().generic_string();
}

fs::path without_trailing_separator(fs::path path) {
  if (!path.has_filename() && path.has_parent_path() && path != path.root_path()) {
    return path.parent_path();
  }

  return path;
}

fs::path absolute_path(const fs::path& path) {
  std::error_code error;
  auto absolute = fs::absolute(path, error);
  return without_trailing_separator((error ? path : absolute).lexically_normal());
}

// --- facts.toml --------------------------------------------------------------

[[noreturn]] void config_error(const fs::path& file, const std::string& message) {
  throw FactsError{kExitUsage, display_path(file) + ": " + message};
}

std::vector<std::string> string_array(const toml::node& node, const fs::path& file, const std::string& key) {
  const auto* array = node.as_array();

  if (array == nullptr) {
    config_error(file, key + " must be an array of strings.");
  }

  if (array->empty()) {
    config_error(file, key + " must not be empty.");
  }

  std::vector<std::string> out;

  for (const auto& item : *array) {
    const auto value = item.value<std::string>();

    if (!value) {
      config_error(file, key + " must be an array of strings.");
    }

    if (value->empty()) {
      config_error(file, key + " has an empty string.");
    }

    out.push_back(*value);
  }

  return out;
}

bool is_relative_pattern(std::string_view pattern) {
  if (pattern.empty() || pattern.front() == '/') {
    return false;
  }

  std::size_t start = 0;

  while (start <= pattern.size()) {
    const auto slash = pattern.find('/', start);
    const auto segment = pattern.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);

    if (segment == "..") {
      return false;
    }

    if (slash == std::string_view::npos) {
      break;
    }

    start = slash + 1;
  }

  return true;
}

// --- Fact values ---------------------------------------------------------------

bool is_scalar(const ordered_json& value) {
  return value.is_string() || value.is_number() || value.is_boolean() || value.is_null();
}

std::string json_type_name(const ordered_json& value) {
  if (value.is_array()) {
    return "an array";
  }

  if (value.is_object()) {
    return "an object";
  }

  return "not a scalar";
}

// A JSON number, strictly (-?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?).
bool is_json_number(std::string_view text) {
  static const std::regex number{R"(-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)"};
  return std::regex_match(std::string{text}, number);
}

ordered_json typed_value(std::string_view text) {
  if (text == "true") {
    return true;
  }

  if (text == "false") {
    return false;
  }

  if (text == "null") {
    return nullptr;
  }

  if (is_json_number(text)) {
    return ordered_json::parse(text);
  }

  return std::string{text};
}

// --- Running extractors (POSIX, no shell) -------------------------------------

struct ProcessResult {
  bool started = false;
  std::string start_error;
  bool timed_out = false;
  bool too_much_output = false;
  int status = 0;
  std::string out;
  std::string err;
};

void set_cloexec(int fd) {
  const auto flags = ::fcntl(fd, F_GETFD);

  if (flags >= 0) {
    ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
  }
}

bool make_pipe(int fds[2]) {
  if (::pipe(fds) != 0) {
    return false;
  }

  set_cloexec(fds[0]);
  set_cloexec(fds[1]);
  return true;
}

std::optional<std::string> find_program(const std::string& program, const fs::path& cwd) {
  if (program.find('/') != std::string::npos) {
    const auto path = fs::path{program}.is_absolute() ? fs::path{program} : cwd / program;
    return ::access(path.c_str(), X_OK) == 0 ? std::optional<std::string>{path.string()} : std::nullopt;
  }

  const char* path_env = std::getenv("PATH");
  const std::string path_value = path_env != nullptr ? path_env : "/usr/local/bin:/usr/bin:/bin";
  std::size_t start = 0;

  while (start <= path_value.size()) {
    const auto colon = path_value.find(':', start);
    auto dir = path_value.substr(start, colon == std::string::npos ? std::string::npos : colon - start);

    if (dir.empty()) {
      dir = ".";
    }

    const auto candidate = (fs::path{dir}.is_absolute() ? fs::path{dir} : cwd / dir) / program;
    struct stat info {};

    if (::stat(candidate.c_str(), &info) == 0 && S_ISREG(info.st_mode) && ::access(candidate.c_str(), X_OK) == 0) {
      return candidate.string();
    }

    if (colon == std::string::npos) {
      break;
    }

    start = colon + 1;
  }

  return std::nullopt;
}

ProcessResult run_process(const std::vector<std::string>& argv, const fs::path& cwd, const std::vector<std::string>& extra_env, int timeout_seconds) {
  ProcessResult result;
  const auto program = find_program(argv.front(), cwd);

  if (!program) {
    result.start_error = "program not found: " + argv.front();
    return result;
  }

  std::vector<std::string> environment;
  std::set<std::string> overridden;

  for (const auto& entry : extra_env) {
    overridden.insert(entry.substr(0, entry.find('=')));
  }

  for (char** item = environ; item != nullptr && *item != nullptr; ++item) {
    const std::string entry{*item};

    if (!overridden.contains(entry.substr(0, entry.find('=')))) {
      environment.push_back(entry);
    }
  }

  environment.insert(environment.end(), extra_env.begin(), extra_env.end());

  std::vector<char*> argv_pointers;
  std::vector<char*> env_pointers;

  for (const auto& item : argv) {
    argv_pointers.push_back(const_cast<char*>(item.c_str()));
  }

  argv_pointers.push_back(nullptr);

  for (const auto& item : environment) {
    env_pointers.push_back(const_cast<char*>(item.c_str()));
  }

  env_pointers.push_back(nullptr);

  int out_pipe[2];
  int err_pipe[2];
  int exec_pipe[2];

  if (!make_pipe(out_pipe)) {
    result.start_error = std::string{"pipe: "} + std::strerror(errno);
    return result;
  }

  if (!make_pipe(err_pipe)) {
    ::close(out_pipe[0]);
    ::close(out_pipe[1]);
    result.start_error = std::string{"pipe: "} + std::strerror(errno);
    return result;
  }

  if (!make_pipe(exec_pipe)) {
    for (const int fd : {out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]}) {
      ::close(fd);
    }

    result.start_error = std::string{"pipe: "} + std::strerror(errno);
    return result;
  }

  const std::string cwd_string = cwd.string();
  const auto pid = ::fork();

  if (pid < 0) {
    for (const int fd : {out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1], exec_pipe[0], exec_pipe[1]}) {
      ::close(fd);
    }

    result.start_error = std::string{"fork: "} + std::strerror(errno);
    return result;
  }

  if (pid == 0) {
    // Child: only async-signal-safe calls from here on.
    ::setpgid(0, 0);
    int failure = 0;

    if (::chdir(cwd_string.c_str()) != 0) {
      failure = errno;
    } else {
      const int null_fd = ::open("/dev/null", O_RDONLY);

      if (null_fd < 0 || ::dup2(null_fd, STDIN_FILENO) < 0 || ::dup2(out_pipe[1], STDOUT_FILENO) < 0
          || ::dup2(err_pipe[1], STDERR_FILENO) < 0) {
        failure = errno;
      } else {
        ::execve(program->c_str(), argv_pointers.data(), env_pointers.data());
        failure = errno;
      }
    }

    [[maybe_unused]] const auto written = ::write(exec_pipe[1], &failure, sizeof(failure));
    ::_exit(127);
  }

  ::close(out_pipe[1]);
  ::close(err_pipe[1]);
  ::close(exec_pipe[1]);

  int exec_errno = 0;
  ssize_t exec_read = 0;

  do {
    exec_read = ::read(exec_pipe[0], &exec_errno, sizeof(exec_errno));
  } while (exec_read < 0 && errno == EINTR);

  ::close(exec_pipe[0]);

  if (exec_read == static_cast<ssize_t>(sizeof(exec_errno))) {
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);
    int status = 0;
    ::waitpid(pid, &status, 0);
    result.start_error = "could not run " + argv.front() + ": " + std::strerror(exec_errno);
    return result;
  }

  result.started = true;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{timeout_seconds};
  bool out_open = true;
  bool err_open = true;
  char buffer[65536];

  const auto kill_child = [&]() {
    ::kill(-pid, SIGKILL);
    ::kill(pid, SIGKILL);
  };

  while (out_open || err_open) {
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();

    if (remaining <= 0) {
      result.timed_out = true;
      kill_child();
      break;
    }

    pollfd fds[2];
    nfds_t count = 0;

    if (out_open) {
      fds[count++] = {out_pipe[0], POLLIN, 0};
    }

    if (err_open) {
      fds[count++] = {err_pipe[0], POLLIN, 0};
    }

    const auto ready = ::poll(fds, count, static_cast<int>(std::min<long long>(remaining, 1000)));

    if (ready < 0) {
      if (errno == EINTR) {
        continue;
      }

      kill_child();
      break;
    }

    for (nfds_t index = 0; index < count; ++index) {
      if ((fds[index].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
        continue;
      }

      const auto read_count = ::read(fds[index].fd, buffer, sizeof(buffer));
      const bool is_out = fds[index].fd == out_pipe[0];

      if (read_count <= 0) {
        if (read_count < 0 && errno == EINTR) {
          continue;
        }

        (is_out ? out_open : err_open) = false;
        continue;
      }

      auto& target = is_out ? result.out : result.err;
      target.append(buffer, static_cast<std::size_t>(read_count));

      if (result.out.size() + result.err.size() > kMaxExtractorOutput) {
        result.too_much_output = true;
        kill_child();
        out_open = false;
        err_open = false;
      }
    }
  }

  ::close(out_pipe[0]);
  ::close(err_pipe[0]);

  // The pipes are closed; wait for the process within what is left of the timeout.
  int status = 0;

  while (true) {
    const auto waited = ::waitpid(pid, &status, result.timed_out || result.too_much_output ? 0 : WNOHANG);

    if (waited == pid) {
      break;
    }

    if (waited < 0 && errno != EINTR) {
      break;
    }

    if (std::chrono::steady_clock::now() >= deadline) {
      result.timed_out = true;
      kill_child();
      ::waitpid(pid, &status, 0);
      break;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }

  result.status = status;
  return result;
}

std::string tail_lines(const std::string& text, std::size_t count) {
  std::vector<std::string> lines;
  std::istringstream input{text};
  std::string line;

  while (std::getline(input, line)) {
    lines.push_back(line);
  }

  std::string out;
  const auto start = lines.size() > count ? lines.size() - count : 0;

  for (auto index = start; index < lines.size(); ++index) {
    out += "    " + lines[index] + "\n";
  }

  return out;
}

[[noreturn]] void extraction_error(const std::string& source, const std::string& message, const std::string& detail = {}) {
  throw FactsError{kExitExtraction, "Source \"" + source + "\" failed: " + message + (detail.empty() ? "" : "\n" + detail)};
}

FactMap run_source(const SourceConfig& source, const FactsConfig& config) {
  const std::vector<std::string> env{
    "PMDOCS_FACTS_ROOT=" + config.root.string(),
    "PMDOCS_FACTS_SOURCE=" + source.name,
    "PMDOCS_FACTS_DOCS=" + config.docs.string(),
  };
  const auto result = run_process(source.run, config.root, env, source.timeout_seconds);
  const auto stderr_detail = result.err.empty() ? std::string{} : "  stderr:\n" + tail_lines(result.err, 20);

  if (!result.started) {
    extraction_error(source.name, result.start_error + " (run is executed without a shell, in " + display_path(config.root) + ")");
  }

  if (result.timed_out) {
    extraction_error(source.name, "timed out after " + std::to_string(source.timeout_seconds) + " s (raise timeout in facts.toml if it is just slow)", stderr_detail);
  }

  if (result.too_much_output) {
    extraction_error(source.name, "printed more than 64 MiB", stderr_detail);
  }

  if (WIFSIGNALED(result.status)) {
    extraction_error(source.name, "was killed by signal " + std::to_string(WTERMSIG(result.status)), stderr_detail);
  }

  if (!WIFEXITED(result.status) || WEXITSTATUS(result.status) != 0) {
    extraction_error(source.name, "exited with status " + std::to_string(WEXITSTATUS(result.status)), stderr_detail);
  }

  FactMap facts;

  for (auto& fact : parse_extractor_output(source.name, result.out)) {
    facts.emplace(fact.id, std::move(fact));
  }

  return facts;
}

// Matches one path segment against a glob segment (`*`, `?`).
bool segment_matches(std::string_view pattern, std::string_view name) {
  if (!name.empty() && name.front() == '.' && (pattern.empty() || pattern.front() != '.')) {
    return false;
  }

  std::size_t p = 0;
  std::size_t n = 0;
  std::size_t star = std::string_view::npos;
  std::size_t resume = 0;

  while (n < name.size()) {
    if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == name[n])) {
      ++p;
      ++n;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      resume = n;
    } else if (star != std::string_view::npos) {
      p = star + 1;
      n = ++resume;
    } else {
      return false;
    }
  }

  while (p < pattern.size() && pattern[p] == '*') {
    ++p;
  }

  return p == pattern.size();
}

bool has_wildcard(std::string_view segment) {
  return segment.find_first_of("*?") != std::string_view::npos;
}

void glob_expand(const fs::path& root, const std::string& relative, const std::vector<std::string>& segments, std::size_t index, std::set<std::string>& out) {
  const auto directory = relative.empty() ? root : root / relative;
  const auto join = [&](const std::string& name) { return relative.empty() ? name : relative + "/" + name; };

  if (index == segments.size()) {
    return;
  }

  const auto& segment = segments[index];
  const bool last = index + 1 == segments.size();
  std::error_code error;

  if (segment == "**") {
    if (last) {
      // `dir/**` matches every file below dir.
      for (fs::recursive_directory_iterator it{directory, error}, end; !error && it != end; it.increment(error)) {
        const auto name = it->path().filename().string();

        if (it->is_symlink(error) || (!name.empty() && name.front() == '.')) {
          if (it->is_directory(error)) {
            it.disable_recursion_pending();
          }

          continue;
        }

        if (it->is_regular_file(error)) {
          out.insert(it->path().lexically_relative(root).generic_string());
        }
      }

      return;
    }

    glob_expand(root, relative, segments, index + 1, out);

    for (fs::directory_iterator it{directory, error}, end; !error && it != end; it.increment(error)) {
      const auto name = it->path().filename().string();

      if (!it->is_symlink(error) && it->is_directory(error) && !name.starts_with(".")) {
        glob_expand(root, join(name), segments, index, out);
      }
    }

    return;
  }

  if (segment == ".") {
    glob_expand(root, relative, segments, index + 1, out);
    return;
  }

  const auto visit = [&](const std::string& name) {
    const auto path = directory / name;
    std::error_code status_error;

    if (last) {
      if (fs::is_regular_file(fs::symlink_status(path, status_error)) || (fs::is_symlink(fs::symlink_status(path, status_error)) && fs::is_regular_file(path, status_error))) {
        out.insert(join(name));
      }
    } else if (fs::is_directory(fs::symlink_status(path, status_error))) {
      glob_expand(root, join(name), segments, index + 1, out);
    }
  };

  if (!has_wildcard(segment)) {
    visit(segment);
    return;
  }

  for (fs::directory_iterator it{directory, error}, end; !error && it != end; it.increment(error)) {
    const auto name = it->path().filename().string();

    if (segment_matches(segment, name)) {
      visit(name);
    }
  }
}

FactMap scan_source(const SourceConfig& source, const FactsConfig& config) {
  std::set<std::string> files;

  for (const auto& pattern : source.scan) {
    std::set<std::string> matched;
    std::vector<std::string> segments;
    std::size_t start = 0;

    while (true) {
      const auto slash = pattern.find('/', start);
      const auto segment = pattern.substr(start, slash == std::string::npos ? std::string::npos : slash - start);

      if (!segment.empty()) {
        segments.push_back(segment);
      }

      if (slash == std::string::npos) {
        break;
      }

      start = slash + 1;
    }

    glob_expand(config.root, "", segments, 0, matched);

    if (matched.empty()) {
      extraction_error(source.name, "scan pattern \"" + pattern + "\" matches no file below " + display_path(config.root) + " (a stale pattern fails, so nothing is silently unchecked)");
    }

    files.insert(matched.begin(), matched.end());
  }

  FactMap facts;

  for (const auto& file : files) {
    std::string text;

    try {
      text = read_text_file(config.root / file);
    } catch (const std::exception& error) {
      extraction_error(source.name, error.what());
    }

    for (auto& fact : scan_fact_markers(source.name, file, text, source.literal)) {
      if (const auto existing = facts.find(fact.id); existing != facts.end()) {
        extraction_error(source.name, "duplicate id " + json_quote(fact.id) + " at " + fact.source_location().value_or(file) + " (first at " + existing->second.source_location().value_or("?") + ")");
      }

      facts.emplace(fact.id, std::move(fact));
    }
  }

  return facts;
}

// --- Comparison (contract "check rules") ---------------------------------------

std::string lower(std::string_view value) {
  std::string out{value};
  std::ranges::transform(out, out.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return out;
}

bool is_empty_mark(const docs::DocsKind& kind, std::string_view text) {
  return std::ranges::find(kind.empty, text) != kind.empty.end();
}

std::optional<long double> parse_cell_number(std::string_view text) {
  if (!is_json_number(text)) {
    return std::nullopt;
  }

  try {
    return std::stold(std::string{text});
  } catch (...) {
    return std::nullopt;
  }
}

// Whether a non-blank cell value agrees with the fact's value.
bool value_matches(const ordered_json& fact_value, const std::string& cell, const docs::DocsKind& kind) {
  if (fact_value.is_null()) {
    return cell.empty() || is_empty_mark(kind, cell);
  }

  if (fact_value.is_boolean()) {
    const auto lowered = lower(cell);
    return fact_value.get<bool>() ? (lowered == "true" || lowered == "yes" || lowered == "on")
                                  : (lowered == "false" || lowered == "no" || lowered == "off");
  }

  if (fact_value.is_number()) {
    if (!is_json_number(cell)) {
      return false;
    }

    if (fact_value.is_number_integer() && cell.find_first_of(".eE") == std::string::npos) {
      const auto parsed = ordered_json::parse(cell);

      if (parsed.is_number_integer()) {
        return parsed == fact_value;
      }
    }

    const auto number = parse_cell_number(cell);
    return number && *number == fact_value.get<long double>();
  }

  const auto expected = markdown::collapse_whitespace(fact_value.get<std::string>());

  if (expected.empty()) {
    return cell.empty() || is_empty_mark(kind, cell);
  }

  return markdown::collapse_whitespace(cell) == expected;
}

std::string display_value(const ordered_json& value) {
  return value.is_string() ? json_quote(value.get<std::string>()) : value.dump();
}

std::string slug(std::string_view value) {
  std::string out;
  bool dash = false;

  for (const char raw : lower(value)) {
    if ((raw >= 'a' && raw <= 'z') || (raw >= '0' && raw <= '9')) {
      if (dash && !out.empty()) {
        out += '-';
      }

      dash = false;
      out += raw;
    } else if (raw != '\'' && raw != '"') {
      dash = true;
    }
  }

  return out;
}

// The fact field a docs field key binds: the same key, else the one field
// whose slug is the key (a header "Max parts" is the field max_parts).
std::optional<std::pair<std::string, const ordered_json*>> fact_field_for(const Fact& fact, const std::string& key) {
  if (const auto* exact = fact.field(key)) {
    return std::make_pair(key, exact);
  }

  std::optional<std::pair<std::string, const ordered_json*>> found;

  for (const auto& [name, value] : fact.fields.items()) {
    if (slug(name) == key) {
      if (found) {
        return std::nullopt;
      }

      found = std::make_pair(name, &value);
    }
  }

  return found;
}

// --- Formatting values the way `fill` writes them ------------------------------

std::string code_span(const std::string& text) {
  std::size_t longest = 0;
  std::size_t run = 0;

  for (const char ch : text) {
    run = ch == '`' ? run + 1 : 0;
    longest = std::max(longest, run);
  }

  const std::string fence(longest + 1, '`');
  const bool pad = !text.empty() && (text.front() == '`' || text.back() == '`');
  return fence + (pad ? " " : "") + text + (pad ? " " : "") + fence;
}

std::string escape_pipes(const std::string& text) {
  std::string out;

  for (std::size_t index = 0; index < text.size(); ++index) {
    if (text[index] == '|' && (index == 0 || text[index - 1] != '\\')) {
      out += "\\|";
    } else {
      out += text[index];
    }
  }

  return out;
}

std::string value_text(const ordered_json& value) {
  if (value.is_string()) {
    return markdown::collapse_whitespace(value.get<std::string>());
  }

  if (value.is_boolean()) {
    return value.get<bool>() ? "yes" : "no";
  }

  return value.dump();
}

// A cell's Markdown for a value; nullopt for an explicit null (writes nothing).
std::optional<std::string> format_cell(const ordered_json& value, const docs::KindField& field) {
  if (value.is_null()) {
    return std::nullopt;
  }

  const auto text = value_text(value);

  if (text.empty()) {
    return std::nullopt;
  }

  if (value.is_boolean() || field.prose || !(field.render == "code" || field.render == "type")) {
    return escape_pipes(text);
  }

  return escape_pipes(code_span(text));
}

// An attribute value for a value (attribute values of code/type fields are literal).
std::optional<std::string> format_attribute(const ordered_json& value) {
  if (value.is_null()) {
    return std::nullopt;
  }

  const auto text = value_text(value);
  return text.empty() ? std::nullopt : std::optional<std::string>{text};
}

// --- The docs side ---------------------------------------------------------------

struct Page {
  std::string docs_path;
  fs::path file;
  std::string display;
  std::string content;
  docs::DocsExtraction extraction;
};

enum class BindingKind { Explicit, Implicit, Inline };

const char* binding_kind_name(BindingKind kind) {
  return kind == BindingKind::Explicit ? "explicit" : kind == BindingKind::Inline ? "inline" : "implicit";
}

struct Binding {
  const Page* page = nullptr;
  const docs::DocsTableModel* table = nullptr;
  const docs::DocsModelEntry* row = nullptr;
  const docs::StandaloneEntryModel* standalone = nullptr;
  const docs::InlineFact* inline_fact = nullptr;
  std::string id;
  BindingKind kind = BindingKind::Implicit;
  std::size_t line = 0;
  std::size_t column = 1;
};

struct Finding {
  std::string path;
  std::size_t line = 0;
  std::size_t column = 1;
  std::string code;
  bool error = true;
  std::string message;
  std::optional<std::string> fact;
  std::optional<std::string> field;
};

std::size_t column_of(const std::string& content, std::size_t offset) {
  const auto line_start = content.rfind('\n', offset == 0 ? 0 : offset - 1);
  return offset - (line_start == std::string::npos ? 0 : line_start + 1) + 1;
}

class Workspace {
public:
  explicit Workspace(const FactsCommandOptions& options) : options_{options} {}

  void load() {
    config_ = load_facts_config(options_.paths);

    if (config_.spec) {
      try {
        spec_ = docs::parse_directive_spec(ordered_json::parse(read_text_file(*config_.spec)));
      } catch (const std::exception& error) {
        throw FactsError{kExitUsage, display_path(config_.file) + ": spec " + display_path(*config_.spec) + ": " + error.what()};
      }
    } else {
      spec_ = docs::builtin_directive_spec();
    }

    // Every command extracts afresh, before anything else is read or written.
    facts_ = extract_facts(config_);
  }

  void read_docs() {
    std::vector<std::string> problems;
    std::vector<DocsMarkdownPage> raw_pages;

    try {
      raw_pages = read_docs_markdown_pages(config_.docs, problems);
    } catch (const std::exception& error) {
      throw FactsError{kExitUsage, error.what()};
    }

    if (!problems.empty()) {
      std::string message = "Could not read the docs:";

      for (const auto& problem : problems) {
        message += "\n  " + problem;
      }

      throw FactsError{kExitUsage, message};
    }

    pages_.reserve(raw_pages.size());

    for (auto& raw : raw_pages) {
      Page page;
      page.docs_path = raw.path;
      page.file = config_.docs / raw.path;
      page.display = display_path(page.file);
      page.content = std::move(raw.content);
      page.extraction = docs::extract_docs_tables(page.content, spec_);
      pages_.push_back(std::move(page));
    }

    for (const auto& page : pages_) {
      collect_bindings(page);
    }
  }

  bool selected(const Page& page) const {
    if (options_.arguments.empty() || (options_.command != "fill" && options_.command != "check")) {
      return true;
    }

    const auto file = absolute_path(page.file);

    return std::ranges::any_of(options_.arguments, [&](const std::string& argument) {
      const auto wanted = absolute_path(argument);
      const auto relative = file.lexically_relative(wanted);
      return !relative.empty() && !relative.string().starts_with("..");
    });
  }

  void check_selection() const {
    if (options_.command != "fill" && options_.command != "check") {
      return;
    }

    for (const auto& argument : options_.arguments) {
      std::error_code error;

      if (!fs::exists(argument, error)) {
        throw FactsError{kExitUsage, "No such file or directory: " + argument};
      }
    }
  }

  const FactsConfig& config() const { return config_; }
  const docs::DocsKind& default_kind() const { return *spec_.find_kind(spec_.default_kind); }
  const FactMap& facts() const { return facts_; }
  const std::vector<Page>& pages() const { return pages_; }
  const std::vector<Binding>& bindings() const { return bindings_; }

  const Fact* fact(const std::string& id) const {
    const auto found = facts_.find(id);
    return found == facts_.end() ? nullptr : &found->second;
  }

private:
  const FactsCommandOptions& options_;
  FactsConfig config_;
  docs::DirectiveSpec spec_;
  FactMap facts_;
  std::vector<Page> pages_;
  std::vector<Binding> bindings_;

  void collect_bindings(const Page& page) {
    for (const auto& table : page.extraction.tables) {
      for (const auto& row : table.entries) {
        if (row.synthetic || row.unbound) {
          continue;
        }

        Binding binding;
        binding.page = &page;
        binding.table = &table;
        binding.row = &row;
        binding.line = row.place ? row.place->line : (table.place ? table.place->line : 0);
        binding.column = row.place ? row.place->column : 1;

        if (row.fact) {
          binding.id = *row.fact;
          binding.kind = BindingKind::Explicit;

          if (row.fact_location) {
            binding.line = row.fact_location->line;
            binding.column = column_of(page.content, row.fact_location->content_begin);
          }
        } else if (const auto implicit = docs::implicit_fact_id(table, row)) {
          binding.id = *implicit;
        } else {
          continue;
        }

        bindings_.push_back(std::move(binding));
      }
    }

    for (const auto& inline_fact : page.extraction.inline_facts) {
      if (!inline_fact.id) {
        continue;
      }

      Binding binding;
      binding.page = &page;
      binding.inline_fact = &inline_fact;
      binding.id = *inline_fact.id;
      binding.kind = BindingKind::Inline;
      binding.line = inline_fact.line;
      binding.column = inline_fact.column;
      bindings_.push_back(std::move(binding));
    }

    for (const auto& entry : page.extraction.entries) {
      if (!entry.fact || entry.unbound) {
        continue;
      }

      Binding binding;
      binding.page = &page;
      binding.standalone = &entry;
      binding.id = *entry.fact;
      binding.kind = BindingKind::Explicit;
      binding.line = entry.entry->place ? entry.entry->place->line : 0;
      binding.column = entry.entry->place ? entry.entry->place->column : 1;
      bindings_.push_back(std::move(binding));
    }
  }
};

const docs::DocsFields& binding_fields(const Binding& binding) {
  return binding.row != nullptr ? binding.row->fields : binding.standalone->fields;
}

const docs::DocsKind& binding_kind(const Binding& binding) {
  return binding.table != nullptr ? binding.table->kind : binding.standalone->kind;
}

std::string binding_label(const Binding& binding) {
  if (binding.inline_fact != nullptr) {
    return ":fact " + binding.id;
  }

  if (binding.row != nullptr) {
    return binding.row->key.empty() ? binding.row->name : binding.row->key;
  }

  return binding.standalone->name;
}

bool is_kept(const Binding& binding, const std::string& field) {
  if (binding.table == nullptr) {
    return false;
  }

  return std::ranges::any_of(binding.table->keep, [&](const docs::KeepItem& item) {
    return item.field == field && (item.row == binding.row->key || item.row == binding.row->name);
  });
}

std::size_t field_line(const Binding& binding, const docs::DocsField& field) {
  if (field.location) {
    return field.location->line;
  }

  if (field.entry != nullptr && field.entry->place) {
    return field.entry->place->line;
  }

  return binding.line;
}

std::size_t field_column(const Binding& binding, const docs::DocsField& field) {
  if (field.location) {
    return column_of(binding.page->content, field.location->content_begin);
  }

  if (field.entry != nullptr && field.entry->place) {
    return field.entry->place->column;
  }

  return binding.column;
}

std::string how_formed(const Binding& binding) {
  if (binding.inline_fact != nullptr) {
    return "inline :fact " + binding.inline_fact->raw;
  }

  if (binding.kind == BindingKind::Explicit) {
    const auto raw = binding.row != nullptr ? binding.row->fact_raw.value_or("") : binding.standalone->fact_raw.value_or("");
    return "explicit fact " + json_quote(markdown::collapse_whitespace(raw));
  }

  return "implicit: from=" + json_quote(binding.table->from.value_or("")) + " + key " + json_quote(binding.row->key);
}

// The facts a complete table's `from` covers, keyed by their remainder.
std::vector<std::pair<std::string, const Fact*>> complete_universe(const docs::DocsTableModel& table, const FactMap& facts, const docs::DirectiveSpec& spec) {
  std::vector<std::pair<std::string, const Fact*>> universe;
  const auto& from = *table.from;
  const std::string joiner = from.ends_with(":") ? "" : table.tree.value_or(" ");
  const auto prefix = from + joiner;
  const bool tree = table.tree.has_value() || std::ranges::any_of(table.entries, [](const docs::DocsModelEntry& entry) { return entry.depth > 0; });
  std::set<std::string> kinds;

  if (table.kind.name != spec.default_kind) {
    kinds.insert(table.kind.entry);

    for (const auto& rule : table.kind.entry_kinds) {
      kinds.insert(rule.kind);
    }
  }

  for (auto it = facts.lower_bound(prefix); it != facts.end() && it->first.starts_with(prefix); ++it) {
    const auto remainder = it->first.substr(prefix.size());

    if (remainder.empty()) {
      continue;
    }

    if (!tree && !joiner.empty() && remainder.find(joiner) != std::string::npos) {
      continue;
    }

    if (const auto* kind = it->second.field("kind"); kind != nullptr && kind->is_string() && !kinds.empty()
        && !kinds.contains(kind->get<std::string>())) {
      continue;
    }

    universe.emplace_back(remainder, &it->second);
  }

  return universe;
}

bool omitted(const docs::DocsTableModel& table, const std::string& remainder) {
  const auto separator = table.tree.value_or(" ");

  return std::ranges::any_of(table.omit, [&](const std::string& key) {
    return remainder == key || remainder.starts_with(key + separator) || (separator != " " && remainder.starts_with(key + " "));
  });
}

std::string format_findings_text(std::vector<Finding> findings, const Workspace& workspace, std::size_t files) {
  std::ranges::stable_sort(findings, [](const Finding& left, const Finding& right) {
    if (left.error != right.error) {
      return left.error;
    }

    if (left.path != right.path) {
      return left.path < right.path;
    }

    return std::tie(left.line, left.column) < std::tie(right.line, right.column);
  });

  std::ostringstream out;
  std::size_t errors = 0;
  std::size_t notes = 0;

  for (const auto& finding : findings) {
    (finding.error ? errors : notes) += 1;
    out << finding.path << ":" << finding.line << ":" << finding.column << ": " << finding.code << ": " << finding.message << "\n";
  }

  out << "pmdocs facts check: " << errors << (errors == 1 ? " error, " : " errors, ") << notes << (notes == 1 ? " note" : " notes")
      << " in " << files << (files == 1 ? " page" : " pages") << " (" << workspace.facts().size() << " facts from "
      << workspace.config().sources.size() << (workspace.config().sources.size() == 1 ? " source" : " sources") << ").\n";
  return out.str();
}

CommandResult error_result(const FactsError& error) {
  return {error.exit_code(), "", "pmdocs facts: " + std::string{error.what()} + "\n"};
}

std::string summary_start(const Fact& fact, std::size_t width) {
  const auto* summary = fact.field("summary");

  if (summary == nullptr || !summary->is_string()) {
    return {};
  }

  auto text = markdown::collapse_whitespace(summary->get<std::string>());

  if (text.size() > width) {
    auto cut = width;

    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xc0U) == 0x80U) {
      --cut;
    }

    text = text.substr(0, cut) + "\xe2\x80\xa6";
  }

  return text;
}

ordered_json fact_to_json(const Fact& fact) {
  ordered_json object = {{"id", fact.id}};

  for (const auto& [key, value] : fact.fields.items()) {
    object[key] = value;
  }

  for (const auto& [key, value] : fact.metadata.items()) {
    object[key] = value;
  }

  return object;
}

// --- Commands ------------------------------------------------------------------

CommandResult command_ls(const Workspace& workspace, const FactsCommandOptions& options) {
  const auto prefix = options.arguments.empty() ? std::string{} : options.arguments.front();
  std::vector<const Fact*> matched;

  for (auto it = workspace.facts().lower_bound(prefix); it != workspace.facts().end() && it->first.starts_with(prefix); ++it) {
    matched.push_back(&it->second);
  }

  if (options.json) {
    ordered_json array = ordered_json::array();

    for (const auto* fact : matched) {
      array.push_back(fact_to_json(*fact));
    }

    return {kExitOk, array.dump(2) + "\n", ""};
  }

  std::size_t width = 0;

  for (const auto* fact : matched) {
    width = std::max(width, fact->id.size());
  }

  std::ostringstream out;

  for (const auto* fact : matched) {
    const auto summary = summary_start(*fact, 60);
    out << fact->id;

    if (!summary.empty()) {
      out << std::string(width - fact->id.size() + 2, ' ') << summary;
    }

    out << "\n";
  }

  return {kExitOk, out.str(), matched.empty() ? "No facts start with " + json_quote(prefix) + ".\n" : ""};
}

CommandResult command_show(Workspace& workspace, const FactsCommandOptions& options) {
  const auto& id = options.arguments.front();
  const auto* fact = workspace.fact(id);

  if (fact == nullptr) {
    std::string message = "No fact " + json_quote(id) + ".";
    std::vector<std::string> near;

    for (auto it = workspace.facts().lower_bound(id); it != workspace.facts().end() && it->first.starts_with(id) && near.size() < 5; ++it) {
      near.push_back(it->first);
    }

    if (!near.empty()) {
      message += " Facts starting with it:";

      for (const auto& item : near) {
        message += "\n  " + item;
      }
    } else if (!workspace.config().find_source(source_of(id))) {
      message += " Its source " + json_quote(source_of(id)) + " is not declared in facts.toml.";
    }

    return {kExitFindings, "", message + "\n"};
  }

  workspace.read_docs();
  std::vector<const Binding*> bound;

  for (const auto& binding : workspace.bindings()) {
    if (binding.id == id) {
      bound.push_back(&binding);
    }
  }

  if (options.json) {
    ordered_json object = fact_to_json(*fact);
    ordered_json places = ordered_json::array();

    for (const auto* binding : bound) {
      places.push_back({
        {"path", binding->page->display},
        {"line", binding->line},
        {"binding", binding_kind_name(binding->kind)},
      });
    }

    return {kExitOk, ordered_json{{"fact", object}, {"bindings", places}}.dump(2) + "\n", ""};
  }

  std::ostringstream out;
  out << fact->id << "\n";
  std::size_t width = fact->source_location() ? std::string_view{"_source"}.size() : 0;

  for (const auto& [key, value] : fact->fields.items()) {
    (void)value;
    width = std::max(width, key.size());
  }

  for (const auto& [key, value] : fact->fields.items()) {
    out << "  " << key << std::string(width - key.size() + 2, ' ') << value.dump() << "\n";
  }

  if (const auto location = fact->source_location()) {
    out << "  _source" << std::string(width - 7 + 2, ' ') << *location << "\n";
  }

  if (bound.empty()) {
    out << "Bound nowhere in the docs.\n";
  } else {
    out << "Bound in:\n";

    for (const auto* binding : bound) {
      out << "  " << binding->page->display << ":" << binding->line << " ("
          << binding_kind_name(binding->kind) << ")\n";
    }
  }

  return {kExitOk, out.str(), ""};
}

// The facts directly below a prefix, and the separator that joins them.
struct Children {
  std::string separator;
  std::vector<std::pair<std::string, const Fact*>> facts;
};

Children children_of(const FactMap& facts, const std::string& prefix) {
  Children best;

  const std::vector<std::string> separators = prefix.ends_with(":") ? std::vector<std::string>{""} : std::vector<std::string>{" ", ".", "/"};

  for (const auto& separator : separators) {
    Children children;
    children.separator = separator;
    const auto start = prefix + separator;

    for (auto it = facts.lower_bound(start); it != facts.end() && it->first.starts_with(start); ++it) {
      const auto rest = it->first.substr(start.size());

      if (rest.empty()) {
        continue;
      }

      const bool direct = separator.empty() ? rest.find_first_of(" ./") == std::string::npos : rest.find(separator) == std::string::npos;

      if (direct) {
        children.facts.emplace_back(rest, &it->second);
      }
    }

    if (children.facts.size() > best.facts.size()) {
      best = std::move(children);
    }
  }

  return best;
}

std::vector<std::string> split_columns(const std::string& value) {
  std::vector<std::string> columns;
  std::istringstream input{value};
  std::string item;

  while (std::getline(input, item, ',')) {
    item = markdown::js_trim(item);

    if (!item.empty() && item != "name" && std::ranges::find(columns, item) == columns.end()) {
      columns.push_back(item);
    }
  }

  return columns;
}

CommandResult command_scaffold(const Workspace& workspace, const FactsCommandOptions& options) {
  auto prefix = options.arguments.front();
  const auto children = children_of(workspace.facts(), prefix);

  if (children.facts.empty()) {
    return {kExitFindings, "", "No facts directly below " + json_quote(prefix) + ". Try pmdocs facts ls " + json_quote(prefix) + ".\n"};
  }

  const auto& spec = docs::builtin_directive_spec();
  const docs::DocsKind* kind = nullptr;

  if (options.kind) {
    kind = spec.find_kind(*options.kind);

    if (kind == nullptr) {
      return {kExitUsage, "", "pmdocs facts: unknown kind " + json_quote(*options.kind) + ".\n"};
    }
  } else {
    std::map<std::string, std::size_t> counts;

    for (const auto& [rest, fact] : children.facts) {
      (void)rest;

      if (const auto* value = fact->field("kind"); value != nullptr && value->is_string()) {
        ++counts[value->get<std::string>()];
      }
    }

    std::string common;
    std::size_t most = 0;

    for (const auto& [name, count] : counts) {
      if (count > most) {
        common = name;
        most = count;
      }
    }

    // The kind whose rows are of that kind (option: options), else one that nests them.
    for (const auto& candidate : spec.kinds) {
      if (!common.empty() && candidate.entry == common) {
        kind = &candidate;
        break;
      }
    }

    if (kind == nullptr && !common.empty()) {
      kind = spec.find_kind_for_entry(common);
    }

    if (kind == nullptr) {
      kind = spec.find_kind(spec.default_kind);
    }
  }

  std::vector<std::string> columns;

  if (options.columns) {
    columns = split_columns(*options.columns);
  } else {
    const auto filled = [&](const std::string& key) {
      return std::ranges::any_of(children.facts, [&](const auto& child) { return child.second->field(key) != nullptr; });
    };

    for (const auto& key : kind->columns.value_or(std::vector<std::string>{})) {
      if (key != "name" && key != "summary" && filled(key)) {
        columns.push_back(key);
      }
    }

    std::set<std::string> others;

    for (const auto& [rest, fact] : children.facts) {
      (void)rest;

      for (const auto& [key, value] : fact->fields.items()) {
        (void)value;

        if (key != "kind" && key != "summary" && std::ranges::find(columns, key) == columns.end()) {
          others.insert(key);
        }
      }
    }

    columns.insert(columns.end(), others.begin(), others.end());

    // Prose last, as the kinds order their columns.
    if (filled("summary")) {
      columns.push_back("summary");
    }
  }

  const auto header_label = [&](const std::string& key) {
    const auto field = docs::kind_field(*kind, key);
    // A label must map back to the key (through an alias or its slug).
    const auto label_slug = slug(field.label);
    const auto normalized = lower(field.label);
    const bool maps = std::ranges::find(field.aliases, normalized) != field.aliases.end() || label_slug == slug(key);
    return maps ? field.label : key;
  };

  const auto source_end = prefix.find(':');
  const auto caption = markdown::js_trim(prefix.substr(source_end + 1));
  std::ostringstream out;
  out << "::docs-table" << (caption.empty() ? "" : "[" + caption + "]") << "{kind=\"" << kind->name << "\" from=\"" << prefix << "\"";

  if (!children.separator.empty() && children.separator != " " && kind->tree.value_or("") != children.separator) {
    out << " tree=\"" << children.separator << "\"";
  }

  out << "}\n";
  out << "| " << docs::kind_field(*kind, "name").label;

  for (const auto& key : columns) {
    out << " | " << header_label(key);
  }

  out << " |\n|";

  for (std::size_t index = 0; index <= columns.size(); ++index) {
    out << " --- |";
  }

  out << "\n";

  for (const auto& [rest, fact] : children.facts) {
    out << "| " << escape_pipes(code_span(rest)) << " |";

    for (const auto& key : columns) {
      const auto field = fact_field_for(*fact, key);
      const auto cell = field ? format_cell(*field->second, docs::kind_field(*kind, key)) : std::nullopt;
      out << (cell ? " " + *cell + " |" : std::string{" |"});
    }

    out << "\n";
  }

  return {kExitOk, out.str(), ""};
}

std::string subject(const Binding& binding) {
  return binding.inline_fact != nullptr ? std::string{":fact"} : "Row " + json_quote(binding_label(binding));
}

// The label `fill` writes for a :fact: plain text, or a code span when the
// label was one; `[`, `]` and `\` escaped (and `|` in a table cell).
std::optional<std::string> inline_label_text(const ordered_json& value, bool code, bool in_cell) {
  if (value.is_null()) {
    return std::nullopt;
  }

  const auto text = value_text(value);

  if (text.empty()) {
    return std::nullopt;
  }

  std::string out;

  if (code) {
    out = code_span(text);
  } else {
    for (const char ch : text) {
      if (ch == '\\' || ch == '[' || ch == ']') {
        out += '\\';
      }

      out += ch;
    }
  }

  return in_cell ? escape_pipes(out) : out;
}

struct Change {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string replacement;
  std::size_t line = 0;
  std::string description;
};

CommandResult command_check_or_fill(Workspace& workspace, const FactsCommandOptions& options) {
  workspace.check_selection();
  workspace.read_docs();
  const bool fill = options.command == "fill";
  std::vector<Finding> findings;
  std::map<const Page*, std::vector<Change>> changes;
  std::vector<std::string> by_hand;
  std::set<const Page*> pages_seen;

  for (const auto& page : workspace.pages()) {
    if (!workspace.selected(page)) {
      continue;
    }

    pages_seen.insert(&page);

    // The renderer's binding diagnostics.
    for (const auto& report : page.extraction.diagnostics) {
      if (report.code == "invalid-binding" || report.code == "duplicate-key") {
        findings.push_back({page.display, report.place ? report.place->line : 0, report.place ? report.place->column : 1, report.code, true, report.message});
      }
    }
  }

  for (const auto& binding : workspace.bindings()) {
    if (!pages_seen.contains(binding.page)) {
      continue;
    }

    const auto source = source_of(binding.id);

    if (workspace.config().find_source(source) == nullptr) {
      findings.push_back({binding.page->display, binding.line, binding.column, "unknown-source", true,
        subject(binding) + " binds " + json_quote(binding.id) + " (" + how_formed(binding) + "), but no source named " + json_quote(source) + " is declared in " + display_path(workspace.config().file) + ".", binding.id});
      continue;
    }

    const auto* fact = workspace.fact(binding.id);

    if (fact == nullptr) {
      findings.push_back({binding.page->display, binding.line, binding.column, "unknown-fact", true,
        subject(binding) + " binds " + json_quote(binding.id) + " (" + how_formed(binding) + "), which source " + json_quote(source) + " does not have. Fix the name or the id"
          + (binding.inline_fact != nullptr ? "." : "; a row the author adds on purpose is marked with fact \"-\"."), binding.id});
      continue;
    }

    if (binding.inline_fact != nullptr) {
      const auto& inline_fact = *binding.inline_fact;
      const auto fact_field = fact_field_for(*fact, inline_fact.field);
      const auto& display = binding.page->display;

      if (!fact_field) {
        if (!fill) {
          std::string fields;

          for (const auto& [key, value] : fact->fields.items()) {
            (void)value;
            fields += (fields.empty() ? "" : ", ") + key;
          }

          findings.push_back({display, binding.line, binding.column, "unchecked-fact", false,
            ":fact " + json_quote(binding.id) + " binds field " + json_quote(inline_fact.field) + ", which the fact does not have, so nothing is compared. Its fields: "
              + (fields.empty() ? "none" : fields) + " (pick one with field=\"…\").", binding.id, inline_fact.field});
        }

        continue;
      }

      const auto& value = *fact_field->second;
      const bool matches = inline_fact.blank || value_matches(value, inline_fact.value, workspace.default_kind());

      if (!fill) {
        if (inline_fact.blank && !value.is_null()) {
          findings.push_back({display, binding.line, binding.column, "fillable", false,
            ":fact " + json_quote(binding.id) + " is blank; the source has " + display_value(value) + " (pmdocs facts fill writes it).", binding.id, inline_fact.field});
        } else if (!matches) {
          const auto location = fact->source_location();
          findings.push_back({display, binding.line, binding.column, "drift", true,
            ":fact " + json_quote(binding.id) + " " + inline_fact.field + ": the docs say " + json_quote(inline_fact.value) + ", the source says " + display_value(value)
              + (location ? " (" + *location + ")" : "") + ". If the docs are right, fix the source registry.", binding.id, inline_fact.field});
        }

        continue;
      }

      if (!(inline_fact.blank || (!matches && options.fix))) {
        continue;
      }

      const auto text = inline_label_text(value, inline_fact.label_is_code && !inline_fact.blank, inline_fact.in_table_cell);

      if (!text) {
        continue;
      }

      Change change;
      change.begin = inline_fact.label_begin;
      change.end = inline_fact.label_end;
      change.replacement = *text;
      change.line = binding.line;
      change.description = (inline_fact.blank ? "fill :fact " : "fix :fact ") + binding.id + " " + inline_fact.field
        + (inline_fact.blank ? " = " + *text : ": " + json_quote(inline_fact.value) + " -> " + *text);
      changes[binding.page].push_back(std::move(change));
      continue;
    }

    const auto& kind = binding_kind(binding);
    const auto label = binding_label(binding);

    const auto consider = [&](const std::string& key, const docs::DocsField& field, bool prose) {
      const auto fact_field = fact_field_for(*fact, key);

      if (!fact_field) {
        return;  // The source does not know: the cell is the author's.
      }

      const auto& value = *fact_field->second;
      const bool blank = field.text.empty();
      const auto line = field_line(binding, field);
      const auto column = field_column(binding, field);
      const auto kind_field = docs::kind_field(kind, key);
      const bool kept = is_kept(binding, key);
      const bool matches = blank || kept || value_matches(value, field.text, kind);

      if (!fill) {
        if (prose) {
          return;
        }

        if (blank) {
          if (!value.is_null()) {
            findings.push_back({binding.page->display, line, column, "fillable", false,
              label + " " + key + " is blank; the source has " + display_value(value) + " (pmdocs facts fill writes it).", binding.id, key});
          }

          return;
        }

        if (!matches) {
          const auto location = fact->source_location();
          findings.push_back({binding.page->display, line, column, "drift", true,
            label + " " + key + ": the docs say " + json_quote(field.text) + ", the source says " + display_value(value)
              + (location ? " (" + *location + ")" : "") + ". If the docs are right, fix the source registry; keep=\""
              + (binding.row != nullptr ? binding.row->key : label) + ":" + key + "\" on the table is the fallback.",
            binding.id, key});
        }

        return;
      }

      // fill: blanks always (prose seeded once), drifted cells with --fix.
      const bool write = blank ? true : (!prose && !kept && !matches && options.fix);

      if (!write) {
        return;
      }

      if (field.origin == docs::DocsField::Origin::Cell) {
        // A cell holding a :fact is written through the :fact (only its label changes).
        if (field.raw.find(":fact[") != std::string::npos || (blank && !markdown::js_trim(field.raw).empty())) {
          return;
        }

        if (!field.location) {
          by_hand.push_back(binding.page->display + ":" + std::to_string(line) + ": fill by hand: " + label + " " + key + " (the row has no cell for it)");
          return;
        }

        auto formatted = prose ? format_cell(value, docs::KindField{{}, false, "", true, "markdown"}) : format_cell(value, kind_field);

        if (!formatted) {
          return;
        }

        Change change;
        change.line = line;

        if (blank) {
          change.begin = field.location->segment_begin;
          change.end = field.location->segment_end;
          change.replacement = " " + *formatted + " ";
          change.description = "fill " + label + " " + key + " = " + *formatted;
        } else {
          change.begin = field.location->content_begin;
          change.end = field.location->content_end;
          change.replacement = *formatted;
          change.description = "fix " + label + " " + key + ": " + field.raw + " -> " + *formatted;
        }

        changes[binding.page].push_back(std::move(change));
        return;
      }

      // An :::entry attribute: only `key=""` on a single-line marker.
      const auto* entry = field.entry;
      const auto attribute_value = format_attribute(value);

      if (!attribute_value) {
        return;
      }

      if (entry != nullptr && blank && entry->marker_start_line == entry->marker_end_line && entry->marker_start_line > 0) {
        const auto& content = binding.page->content;
        auto line_start = std::size_t{0};

        for (std::size_t current = 1; current < entry->marker_start_line && line_start != std::string::npos; ++current) {
          line_start = content.find('\n', line_start);
          line_start = line_start == std::string::npos ? line_start : line_start + 1;
        }

        if (line_start != std::string::npos) {
          const auto line_end = content.find('\n', line_start);
          const auto marker = std::string_view{content}.substr(line_start, (line_end == std::string::npos ? content.size() : line_end) - line_start);
          std::optional<std::pair<std::size_t, std::size_t>> slot;

          for (const std::string& form : {key + "=\"\"", key + "=''"}) {
            const auto at = marker.find(form);

            if (at != std::string_view::npos && (at == 0 || marker[at - 1] == ' ' || marker[at - 1] == '{') && marker.find(form, at + 1) == std::string_view::npos) {
              slot = std::make_pair(line_start + at + key.size() + 2, line_start + at + key.size() + 2);
            }
          }

          if (slot && attribute_value->find('"') == std::string::npos) {
            Change change;
            // Insert between the quotes.
            change.begin = slot->first;
            change.end = slot->first;
            change.replacement = *attribute_value;
            change.line = entry->marker_start_line;
            change.description = "fill " + label + " " + key + " = " + *attribute_value;
            changes[binding.page].push_back(std::move(change));
            return;
          }
        }
      }

      by_hand.push_back(binding.page->display + ":" + std::to_string(line) + ": fill by hand: " + label + " " + key + " = " + *attribute_value
        + (blank ? " (only key=\"\" on a one-line :::entry marker is filled)" : " (an :::entry attribute is never rewritten)"));
    };

    for (const auto& [key, field] : binding_fields(binding)) {
      consider(key, field, docs::kind_field(kind, key).prose);
    }

    const auto& summary = binding.row != nullptr ? binding.row->summary : binding.standalone->summary;

    if (fill && summary && summary->origin == docs::DocsField::Origin::Cell && markdown::js_trim(summary->raw).empty()) {
      consider("summary", *summary, true);
    }
  }

  // complete tables.
  if (!fill) {
    for (const auto& page : workspace.pages()) {
      if (!pages_seen.contains(&page)) {
        continue;
      }

      for (const auto& table : page.extraction.tables) {
        if (!table.complete || !table.from) {
          continue;
        }

        std::set<std::string> listed;

        for (const auto& row : table.entries) {
          if (row.unbound) {
            continue;
          }

          if (row.fact) {
            listed.insert(*row.fact);
          } else if (!row.fact_raw) {
            listed.insert(docs::join_fact_id(*table.from, row.key, table.tree));
          }
        }

        std::vector<std::string> missing;
        std::size_t counted = 0;

        for (const auto& [remainder, fact] : complete_universe(table, workspace.facts(), docs::builtin_directive_spec())) {
          if (omitted(table, remainder)) {
            continue;
          }

          ++counted;

          if (!listed.contains(fact->id)) {
            missing.push_back(remainder);
          }
        }

        if (!missing.empty()) {
          std::string keys;

          for (std::size_t index = 0; index < missing.size(); ++index) {
            keys += (index > 0 ? ", " : "") + missing[index];
          }

          findings.push_back({page.display, table.place ? table.place->line : 0, table.place ? table.place->column : 1, "incomplete", true,
            "This complete table (from=" + json_quote(*table.from) + ") does not list " + std::to_string(missing.size()) + " of "
              + std::to_string(counted) + " source rows: " + keys + ". Add rows for them, or list deliberate gaps in omit=\"…\"."});
        }
      }
    }
  }

  if (!fill) {
    const auto errors = static_cast<std::size_t>(std::ranges::count_if(findings, [](const Finding& finding) { return finding.error; }));

    if (options.json) {
      ordered_json items = ordered_json::array();
      auto sorted = findings;
      std::ranges::stable_sort(sorted, [](const Finding& left, const Finding& right) {
        if (left.error != right.error) {
          return left.error;
        }

        return std::tie(left.path, left.line, left.column) < std::tie(right.path, right.line, right.column);
      });

      for (const auto& finding : sorted) {
        ordered_json item = {
          {"path", finding.path}, {"line", finding.line}, {"column", finding.column}, {"code", finding.code},
          {"severity", finding.error ? "error" : "note"}, {"message", finding.message},
        };

        if (finding.fact) {
          item["fact"] = *finding.fact;
        }

        if (finding.field) {
          item["field"] = *finding.field;
        }

        items.push_back(item);
      }

      const ordered_json report = {
        {"ok", errors == 0},
        {"errors", errors},
        {"notes", findings.size() - errors},
        {"pages", pages_seen.size()},
        {"facts", workspace.facts().size()},
        {"findings", items},
      };

      return {errors > 0 ? kExitFindings : kExitOk, report.dump(2) + "\n", ""};
    }

    return {errors > 0 ? kExitFindings : kExitOk, format_findings_text(findings, workspace, pages_seen.size()), ""};
  }

  std::ostringstream out;
  std::size_t count = 0;

  for (auto& [page, page_changes] : changes) {
    std::ranges::sort(page_changes, [](const Change& left, const Change& right) { return left.begin > right.begin; });
    // Overlapping edits (one cell bound twice) keep the first.
    std::vector<Change> applied;

    for (auto& change : page_changes) {
      if (!applied.empty() && change.end > applied.back().begin) {
        continue;
      }

      applied.push_back(change);
    }

    auto content = page->content;

    for (const auto& change : applied) {
      content.replace(change.begin, change.end - change.begin, change.replacement);
    }

    std::ranges::reverse(applied);

    for (const auto& change : applied) {
      out << page->display << ":" << change.line << ": " << (options.dry_run ? "would " : "") << change.description << "\n";
      ++count;
    }

    if (!options.dry_run) {
      const auto temp = page->file.string() + ".pmdocs-facts.tmp";
      {
        std::ofstream output{temp, std::ios::binary | std::ios::trunc};
        output << content;

        if (!output) {
          return {kExitUsage, out.str(), "pmdocs facts: could not write " + page->display + "\n"};
        }
      }

      std::error_code error;
      const auto permissions = fs::status(page->file, error).permissions();
      fs::permissions(temp, permissions, error);
      fs::rename(temp, page->file, error);

      if (error) {
        fs::remove(temp, error);
        return {kExitUsage, out.str(), "pmdocs facts: could not replace " + page->display + "\n"};
      }
    }
  }

  for (const auto& line : by_hand) {
    out << line << "\n";
  }

  out << "pmdocs facts fill: " << count << (count == 1 ? " change" : " changes") << (options.dry_run ? " (dry run, nothing written)" : "") << ".\n";
  return {kExitOk, out.str(), ""};
}

CommandResult command_unused(Workspace& workspace, const FactsCommandOptions& options) {
  workspace.read_docs();
  const auto prefix = options.arguments.empty() ? std::string{} : options.arguments.front();
  std::set<std::string> bound;

  for (const auto& binding : workspace.bindings()) {
    bound.insert(binding.id);
  }

  std::vector<std::string> unused;

  for (auto it = workspace.facts().lower_bound(prefix); it != workspace.facts().end() && it->first.starts_with(prefix); ++it) {
    if (bound.contains(it->first)) {
      continue;
    }

    bool exempt = false;

    for (const auto& page : workspace.pages()) {
      for (const auto& table : page.extraction.tables) {
        if (!table.from || table.omit.empty()) {
          continue;
        }

        const std::string joiner = table.from->ends_with(":") ? "" : table.tree.value_or(" ");
        const auto start = *table.from + joiner;

        if (it->first.starts_with(start) && omitted(table, it->first.substr(start.size()))) {
          exempt = true;
        }
      }
    }

    if (!exempt) {
      unused.push_back(it->first);
    }
  }

  const int code = options.exit_code && !unused.empty() ? kExitFindings : kExitOk;

  if (options.json) {
    return {code, ordered_json(unused).dump(2) + "\n", ""};
  }

  std::ostringstream out;

  for (const auto& id : unused) {
    const auto summary = summary_start(workspace.facts().at(id), 60);
    out << id << (summary.empty() ? "" : "  " + summary) << "\n";
  }

  out << unused.size() << (unused.size() == 1 ? " fact is" : " facts are") << " bound nowhere in the docs" << (prefix.empty() ? "" : " (below " + json_quote(prefix) + ")") << ".\n";
  return {code, out.str(), ""};
}

CommandResult command_export(const Workspace& workspace, const FactsCommandOptions& options) {
  if (options.json) {
    ordered_json array = ordered_json::array();

    for (const auto& [id, fact] : workspace.facts()) {
      (void)id;
      array.push_back(fact_to_json(fact));
    }

    return {kExitOk, array.dump(2) + "\n", ""};
  }

  std::string out;

  for (const auto& [id, fact] : workspace.facts()) {
    (void)id;
    out += fact_to_json(fact).dump() + "\n";
  }

  return {kExitOk, out, ""};
}

} // namespace

std::optional<std::string> Fact::source_location() const {
  if (metadata.contains("_source") && metadata["_source"].is_string()) {
    return metadata["_source"].get<std::string>();
  }

  return std::nullopt;
}

const ordered_json* Fact::field(std::string_view key) const {
  const auto found = fields.find(std::string{key});
  return found == fields.end() ? nullptr : &*found;
}

const SourceConfig* FactsConfig::find_source(std::string_view name) const {
  const auto found = std::ranges::find_if(sources, [&](const SourceConfig& source) { return source.name == name; });
  return found == sources.end() ? nullptr : &*found;
}

FactsConfig parse_facts_config(std::string_view text, const fs::path& file, const FactsPaths& paths) {
  toml::table table;

  try {
    table = toml::parse(text, file.string());
  } catch (const toml::parse_error& error) {
    std::ostringstream message;
    message << "line " << error.source().begin.line << ": " << error.description();
    config_error(file, message.str());
  }

  FactsConfig config;
  config.file = absolute_path(file);
  config.docs = absolute_path(paths.docs);
  const auto base = config.file.parent_path();

  for (const auto& [key, node] : table) {
    const std::string name{key.str()};

    if (name != "root" && name != "spec" && name != "source") {
      config_error(file, "unknown key \"" + name + "\" (allowed: root, spec, [[source]]).");
    }

    (void)node;
  }

  if (const auto* root = table.get("root")) {
    const auto value = root->value<std::string>();

    if (!value || value->empty()) {
      config_error(file, "root must be a non-empty string (a directory relative to facts.toml).");
    }

    config.root = without_trailing_separator((base / *value).lexically_normal());
  } else {
    config.root = config.docs.parent_path();
  }

  if (paths.root) {
    config.root = absolute_path(*paths.root);
  }

  if (const auto* spec = table.get("spec")) {
    const auto value = spec->value<std::string>();

    if (!value || value->empty()) {
      config_error(file, "spec must be a non-empty string (a directive-spec.json relative to facts.toml).");
    }

    config.spec = without_trailing_separator((base / *value).lexically_normal());
  }

  const auto* sources = table.get("source");

  if (sources == nullptr) {
    config_error(file, "declares no [[source]].");
  }

  const auto* array = sources->as_array();

  if (array == nullptr || !array->is_array_of_tables()) {
    config_error(file, "source must be an array of tables ([[source]]).");
  }

  if (array->empty()) {
    config_error(file, "declares no [[source]].");
  }

  std::size_t index = 0;

  for (const auto& element : *array) {
    ++index;
    const auto& source_table = *element.as_table();
    const std::string where = "[[source]] #" + std::to_string(index);
    SourceConfig source;

    for (const auto& [key, node] : source_table) {
      const std::string name{key.str()};

      if (name != "name" && name != "run" && name != "scan" && name != "timeout" && name != "literal") {
        config_error(file, where + ": unknown key \"" + name + "\" (allowed: name, run, scan, literal, timeout).");
      }

      (void)node;
    }

    const auto name = source_table["name"].value<std::string>();

    if (!name) {
      config_error(file, where + ": name is required (a string).");
    }

    if (!is_source_name(*name)) {
      config_error(file, where + ": name " + json_quote(*name) + " must match [A-Za-z0-9][A-Za-z0-9_.-]* (ids are \"" + *name + ":…\").");
    }

    source.name = *name;
    const std::string named = "source " + json_quote(source.name);

    if (config.find_source(source.name) != nullptr) {
      config_error(file, named + " is declared twice.");
    }

    const auto* run = source_table.get("run");
    const auto* scan = source_table.get("scan");

    if ((run != nullptr) == (scan != nullptr)) {
      config_error(file, named + " needs exactly one of run (an extractor command) and scan (@fact marker globs).");
    }

    if (run != nullptr) {
      source.run = string_array(*run, file, named + ": run");
    }

    if (scan != nullptr) {
      source.scan = string_array(*scan, file, named + ": scan");

      for (const auto& pattern : source.scan) {
        if (!is_relative_pattern(pattern)) {
          config_error(file, named + ": scan pattern " + json_quote(pattern) + " must be relative to root, without \"..\".");
        }
      }
    }

    if (const auto* literal = source_table.get("literal")) {
      const auto value = literal->value<std::string>();
      static const std::regex field_name{R"(^[A-Za-z_][A-Za-z0-9_.-]*$)"};

      if (run != nullptr) {
        config_error(file, named + ": literal applies to scan sources only (an extractor prints its own fields).");
      }

      if (!value || !std::regex_match(*value, field_name) || *value == "id" || value->starts_with("_")) {
        config_error(file, named + ": literal must be a field name ([A-Za-z_][A-Za-z0-9_.-]*, not id, not starting with _), such as \"default\".");
      }

      source.literal = *value;
    }

    if (const auto* timeout = source_table.get("timeout")) {
      const auto value = timeout->value<std::int64_t>();

      if (!value || !timeout->is_integer() || *value <= 0 || *value > 86400) {
        config_error(file, named + ": timeout must be a whole number of seconds (1 to 86400).");
      }

      source.timeout_seconds = static_cast<int>(*value);
    }

    config.sources.push_back(std::move(source));
  }

  return config;
}

FactsConfig load_facts_config(const FactsPaths& paths) {
  const auto file = paths.config ? *paths.config : paths.docs / "facts.toml";
  std::error_code error;

  if (!fs::is_regular_file(file, error)) {
    if (paths.config) {
      throw FactsError{kExitUsage, "No such config file: " + display_path(file)};
    }

    throw FactsError{kExitUsage, "No " + display_path(file) + ". Declare the fact sources there (see pmdocs facts --help), or pass --docs/--config."};
  }

  if (!fs::is_directory(paths.docs, error)) {
    throw FactsError{kExitUsage, "Docs root is not a directory: " + display_path(paths.docs)};
  }

  std::string text;

  try {
    text = read_text_file(file);
  } catch (const std::exception& read_error) {
    throw FactsError{kExitUsage, read_error.what()};
  }

  return parse_facts_config(text, file, paths);
}

std::vector<Fact> parse_extractor_output(const std::string& source, std::string_view output) {
  std::vector<Fact> facts;
  std::map<std::string, std::size_t> seen;
  std::size_t start = 0;
  std::size_t number = 0;
  const auto prefix = source + ":";

  while (start < output.size()) {
    auto end = output.find('\n', start);

    if (end == std::string_view::npos) {
      end = output.size();
    }

    auto line = output.substr(start, end - start);
    start = end + 1;
    ++number;

    if (std::ranges::all_of(line, [](char ch) { return ch == ' ' || ch == '\t' || ch == '\r'; })) {
      continue;
    }

    const auto where = "line " + std::to_string(number) + ": ";
    ordered_json object;

    try {
      object = ordered_json::parse(line);
    } catch (const std::exception&) {
      extraction_error(source, where + "not valid JSON (one JSON object per line).");
    }

    if (!object.is_object()) {
      extraction_error(source, where + "not a JSON object.");
    }

    if (!object.contains("id") || !object["id"].is_string()) {
      extraction_error(source, where + "no string \"id\".");
    }

    Fact fact;
    fact.id = object["id"].get<std::string>();

    if (!fact.id.starts_with(prefix) || !docs::is_full_fact_id(fact.id)) {
      extraction_error(source, where + "id " + json_quote(fact.id) + " must be a full fact id starting with " + json_quote(prefix) + ".");
    }

    if (const auto first = seen.find(fact.id); first != seen.end()) {
      extraction_error(source, where + "duplicate id " + json_quote(fact.id) + " (first on line " + std::to_string(first->second) + ").");
    }

    seen[fact.id] = number;

    for (const auto& [key, value] : object.items()) {
      if (key == "id") {
        continue;
      }

      if (key.starts_with("_")) {
        if (key == "_source" && !value.is_string()) {
          extraction_error(source, where + "_source must be a string (such as \"path:line\").");
        }

        fact.metadata[key] = value;
        continue;
      }

      if (!is_scalar(value)) {
        extraction_error(source, where + "field " + json_quote(key) + " is " + json_type_name(value) + "; fact fields are JSON scalars (string, number, boolean, null).");
      }

      fact.fields[key] = value;
    }

    facts.push_back(std::move(fact));
  }

  if (facts.empty()) {
    extraction_error(source, "printed no facts (an extractor prints one JSON object per line).");
  }

  return facts;
}

std::vector<Fact> scan_fact_markers(const std::string& source, const std::string& display, std::string_view text, const std::string& literal_field) {
  std::vector<Fact> facts;
  std::size_t start = 0;
  std::size_t number = 0;
  const auto prefix = source + ":";
  static const std::regex literal{R"((^|[^=!<>])[=:][ \t]*([+-]?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?|"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'|true|false)[ \t]*[;,]?[ \t]*$)"};

  while (start <= text.size()) {
    auto end = text.find('\n', start);

    if (end == std::string_view::npos) {
      end = text.size();
    }

    auto line = text.substr(start, end - start);

    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }

    ++number;
    const auto location = display + ":" + std::to_string(number);
    std::size_t marker = line.find("@fact");

    while (marker != std::string_view::npos && !(marker + 5 < line.size() && (line[marker + 5] == ' ' || line[marker + 5] == '\t'))) {
      marker = line.find("@fact", marker + 5);
    }

    if (marker != std::string_view::npos) {
      std::size_t at = marker + 5;
      const auto skip = [&]() {
        while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) {
          ++at;
        }
      };
      const auto at_closer = [&]() { return line.substr(at).starts_with("*/") || line.substr(at).starts_with("-->"); };

      skip();
      const auto id_start = at;

      while (at < line.size() && line[at] != ' ' && line[at] != '\t') {
        ++at;
      }

      Fact fact;
      fact.id = std::string{line.substr(id_start, at - id_start)};

      if (fact.id.empty()) {
        extraction_error(source, location + ": @fact needs an id.");
      }

      if (!fact.id.starts_with(prefix) || !docs::is_full_fact_id(fact.id)) {
        extraction_error(source, location + ": id " + json_quote(fact.id) + " must start with " + json_quote(prefix) + ".");
      }

      bool explicit_value = false;

      while (true) {
        skip();

        if (at >= line.size() || at_closer()) {
          break;
        }

        const auto key_start = at;

        if (!(std::isalpha(static_cast<unsigned char>(line[at])) != 0 || line[at] == '_')) {
          extraction_error(source, location + ": expected key=value after the id, found " + json_quote(line.substr(at)) + ".");
        }

        while (at < line.size() && (std::isalnum(static_cast<unsigned char>(line[at])) != 0 || line[at] == '_' || line[at] == '.' || line[at] == '-')) {
          ++at;
        }

        const auto key = std::string{line.substr(key_start, at - key_start)};

        if (at >= line.size() || line[at] != '=') {
          extraction_error(source, location + ": expected key=value after the id, found " + json_quote(line.substr(key_start)) + ".");
        }

        ++at;

        if (key == "id" || key == "_source") {
          extraction_error(source, location + ": " + key + " is set by the scanner.");
        }

        if (fact.fields.contains(key) || fact.metadata.contains(key)) {
          extraction_error(source, location + ": " + key + " is given twice.");
        }

        ordered_json value;

        if (at < line.size() && line[at] == '"') {
          ++at;
          std::string text_value;
          bool closed = false;

          while (at < line.size()) {
            if (line[at] == '\\' && at + 1 < line.size() && (line[at + 1] == '"' || line[at + 1] == '\\')) {
              text_value += line[at + 1];
              at += 2;
              continue;
            }

            if (line[at] == '"') {
              closed = true;
              ++at;
              break;
            }

            text_value += line[at++];
          }

          if (!closed) {
            extraction_error(source, location + ": the quoted value of " + key + " is not closed.");
          }

          value = text_value;
        } else {
          const auto value_start = at;

          while (at < line.size() && line[at] != ' ' && line[at] != '\t' && !at_closer()) {
            ++at;
          }

          value = typed_value(line.substr(value_start, at - value_start));
        }

        if (key == literal_field) {
          explicit_value = true;
        }

        (key.starts_with("_") ? fact.metadata : fact.fields)[key] = value;
      }

      if (!explicit_value) {
        // The plain literal the line assigns before its first comment opener.
        std::size_t opener = line.size();

        for (const std::string_view candidate : {"//", "/*", "#", "--", "<!--"}) {
          opener = std::min(opener, line.find(candidate) == std::string_view::npos ? line.size() : line.find(candidate));
        }

        const std::string code{line.substr(0, opener)};
        std::smatch match;

        if (std::regex_search(code, match, literal)) {
          const auto raw = match[2].str();

          if (raw.front() == '"' || raw.front() == '\'') {
            std::string unquoted;

            for (std::size_t index = 1; index + 1 < raw.size(); ++index) {
              if (raw[index] == '\\' && index + 2 < raw.size() && (raw[index + 1] == raw.front() || raw[index + 1] == '\\')) {
                unquoted += raw[++index];
                continue;
              }

              unquoted += raw[index];
            }

            fact.fields[literal_field] = unquoted;
          } else if (raw == "true" || raw == "false") {
            fact.fields[literal_field] = raw == "true";
          } else {
            fact.fields[literal_field] = ordered_json::parse(raw.front() == '+' ? raw.substr(1) : raw);
          }
        }
      }

      fact.metadata["_source"] = location;
      facts.push_back(std::move(fact));
    }

    if (end == text.size()) {
      break;
    }

    start = end + 1;
  }

  return facts;
}

std::vector<std::string> glob_files(const fs::path& root, std::string_view pattern) {
  std::vector<std::string> segments;
  std::size_t start = 0;

  while (true) {
    const auto slash = pattern.find('/', start);
    const auto segment = pattern.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);

    if (!segment.empty()) {
      segments.emplace_back(segment);
    }

    if (slash == std::string_view::npos) {
      break;
    }

    start = slash + 1;
  }

  std::set<std::string> out;
  glob_expand(root, "", segments, 0, out);
  return {out.begin(), out.end()};
}

FactMap extract_facts(const FactsConfig& config) {
  std::error_code error;

  if (!fs::is_directory(config.root, error)) {
    throw FactsError{kExitUsage, display_path(config.file) + ": root " + display_path(config.root) + " is not a directory."};
  }

  FactMap facts;

  for (const auto& source : config.sources) {
    auto extracted = source.run.empty() ? scan_source(source, config) : run_source(source, config);

    for (auto& [id, fact] : extracted) {
      facts.emplace(id, std::move(fact));
    }
  }

  return facts;
}

CommandResult run_facts_command(const FactsCommandOptions& options) {
  try {
    Workspace workspace{options};
    workspace.load();

    if (options.command == "ls") {
      return command_ls(workspace, options);
    }

    if (options.command == "show") {
      return command_show(workspace, options);
    }

    if (options.command == "scaffold") {
      return command_scaffold(workspace, options);
    }

    if (options.command == "fill" || options.command == "check") {
      return command_check_or_fill(workspace, options);
    }

    if (options.command == "unused") {
      return command_unused(workspace, options);
    }

    if (options.command == "export") {
      return command_export(workspace, options);
    }

    return {kExitUsage, "", "pmdocs facts: unknown command " + json_quote(options.command) + ".\n"};
  } catch (const FactsError& error) {
    return error_result(error);
  }
}

std::string facts_help_text(std::string_view command) {
  std::ostringstream out;

  if (command == "ls") {
    out << "pmdocs facts ls [<prefix>] [options]\n\nList fact ids (sorted) with the start of their summary.\n";
  } else if (command == "show") {
    out << "pmdocs facts show <id> [options]\n\nOne fact: its fields, _source, and where the docs bind it. Exit 1 for an unknown id.\n";
  } else if (command == "scaffold") {
    out << "pmdocs facts scaffold <id-or-prefix> [options]\n\nPrint (never write) a ::docs-table and pipe table for the facts directly below an id.\n"
        << "  --kind <kind>       Table kind (default: from the facts' kind field).\n"
        << "  --columns <a,b>     Columns after the name (default: the kind's columns some fact fills, then other fields).\n";
  } else if (command == "fill") {
    out << "pmdocs facts fill [<path>...] [options]\n\nWrite blank bound cells from the source. Prints one line per change.\n"
        << "  --fix               Also rewrite drifted cells (never keep=\"row:field\" ones, never prose).\n"
        << "  --dry-run           Print what would change; write nothing.\n";
  } else if (command == "check") {
    out << "pmdocs facts check [<path>...] [options]\n\nThe CI gate: fresh extraction, then drift, unknown-fact, unknown-source, incomplete,\n"
        << "invalid-binding and duplicate-key errors (exit 1), and fillable / unchecked-fact notes.\n";
  } else if (command == "unused") {
    out << "pmdocs facts unused [<prefix>] [options]\n\nFacts bound nowhere in the docs (omit= on a table exempts).\n"
        << "  --exit-code         Exit 1 when the list is not empty.\n";
  } else if (command == "export") {
    out << "pmdocs facts export [options]\n\nThe extracted facts as JSON Lines (--json: one array).\n";
  } else {
    out << "pmdocs facts\n\n"
        << "Usage:\n"
        << "  pmdocs facts ls [<prefix>]\n"
        << "  pmdocs facts show <id>\n"
        << "  pmdocs facts scaffold <id-or-prefix> [--kind <kind>] [--columns <a,b>]\n"
        << "  pmdocs facts fill [<path>...] [--fix] [--dry-run]\n"
        << "  pmdocs facts check [<path>...] [--json]\n"
        << "  pmdocs facts unused [<prefix>] [--exit-code]\n"
        << "  pmdocs facts export [--json]\n\n"
        << "Facts come from the sources in docs/facts.toml, extracted afresh by every command:\n"
        << "[[source]] run = [argv...] (a project extractor printing JSON Lines, run without a shell)\n"
        << "or scan = [globs...] (the built-in @fact marker scanner).\n";
  }

  out << "\nOptions:\n"
      << "  --docs <dir>        Docs directory. Defaults to ./docs.\n"
      << "  --config <file>     facts.toml. Defaults to <docs>/facts.toml.\n"
      << "  --root <dir>        Project root the sources run in (overrides root in facts.toml).\n";

  if (command != "fill") {
    out << "  --json              Print JSON.\n";
  }

  out << "  --help              Show this help.\n\n"
      << "Exit codes: 0 success; 1 findings (check errors, unused --exit-code, unknown id);\n"
      << "2 usage or configuration error; 3 extraction failure (nothing is reported or written).\n";
  return out.str();
}

void add_facts_commands(CLI::App& app, FactsCommandOptions& options, bool& requested) {
  auto* facts = app.add_subcommand("facts", "Check and fill source-backed reference tables.");

  const auto add_common = [&](CLI::App* command, bool json) {
    command->add_option("--docs", options.paths.docs, "Docs directory.");
    command->add_option("--config", options.paths.config, "facts.toml path.");
    command->add_option("--root", options.paths.root, "Project root for the sources.");

    if (json) {
      command->add_flag("--json", options.json, "Print JSON output.");
    }

    command->callback([&options, &requested, command]() {
      options.command = command->get_name();
      requested = true;
    });
  };

  auto* ls = facts->add_subcommand("ls", "List fact ids.");
  ls->add_option("prefix", options.arguments, "Id prefix.")->expected(0, 1);
  add_common(ls, true);

  auto* show = facts->add_subcommand("show", "Show one fact and where it is bound.");
  show->add_option("id", options.arguments, "Fact id.")->required()->expected(1);
  add_common(show, true);

  auto* scaffold = facts->add_subcommand("scaffold", "Print a docs-table for the facts below an id.");
  scaffold->add_option("prefix", options.arguments, "Fact id or prefix.")->required()->expected(1);
  scaffold->add_option("--kind", options.kind, "Table kind.");
  scaffold->add_option("--columns", options.columns, "Columns after the name, comma-separated.");
  add_common(scaffold, false);

  auto* fill = facts->add_subcommand("fill", "Write blank bound cells from the source.");
  fill->add_option("paths", options.arguments, "Docs files or directories.");
  fill->add_flag("--fix", options.fix, "Also rewrite drifted cells.");
  fill->add_flag("--dry-run", options.dry_run, "Print changes without writing.");
  add_common(fill, false);

  auto* check = facts->add_subcommand("check", "Check bound tables against a fresh extraction.");
  check->add_option("paths", options.arguments, "Docs files or directories.");
  add_common(check, true);

  auto* unused = facts->add_subcommand("unused", "List facts bound nowhere in the docs.");
  unused->add_option("prefix", options.arguments, "Id prefix.")->expected(0, 1);
  unused->add_flag("--exit-code", options.exit_code, "Exit 1 when the list is not empty.");
  add_common(unused, true);

  auto* exported = facts->add_subcommand("export", "Print the extracted facts.");
  add_common(exported, true);
}

} // namespace pmdocs::facts
