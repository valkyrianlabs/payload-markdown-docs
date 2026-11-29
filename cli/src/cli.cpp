#include "pmdocs/cli.hpp"
#include "pmdocs/docs.hpp"
#include "pmdocs/facts.hpp"

#include "pmdocs_config.hpp"

#include <CLI/CLI.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace pmdocs {
namespace {

constexpr std::string_view kPrimarySkillName = "payload-markdown-docs";
// payload-markdown's own skill (directives, styling, layout, MCP). The docs skill
// links to it, so `install skill` always installs both.
constexpr std::string_view kCompanionSkillName = "payload-markdown";
constexpr std::string_view kVersion = PMDOCS_VERSION;

enum class InstallCommandShape {
  LegacySkillInstall,
  InstallSkillSubcommand,
};

struct PlannedFile {
  std::filesystem::path source_path;
  std::filesystem::path destination_path;
  std::filesystem::path relative_path;
  std::filesystem::path display_path;
  std::string content;
};

struct InstallRoutesOptions {
  std::filesystem::path payload_app_dir;
  bool force = false;
  bool dry_run = false;
};

struct AssetRouteTemplate {
  std::filesystem::path relative_path;
  std::string_view content;
};

struct SkillInstallTarget {
  std::string package_slug;
  std::filesystem::path source_root;
  std::filesystem::path target_root;
  // "bundled" (pmdocs data directory) or "project" (the app's node_modules).
  std::string source_kind = "bundled";
};

std::string read_file(const std::filesystem::path& path) {
  std::ifstream input{path, std::ios::binary};

  if (!input) {
    throw std::runtime_error{"Could not read file: " + path.string()};
  }

  std::ostringstream out;
  out << input.rdbuf();

  return out.str();
}

void write_file(const std::filesystem::path& path, std::string_view content) {
  std::ofstream output{path, std::ios::binary | std::ios::trunc};

  if (!output) {
    throw std::runtime_error{"Could not write file: " + path.string()};
  }

  output.write(content.data(), static_cast<std::streamsize>(content.size()));

  if (!output) {
    throw std::runtime_error{"Could not finish writing file: " + path.string()};
  }
}

// Absolute, lexically normal, and without a trailing separator, so "dir/",
// "dir/." and "." compare equal to "dir" in containment checks.
std::filesystem::path absolute_normalized(const std::filesystem::path& path) {
  auto normalized = std::filesystem::absolute(path).lexically_normal();

  if (!normalized.has_filename() && normalized.has_relative_path()) {
    normalized = normalized.parent_path();
  }

  return normalized;
}

std::string replace_all(std::string input, std::string_view needle, std::string_view replacement) {
  std::size_t offset = 0;

  while ((offset = input.find(needle, offset)) != std::string::npos) {
    input.replace(offset, needle.size(), replacement);
    offset += replacement.size();
  }

  return input;
}

std::string render_template(std::string content, const InstallSkillOptions& options) {
  content = replace_all(std::move(content), "{{docsRoot}}", options.docs_root);
  content = replace_all(std::move(content), "{{packageManager}}", options.package_manager);

  return content;
}

bool is_safe_relative_path(const std::filesystem::path& path) {
  if (path.empty() || path.is_absolute()) {
    return false;
  }

  const auto generic = path.generic_string();

  if (generic.find('\\') != std::string::npos) {
    return false;
  }

  for (const auto& part : path) {
    if (part == ".." || part == ".") {
      return false;
    }
  }

  return true;
}

bool is_supported_agent(std::string_view agent) {
  return agent == "codex" || agent == "claude";
}

std::vector<AssetRouteTemplate> asset_route_templates() {
  return {
    {
      .relative_path = "payloadMarkdownDocsAssetRoute.ts",
      .content = "import config from '@payload-config'\n"
                 "import { createPayloadMarkdownDocsAssetRouteHandler } from '{{packageName}}/next'\n"
                 "\n"
                 "export const GET = createPayloadMarkdownDocsAssetRouteHandler({\n"
                 "  config,\n"
                 "})\n",
    },
    {
      .relative_path = "llms.txt/route.ts",
      .content = "export { GET } from '../payloadMarkdownDocsAssetRoute'\n"
                 "\n"
                 "export const dynamic = 'force-dynamic'\n",
    },
    {
      .relative_path = "llms-full.txt/route.ts",
      .content = "export { GET } from '../payloadMarkdownDocsAssetRoute'\n"
                 "\n"
                 "export const dynamic = 'force-dynamic'\n",
    },
    {
      .relative_path = "plugins/[docsSetSlug]/llms.txt/route.ts",
      .content = "export { GET } from '../../../payloadMarkdownDocsAssetRoute'\n"
                 "\n"
                 "export const dynamic = 'force-dynamic'\n",
    },
    {
      .relative_path = "plugins/[docsSetSlug]/llms-full.txt/route.ts",
      .content = "export { GET } from '../../../payloadMarkdownDocsAssetRoute'\n"
                 "\n"
                 "export const dynamic = 'force-dynamic'\n",
    },
    {
      .relative_path = "plugins/[docsSetSlug]/skills/[agent]/[[...assetPath]]/route.ts",
      .content = "export { GET } from '../../../../../payloadMarkdownDocsAssetRoute'\n"
                 "\n"
                 "export const dynamic = 'force-dynamic'\n",
    },
    {
      .relative_path = "[docsSetSlug]/llms.txt/route.ts",
      .content = "export { GET } from '../../payloadMarkdownDocsAssetRoute'\n"
                 "\n"
                 "export const dynamic = 'force-dynamic'\n",
    },
    {
      .relative_path = "[docsSetSlug]/llms-full.txt/route.ts",
      .content = "export { GET } from '../../payloadMarkdownDocsAssetRoute'\n"
                 "\n"
                 "export const dynamic = 'force-dynamic'\n",
    },
    {
      .relative_path = "[docsSetSlug]/skills/[agent]/[[...assetPath]]/route.ts",
      .content = "export { GET } from '../../../../payloadMarkdownDocsAssetRoute'\n"
                 "\n"
                 "export const dynamic = 'force-dynamic'\n",
    },
  };
}

std::filesystem::path default_project_skill_parent_dir_for_agent(std::string_view agent) {
  if (agent == "claude") {
    return std::filesystem::path{".claude"} / "skills";
  }

  return std::filesystem::path{".agents"} / "skills";
}

std::filesystem::path default_project_skill_dir_for_agent(std::string_view agent) {
  return default_project_skill_parent_dir_for_agent(agent) / std::string{kPrimarySkillName};
}

std::filesystem::path bundled_skills_root() {
  return data_dir() / "skills";
}

std::filesystem::path bundled_skill_dir_for_package_and_agent(
  std::string_view package_slug,
  std::string_view agent
) {
  return bundled_skills_root() / std::string{package_slug} / std::string{agent};
}

std::filesystem::path bundled_skill_dir_for_agent(std::string_view agent) {
  return bundled_skill_dir_for_package_and_agent(kPrimarySkillName, agent);
}

// The payload-markdown skill shipped inside the project's installed payload-markdown
// package (either npm name), found by walking up from the working directory like
// Node resolution does. It matches the payload-markdown version the app runs, so it
// is preferred over pmdocs' bundled copy.
std::optional<std::filesystem::path> project_companion_skill_dir(std::string_view agent) {
  static const std::vector<std::filesystem::path> package_dirs = {
    std::filesystem::path{"node_modules"} / "payload-markdown",
    std::filesystem::path{"node_modules"} / "@valkyrianlabs" / "payload-markdown",
  };

  std::error_code error;
  auto directory = std::filesystem::current_path(error);

  if (error) {
    return std::nullopt;
  }

  while (true) {
    for (const auto& package_dir : package_dirs) {
      const auto skill_dir = directory / package_dir / "skills" / std::string{kCompanionSkillName} / std::string{agent};

      if (std::filesystem::is_regular_file(skill_dir / "SKILL.md", error)) {
        return skill_dir;
      }

      error.clear();
    }

    if (!directory.has_parent_path() || directory.parent_path() == directory) {
      return std::nullopt;
    }

    directory = directory.parent_path();
  }
}

std::vector<std::string> bundled_skill_package_slugs_for_agent(std::string_view agent) {
  std::vector<std::string> package_slugs;
  const auto root = bundled_skills_root();
  std::error_code error;

  if (std::filesystem::is_directory(root, error)) {
    std::filesystem::directory_iterator iterator{root, error};
    const std::filesystem::directory_iterator end;

    for (; iterator != end; iterator.increment(error)) {
      if (error) {
        break;
      }

      const auto& entry = *iterator;
      const auto status = entry.symlink_status(error);

      if (error) {
        error.clear();
        continue;
      }

      if (std::filesystem::is_symlink(status) || !std::filesystem::is_directory(status)) {
        continue;
      }

      const auto package_slug = entry.path().filename().generic_string();
      const auto agent_root = entry.path() / std::string{agent};

      if (
        package_slug.empty()
        || !is_safe_relative_path(std::filesystem::path{package_slug})
        || !std::filesystem::is_directory(agent_root, error)
      ) {
        error.clear();
        continue;
      }

      package_slugs.push_back(package_slug);
    }
  }

  for (const auto required : {kPrimarySkillName, kCompanionSkillName}) {
    if (std::ranges::find(package_slugs, std::string{required}) == package_slugs.end()) {
      package_slugs.push_back(std::string{required});
    }
  }

  std::ranges::sort(package_slugs);
  package_slugs.erase(std::unique(package_slugs.begin(), package_slugs.end()), package_slugs.end());

  const auto primary = std::ranges::find(package_slugs, std::string{kPrimarySkillName});
  if (primary != package_slugs.end() && primary != package_slugs.begin()) {
    std::rotate(package_slugs.begin(), primary, std::next(primary));
  }

  return package_slugs;
}

std::filesystem::path project_skill_dir_for_package(
  const InstallSkillOptions& options,
  std::string_view package_slug
) {
  const auto out_dir = absolute_normalized(options.out_dir);

  if (package_slug == kPrimarySkillName) {
    return out_dir;
  }

  return out_dir.parent_path() / std::string{package_slug};
}

std::vector<SkillInstallTarget> skill_install_targets(const InstallSkillOptions& options) {
  std::vector<SkillInstallTarget> targets;

  for (const auto& package_slug : bundled_skill_package_slugs_for_agent(options.agent)) {
    SkillInstallTarget target{
      .package_slug = package_slug,
      .source_root = bundled_skill_dir_for_package_and_agent(package_slug, options.agent),
      .target_root = project_skill_dir_for_package(options, package_slug),
    };

    if (package_slug == kCompanionSkillName) {
      if (const auto project_dir = project_companion_skill_dir(options.agent)) {
        target.source_root = *project_dir;
        target.source_kind = "project";
      }
    }

    targets.push_back(std::move(target));
  }

  return targets;
}

bool is_below_or_equal(const std::filesystem::path& child, const std::filesystem::path& parent) {
  const auto normalized_child = absolute_normalized(child);
  const auto normalized_parent = absolute_normalized(parent);
  auto child_it = normalized_child.begin();

  for (auto parent_it = normalized_parent.begin(); parent_it != normalized_parent.end(); ++parent_it) {
    if (child_it == normalized_child.end() || *child_it != *parent_it) {
      return false;
    }

    ++child_it;
  }

  return true;
}

std::optional<std::string> ensure_directory_path(const std::filesystem::path& directory) {
  std::error_code error;
  auto normalized = absolute_normalized(directory);
  std::filesystem::path current;

  for (const auto& part : normalized) {
    current /= part;

    if (current.empty()) {
      continue;
    }

    const auto status = std::filesystem::status(current, error);

    if (error) {
      if (error != std::errc::no_such_file_or_directory) {
        return "Could not inspect path: " + current.string() + ": " + error.message();
      }

      error.clear();
    }

    if (!error && std::filesystem::exists(status)) {
      if (!std::filesystem::is_directory(status)) {
        return "Expected directory but found another file type: " + current.string();
      }

      continue;
    }

    if (!std::filesystem::create_directory(current, error) && error) {
      return "Could not create directory: " + current.string() + ": " + error.message();
    }
  }

  return std::nullopt;
}

// ---------------------------------------------------------------------------
// Installed skill manifests (skill.json) and the stale-skill gate.
//
// Hashes follow payload-markdown's skill manifest scheme (bin/skill.mjs): sha256
// over "<posix path>\0<sha256 of the content, CRLF read as LF>\n" for every file,
// sorted, skipping dotfiles, __pycache__ and the root skill.json. The same digest
// therefore describes a payload-markdown skill whether pmdocs or
// `payload-markdown skill install` wrote it.
// ---------------------------------------------------------------------------

constexpr std::string_view kSkillManifestFile = "skill.json";

std::string normalize_line_endings(std::string content) {
  return replace_all(std::move(content), "\r\n", "\n");
}

std::string skill_files_hash(std::vector<std::pair<std::string, std::string>> files) {
  std::ranges::sort(files, {}, [](const auto& file) { return file.first; });
  std::string digest_input;

  for (const auto& [relative_path, content] : files) {
    digest_input += relative_path;
    digest_input.push_back('\0');
    digest_input += sha256_hex(normalize_line_endings(content));
    digest_input.push_back('\n');
  }

  return sha256_hex(digest_input);
}

bool is_skill_content_path(const std::filesystem::path& relative_path) {
  for (const auto& part : relative_path) {
    const auto name = part.generic_string();

    if (name.empty() || name.front() == '.' || name == "__pycache__") {
      return false;
    }
  }

  return relative_path.generic_string() != kSkillManifestFile;
}

// Regular skill files below `dir` (symlinks skipped), as (posix path, content).
std::vector<std::pair<std::string, std::string>> read_skill_files(const std::filesystem::path& dir) {
  std::vector<std::pair<std::string, std::string>> files;
  std::error_code error;

  if (!std::filesystem::is_directory(dir, error)) {
    return files;
  }

  std::filesystem::recursive_directory_iterator iterator{dir, error};
  const std::filesystem::recursive_directory_iterator end;

  for (; !error && iterator != end; iterator.increment(error)) {
    const auto status = iterator->symlink_status(error);

    if (error) {
      break;
    }

    if (std::filesystem::is_symlink(status)) {
      if (std::filesystem::is_directory(iterator->status(error))) {
        iterator.disable_recursion_pending();
      }

      error.clear();
      continue;
    }

    if (!std::filesystem::is_regular_file(status)) {
      continue;
    }

    const auto relative_path = std::filesystem::relative(iterator->path(), dir, error).lexically_normal();

    if (error || !is_skill_content_path(relative_path)) {
      error.clear();
      continue;
    }

    files.emplace_back(relative_path.generic_string(), read_file(iterator->path()));
  }

  return files;
}

std::string skill_dir_hash(const std::filesystem::path& dir) {
  return skill_files_hash(read_skill_files(dir));
}

std::optional<nlohmann::json> read_skill_manifest(const std::filesystem::path& dir) {
  std::error_code error;
  const auto path = dir / std::string{kSkillManifestFile};

  if (!std::filesystem::is_regular_file(path, error)) {
    return std::nullopt;
  }

  try {
    auto manifest = nlohmann::json::parse(read_file(path));

    if (manifest.is_object()) {
      return manifest;
    }
  } catch (const std::exception&) {
  }

  return std::nullopt;
}

std::string manifest_string(const std::optional<nlohmann::json>& manifest, std::string_view key) {
  if (manifest && manifest->contains(key) && (*manifest)[key].is_string()) {
    return (*manifest)[key].get<std::string>();
  }

  return {};
}

// What a source skill directory would install: payload-markdown-docs records the
// template hash, other packages their own manifest's sha256 (or a computed one).
std::string source_skill_sha256(const std::string& package_slug, const std::filesystem::path& source_root) {
  if (package_slug != kPrimarySkillName) {
    const auto source_manifest = read_skill_manifest(source_root);
    if (const auto sha256 = manifest_string(source_manifest, "sha256"); !sha256.empty()) {
      return sha256;
    }
  }

  return skill_dir_hash(source_root);
}

std::string source_skill_version(const std::string& package_slug, const std::filesystem::path& source_root) {
  if (package_slug == kPrimarySkillName) {
    return std::string{kVersion};
  }

  return manifest_string(read_skill_manifest(source_root), "version");
}

struct SkillStatus {
  std::string package_slug;
  std::string agent;
  std::filesystem::path target_root;
  std::filesystem::path source_root;
  std::string source_kind;
  // missing | current | outdated | modified | unavailable (no source to compare with)
  std::string status;
  std::string installed_version;
  std::string available_version;
  std::optional<nlohmann::json> manifest;
};

SkillStatus skill_status_for(const SkillInstallTarget& target, std::string_view agent) {
  SkillStatus result{
    .package_slug = target.package_slug,
    .agent = std::string{agent},
    .target_root = absolute_normalized(target.target_root),
    .source_root = target.source_root,
    .source_kind = target.source_kind,
  };
  std::error_code error;

  if (!std::filesystem::is_regular_file(result.target_root / "SKILL.md", error)) {
    result.status = "missing";
    return result;
  }

  result.manifest = read_skill_manifest(result.target_root);
  result.installed_version = manifest_string(result.manifest, "version");

  error.clear();
  const auto source_available = std::filesystem::is_regular_file(target.source_root / "SKILL.md", error);

  if (source_available) {
    result.available_version = source_skill_version(target.package_slug, target.source_root);
  }

  const auto installed_sha256 = manifest_string(result.manifest, "sha256");

  if (installed_sha256.empty()) {
    // Installed before manifests existed (or by hand): treat as outdated.
    result.status = source_available ? "outdated" : "unavailable";
    return result;
  }

  if (skill_dir_hash(result.target_root) != installed_sha256) {
    result.status = "modified";
    return result;
  }

  if (!source_available) {
    result.status = "unavailable";
    return result;
  }

  const auto installed_source = target.package_slug == kPrimarySkillName
    ? manifest_string(result.manifest, "source_sha256")
    : installed_sha256;

  result.status = installed_source == source_skill_sha256(target.package_slug, target.source_root) ? "current" : "outdated";

  return result;
}

std::vector<PlannedFile> collect_planned_files(const InstallSkillOptions& options) {
  std::error_code error;
  std::vector<PlannedFile> files;

  for (const auto& target : skill_install_targets(options)) {
    const auto source_root = target.source_root;
    const auto target_root = absolute_normalized(target.target_root);

    if (!std::filesystem::is_directory(source_root, error)) {
      if (target.package_slug == kCompanionSkillName) {
        throw std::runtime_error{
          "The payload-markdown skill was not found in this project's node_modules or in the bundled skill data at "
          + source_root.string()
          + ". The payload-markdown-docs skill depends on it. Install payload-markdown in the project, or reinstall "
            "pmdocs from a package that bundles it (Debian, Homebrew), or set PMDOCS_DATA_DIR."
        };
      }

      throw std::runtime_error{
        "Bundled skill data was not found at " + source_root.string()
        + ". Install pmdocs or set PMDOCS_DATA_DIR for local testing."
      };
    }

    error.clear();
    std::filesystem::recursive_directory_iterator iterator{source_root, error};
    const std::filesystem::recursive_directory_iterator end;

    if (error) {
      throw std::runtime_error{"Could not read bundled skill data: " + error.message()};
    }

    for (; iterator != end; iterator.increment(error)) {
      if (error) {
        throw std::runtime_error{"Could not traverse bundled skill data: " + error.message()};
      }

      const auto& entry = *iterator;
      const auto status = entry.symlink_status(error);

      if (error) {
        throw std::runtime_error{"Could not inspect bundled skill file: " + error.message()};
      }

      if (std::filesystem::is_symlink(status)) {
        if (entry.is_directory(error)) {
          iterator.disable_recursion_pending();
        }

        continue;
      }

      if (std::filesystem::is_directory(status)) {
        continue;
      }

      if (!std::filesystem::is_regular_file(status)) {
        continue;
      }

      auto relative_path = std::filesystem::relative(entry.path(), source_root, error);

      if (error) {
        throw std::runtime_error{"Could not compute bundled skill relative path: " + error.message()};
      }

      relative_path = relative_path.lexically_normal();

      if (!is_safe_relative_path(relative_path)) {
        throw std::runtime_error{"Unsafe bundled skill path: " + relative_path.generic_string()};
      }

      const auto destination_path = absolute_normalized(target_root / relative_path);

      if (!is_below_or_equal(destination_path, target_root)) {
        throw std::runtime_error{"Refusing to write outside target directory: " + relative_path.generic_string()};
      }

      files.push_back({
        .source_path = entry.path(),
        .destination_path = destination_path,
        .relative_path = relative_path,
        .display_path = std::filesystem::path{target.package_slug} / relative_path,
        // Only pmdocs' own skill is a template. Other packages' skills are copied
        // byte for byte, so their own drift checks (payload-markdown skill check)
        // still match.
        .content = target.package_slug == kPrimarySkillName
          ? render_template(read_file(entry.path()), options)
          : read_file(entry.path()),
      });
    }
  }

  // The installed payload-markdown-docs skill records what it was rendered from, so
  // `pmdocs skill check` can tell an outdated install from a hand-edited one.
  // (payload-markdown's skill already carries its own skill.json.)
  // Other packages normally ship their own skill.json; one is generated only when not.
  for (const auto& target : skill_install_targets(options)) {
    const auto primary = target.package_slug == kPrimarySkillName;

    if (!primary && read_skill_manifest(target.source_root)) {
      continue;
    }

    std::vector<std::pair<std::string, std::string>> installed;
    for (const auto& file : files) {
      if (file.display_path.begin() != file.display_path.end()
          && file.display_path.begin()->generic_string() == target.package_slug
          && is_skill_content_path(file.relative_path)) {
        installed.emplace_back(file.relative_path.generic_string(), file.content);
      }
    }

    nlohmann::json manifest = {
      {"name", target.package_slug},
      {"variant", options.agent},
      {"sha256", skill_files_hash(installed)},
    };

    if (primary) {
      manifest["package"] = "payload-markdown-docs";
      manifest["version"] = std::string{kVersion};
      manifest["source_sha256"] = skill_dir_hash(target.source_root);
      manifest["docsRoot"] = options.docs_root;
      manifest["packageManager"] = options.package_manager;
    }
    const auto target_root = absolute_normalized(target.target_root);

    std::erase_if(files, [&](const PlannedFile& file) {
      return file.destination_path == target_root / std::string{kSkillManifestFile};
    });
    files.push_back({
      .destination_path = target_root / std::string{kSkillManifestFile},
      .relative_path = std::string{kSkillManifestFile},
      .display_path = std::filesystem::path{target.package_slug} / std::string{kSkillManifestFile},
      .content = manifest.dump(2) + "\n",
    });
  }

  std::ranges::sort(files, {}, [](const PlannedFile& file) {
    return file.display_path.empty()
      ? file.relative_path.generic_string()
      : file.display_path.generic_string();
  });

  return files;
}

std::optional<std::filesystem::path> detect_payload_app_dir() {
  static const std::vector<std::filesystem::path> candidates = {
    "src/app/(payload)",
    "app/(payload)",
    "dev/app/(payload)",
  };

  std::error_code error;
  for (const auto& candidate : candidates) {
    if (std::filesystem::is_directory(candidate, error)) {
      return candidate;
    }

    error.clear();
  }

  return std::nullopt;
}

// The plugin is published as payload-markdown-docs and @valkyrianlabs/payload-markdown-docs.
// Generated route files import whichever the app depends on (the nearest package.json at or
// above the route group), and the unscoped name when neither is listed.
std::string plugin_package_for_app(const std::filesystem::path& payload_app_dir) {
  constexpr std::string_view kUnscoped = "payload-markdown-docs";
  constexpr std::string_view kScoped = "@valkyrianlabs/payload-markdown-docs";
  auto directory = absolute_normalized(payload_app_dir);

  while (true) {
    std::error_code error;
    const auto manifest_path = directory / "package.json";

    if (std::filesystem::is_regular_file(manifest_path, error)) {
      try {
        const auto manifest = nlohmann::json::parse(read_file(manifest_path));
        const auto depends_on = [&](std::string_view name) {
          for (const auto* key : {"dependencies", "devDependencies", "peerDependencies"}) {
            if (manifest.contains(key) && manifest[key].is_object() && manifest[key].contains(name)) {
              return true;
            }
          }
          return false;
        };

        if (depends_on(kUnscoped)) {
          return std::string{kUnscoped};
        }
        if (depends_on(kScoped)) {
          return std::string{kScoped};
        }
      } catch (const std::exception&) {
      }

      return std::string{kUnscoped};
    }

    if (!directory.has_parent_path() || directory.parent_path() == directory) {
      return std::string{kUnscoped};
    }

    directory = directory.parent_path();
  }
}

std::vector<PlannedFile> collect_asset_route_files(const InstallRoutesOptions& options) {
  const auto target_root = absolute_normalized(options.payload_app_dir);
  std::vector<PlannedFile> files;

  for (const auto& route : asset_route_templates()) {
    auto relative_path = route.relative_path.lexically_normal();

    if (!is_safe_relative_path(relative_path)) {
      throw std::runtime_error{"Unsafe asset route path: " + relative_path.generic_string()};
    }

    const auto destination_path = absolute_normalized(target_root / relative_path);

    if (!is_below_or_equal(destination_path, target_root)) {
      throw std::runtime_error{"Refusing to write outside payload app directory: " + relative_path.generic_string()};
    }

    files.push_back({
      .destination_path = destination_path,
      .relative_path = relative_path,
      .content = replace_all(std::string{route.content}, "{{packageName}}", plugin_package_for_app(options.payload_app_dir)),
    });
  }

  return files;
}

std::vector<std::string> find_conflicts(const std::vector<PlannedFile>& files) {
  std::vector<std::string> conflicts;
  std::error_code error;

  for (const auto& file : files) {
    const auto label = file.display_path.empty() ? file.relative_path : file.display_path;
    const auto status = std::filesystem::symlink_status(file.destination_path, error);

    if (error) {
      if (error == std::errc::no_such_file_or_directory) {
        error.clear();
        continue;
      }

      conflicts.push_back(label.generic_string() + " (could not inspect destination)");
      error.clear();
      continue;
    }

    if (!std::filesystem::exists(status)) {
      continue;
    }

    if (!std::filesystem::is_regular_file(status)) {
      conflicts.push_back(label.generic_string() + " (destination is not a regular file)");
      continue;
    }

    if (read_file(file.destination_path) != file.content) {
      conflicts.push_back(label.generic_string());
    }
  }

  return conflicts;
}

std::string format_install_plan(const InstallSkillOptions& options, const std::vector<PlannedFile>& files) {
  std::ostringstream out;
  out << (options.dry_run ? "pmdocs install skill dry-run" : "pmdocs install skill") << "\n\n";
  out << "Agent: " << options.agent << "\n";
  out << "Sources:\n";
  for (const auto& target : skill_install_targets(options)) {
    out << "- " << target.package_slug << ": " << target.source_root.string();
    if (target.source_kind == "project") {
      out << " (project node_modules)";
    }
    out << "\n";
  }
  out << "Targets:\n";
  for (const auto& target : skill_install_targets(options)) {
    out << "- " << target.package_slug << ": " << absolute_normalized(target.target_root).string() << "\n";
  }
  out << "Files:\n";

  for (const auto& file : files) {
    const auto label = file.display_path.empty() ? file.relative_path : file.display_path;
    out << "- " << label.generic_string() << "\n";
  }

  return out.str();
}

std::string format_conflicts(const std::vector<std::string>& conflicts) {
  std::ostringstream out;
  out << "Skill files already exist with different content. Use --force to overwrite:\n";

  for (const auto& conflict : conflicts) {
    out << "- " << conflict << "\n";
  }

  return out.str();
}

std::string format_route_conflicts(const std::vector<std::string>& conflicts) {
  std::ostringstream out;
  out << "Asset route files already exist with different content. Use --force to overwrite:\n";

  for (const auto& conflict : conflicts) {
    out << "- " << conflict << "\n";
  }

  return out.str();
}

std::optional<std::string> write_planned_files(const std::vector<PlannedFile>& files, bool force) {
  for (const auto& file : files) {
    if (const auto error = ensure_directory_path(file.destination_path.parent_path())) {
      return *error;
    }

    std::error_code status_error;
    const auto status = std::filesystem::symlink_status(file.destination_path, status_error);
    const auto destination_exists = !status_error && std::filesystem::exists(status);

    if (status_error && status_error != std::errc::no_such_file_or_directory) {
      return "Could not inspect destination: " + file.destination_path.string() + ": " + status_error.message();
    }

    if (destination_exists && !std::filesystem::is_regular_file(status)) {
      return "Refusing to overwrite non-regular file: " + file.destination_path.string();
    }

    if (!force && destination_exists && read_file(file.destination_path) == file.content) {
      continue;
    }

    write_file(file.destination_path, file.content);
  }

  return std::nullopt;
}

std::string root_help_text() {
  return R"(pmdocs

Usage:
  pmdocs --help
  pmdocs --version
  pmdocs doctor
  pmdocs install skill --agent codex [options]
  pmdocs install routes [options]
  pmdocs skill install [options]
  pmdocs skill check [options]
  pmdocs skill update [options]
  pmdocs validate [docs-root] [options]
  pmdocs manifest [docs-root] [options]
  pmdocs plan [docs-root] [options]
  pmdocs push [docs-root] [options]
  pmdocs keygen [options]
  pmdocs facts <ls|show|scaffold|fill|check|unused|export> [options]

Commands:
  doctor          Show native CLI diagnostics.
  install skill   Install bundled AI-agent skill guidance into the current project.
  install routes  Install public Next asset route files.
  skill install   Alias for install skill. Defaults to Codex for compatibility.
  skill check     Report whether installed agent skills are current.
  skill update    Update installed agent skills to the current versions.
  validate        Validate a local docs package.
  manifest        Print a JSON docs package manifest.
  plan            Build a sync plan against optional existing docs records.
  push            Sign and upload a docs package manifest to a Payload sync endpoint.
  keygen          Generate Ed25519 keys for signed sync.
  facts           Check and fill source-backed reference tables (docs/facts.toml).
)";
}

std::string docs_command_help_text(std::string_view command) {
  std::ostringstream out;
  out << "pmdocs " << command << " [docs-root]\n\n";
  out << "Options:\n";
  out << "  --docs <path>             Docs source root. Defaults to ./docs.\n";
  out << "  --skills <path>           Skills source root. Defaults to ./skills.\n";
  out << "  --llms <path>             llms.txt path. Defaults to ./llms.txt.\n";
  out << "  --llms-full <path>        llms-full.txt path. Defaults to ./llms-full.txt.\n";
  out << "  --no-docs                 Exclude Markdown docs records.\n";
  out << "  --no-skills               Exclude skill artifacts.\n";
  out << "  --no-llms                 Exclude llms.txt.\n";
  out << "  --no-llms-full            Exclude llms-full.txt.\n";
  out << "  --skip-hidden             Skip hidden files and directories (names starting with a dot).\n";

  if (command == "validate" || command == "plan") {
    out << "  --route-base <path>        Docs route base for local routes. Defaults to /<source>; use the docs\n";
    out << "                             set's route for grouped (/<group>/<source>) or product-nested\n";
    out << "                             (/<group>/<source>/docs) docs sets.\n";
    out << "  --asset-route-base <path>  Asset route base. Defaults to --route-base; use /<group>/<source>\n";
    out << "                             for product-nested docs sets.\n";
  }

  if (command == "plan") {
    out << "  --existing <path>          JSON array of existing docs records.\n";
    out << "  --existing-assets <path>   JSON array of existing asset records.\n";
    out << "  --publish                  Plan published output, like push --publish.\n";
    out << "  --delete-behavior <value>  archive, delete, draft, or ignore.\n";
    out << "\n";
    out << "Server plan (a signed dry run; same credentials as push):\n";
    out << "  --endpoint <url>           Sync endpoint URL. The server plans against its records and reports\n";
    out << "                             Markdown diagnostics (payload-markdown renderer) and broken links/anchors,\n";
    out << "                             one line each: path:line:col severity code message.\n";
    out << "  --allow-insecure-http      Allow a plain http:// endpoint on any host (trusted networks only).\n";
    out << "  --key-id <id>              Server-configured Ed25519 key id.\n";
    out << "  --private-key-file <path>  Private key file from keygen, or an unencrypted OpenSSH Ed25519 key.\n";
    out << "  --private-key-env <name>   Environment variable containing the private key.\n";
    out << "  --github-oidc              Use GitHub Actions OIDC bearer auth instead of Ed25519.\n";
    out << "  --oidc-token-env <name>    Environment variable containing an already-fetched OIDC token.\n";
    out << "  --strict                   Exit 1 on any warning or error diagnostic (the server checks every page).\n";
    out << "  --full-check               Check every page, not only the pages this sync creates or changes.\n";
    out << "\n";
  }

  out << "  --json                     Print JSON output.\n";
  out << "  --pretty                   Pretty-print JSON output.\n";
  out << "  --source <id>              Docs set slug. Defaults to the repository name from GITHUB_REPOSITORY,\n";
  out << "                             otherwise the docs root directory name (local-docs when it is \"docs\").\n";
  out << "  --repository <repo>        Source repository metadata.\n";
  out << "  --branch <branch>          Source branch metadata.\n";
  out << "  --commit <sha>             Source commit metadata.\n";
  out << "  --max-files <number>       Maximum docs file count and asset count. Defaults to 500.\n";
  out << "  --max-file-bytes <number>  Maximum size of a single docs file or asset. Defaults to 500000.\n";
  out << "  --max-total-bytes <number> Maximum total bytes of docs and asset contents. Defaults to 5000000.\n";
  out << "  --max-body-bytes <number>  Maximum serialized sync request body bytes; match the server's sync\n";
  out << "                             maxBodyBytes. Defaults to 5000000.\n";
  out << "  --help                     Show this help.\n";

  return out.str();
}

std::string keygen_help_text() {
  return R"(pmdocs keygen

Options:
  --format <pem|base64>  Output key format. Defaults to pem.
  --out <dir>            Write docs-sync-public.pem and docs-sync-private.pem.
  --force                Overwrite existing key files when used with --out.
  --help                 Show this help.
)";
}

std::string push_command_help_text() {
  return R"(pmdocs push [docs-root]

Options:
  --docs <path>             Docs source root. Defaults to ./docs.
  --skills <path>           Skills source root. Defaults to ./skills.
  --llms <path>             llms.txt path. Defaults to ./llms.txt.
  --llms-full <path>        llms-full.txt path. Defaults to ./llms-full.txt.
  --no-docs                 Exclude Markdown docs records.
  --no-skills               Exclude skill artifacts.
  --no-llms                 Exclude llms.txt.
  --no-llms-full            Exclude llms-full.txt.
  --skip-hidden             Skip hidden files and directories (names starting with a dot).
  --endpoint <url>          Full Payload sync endpoint URL. Must be https:// unless the host is
                            localhost, 127.x.x.x or ::1.
  --allow-insecure-http     Allow a plain http:// endpoint on any host (trusted networks only).
  --key-id <id>             Server-configured Ed25519 key id.
  --private-key-file <path> Private key file from keygen, or an unencrypted OpenSSH Ed25519 key.
  --private-key-env <name>  Environment variable containing the private key.
  --github-oidc             Use GitHub Actions OIDC bearer auth instead of Ed25519.
  --oidc-token-env <name>   Environment variable containing an already-fetched OIDC token.
  --dry-run                 Validate and submit a dry-run request without applying writes.
  --strict                  Strict Markdown checks: the server rejects the sync (nothing is written) when
                            any page has a warning or error diagnostic or a broken link or anchor; a
                            dry run exits 1 instead. Every page is checked.
  --full-check              Check every page, not only the pages this sync creates or changes.
  --strict-routes           Fail when assets are included but public Next asset route files are missing.
  --publish                 Request published output. Server must allow publishing.
  --delete-behavior <value> archive, delete, draft, or ignore. Defaults to archive.
  --json                    Print structured JSON output.
  --pretty                  Pretty-print JSON output with --json.
  --source <id>             Docs set slug. Defaults to the repository name from GITHUB_REPOSITORY,
                            otherwise the docs root directory name (local-docs when it is "docs").
                            Pass it explicitly in CI.
  --repository <repo>       Source repository metadata.
  --branch <branch>         Source branch metadata.
  --commit <sha>            Source commit metadata.
  --max-files <number>      Maximum docs file count and asset count. Defaults to 500.
  --max-file-bytes <number> Maximum size of a single docs file or asset. Defaults to 500000.
  --max-total-bytes <number> Maximum total bytes of docs and asset contents. Defaults to 5000000.
  --max-body-bytes <number> Maximum serialized request body bytes; match the server's sync
                            maxBodyBytes. Defaults to 5000000.
  --help                    Show this help.

The server renders the pages a sync creates or changes with payload-markdown and reports what the
renderer finds plus broken links and anchors, one line each: path:line:col severity code message.
--json adds them as "diagnostics" (the server's report) and "diagnosticsFailed".

GitHub OIDC requires workflow permissions: id-token: write and contents: read.
Hard delete requires explicit server sync.allowHardDelete. Existing collection and block targets are not supported yet.
)";
}

std::string doctor_help_text() {
  return R"(pmdocs doctor

Usage:
  pmdocs doctor

Reports local native CLI diagnostics only. It does not check networking,
Payload server configuration, auth, OIDC, or signing.

Exits 0 with "status: ok" when the payload-markdown-docs skill and the
payload-markdown skill are available (bundled, or payload-markdown's from the
project's node_modules), and 1 with "status: degraded" when either is missing
(pmdocs install skill cannot work).
)";
}

std::string skill_install_help_text() {
  std::ostringstream out;
  out << R"(pmdocs install skill

Usage:
  pmdocs install skill --agent codex [options]
  pmdocs install skill --agent claude [options]
  pmdocs install skill --codex [options]
  pmdocs install skill --claude [options]
  pmdocs skill install [options]

Options:
  --agent <codex|claude>    Agent target.
  --codex                   Install the Codex skill pack.
  --claude                  Install the Claude skill pack.
  --out <path>              Output directory for payload-markdown-docs. Defaults to .agents/skills/payload-markdown-docs for Codex and .claude/skills/payload-markdown-docs for Claude. The payload-markdown companion skill is installed next to it.
  --docs-root <path>        Docs root to render into installed guidance. Defaults to ./docs.
  --package-manager <name>  Package manager to render into installed guidance. Defaults to npm.
  --force                   Overwrite existing skill files.
  --dry-run                 Print planned writes without changing files.
  --help                    Show this help.

Installs the payload-markdown-docs skill and the payload-markdown skill it builds
on (directives, styling, layout, MCP), plus any other skill package bundled for the
selected agent. The payload-markdown skill comes from the project's installed
payload-markdown package (node_modules/payload-markdown or
node_modules/@valkyrianlabs/payload-markdown) when present, so it matches the
version the app runs, and from the pmdocs data directory otherwise. The installer
renders {{docsRoot}} and {{packageManager}} placeholders in payload-markdown-docs
files and copies other packages' files unchanged.

Bundled Codex skill sources:
)";
  InstallSkillOptions codex_options;
  codex_options.agent = "codex";
  codex_options.out_dir = default_project_skill_dir_for_agent("codex");
  for (const auto& target : skill_install_targets(codex_options)) {
    out << "  " << target.package_slug << ": " << target.source_root.string() << "\n";
  }
  out << "Bundled Claude skill sources:\n";
  InstallSkillOptions claude_options;
  claude_options.agent = "claude";
  claude_options.out_dir = default_project_skill_dir_for_agent("claude");
  for (const auto& target : skill_install_targets(claude_options)) {
    out << "  " << target.package_slug << ": " << target.source_root.string() << "\n";
  }

  return out.str();
}

std::string install_routes_help_text() {
  return R"(pmdocs install routes

Usage:
  pmdocs install routes [options]

Options:
  --payload-app <path>  Payload app route group. Defaults to src/app/(payload), app/(payload), or dev/app/(payload) when found.
  --app <path>          Alias for --payload-app.
  --force               Overwrite existing route files.
  --dry-run             Print planned writes without changing files.
  --help                Show this help.

Installs public Next App Router files for /llms.txt, /llms-full.txt, and
docs-set skill asset URLs so those routes can reach plugin-owned Payload asset
handlers instead of a frontend catch-all.
)";
}

std::string format_routes_plan(const InstallRoutesOptions& options, const std::vector<PlannedFile>& files) {
  std::ostringstream out;
  out << (options.dry_run ? "pmdocs install routes dry-run" : "pmdocs install routes") << "\n\n";
  out << "Payload app route group: " << absolute_normalized(options.payload_app_dir).string() << "\n";
  out << "Files:\n";

  for (const auto& file : files) {
    out << "- " << file.relative_path.generic_string() << "\n";
  }

  out << "\n";
  out << "Routes:\n";
  out << "- /llms.txt\n";
  out << "- /llms-full.txt\n";
  out << "- /plugins/<docs-set-slug>/llms.txt\n";
  out << "- /plugins/<docs-set-slug>/llms-full.txt\n";
  out << "- /plugins/<docs-set-slug>/skills/<agent>\n";
  out << "- /plugins/<docs-set-slug>/skills/<agent>/SKILL.md\n";
  out << "\n";
  out << "IMPORTANT:\n";
  out << "These files must be committed to your Next app repository.\n";
  out << "Payload config endpoints alone cannot create public Next filesystem routes.\n";
  out << "If you deploy without these files, /llms.txt and /skills routes will 404.\n";

  return out.str();
}

CommandResult make_stdout(std::string output) {
  return {
    .exit_code = 0,
    .stdout_text = std::move(output),
  };
}

CommandResult doctor_result() {
  std::error_code cwd_error;
  const auto cwd = std::filesystem::current_path(cwd_error);
  const auto actual_data_dir = data_dir();
  const auto skill_source = bundled_skill_dir();
  std::error_code skill_error;
  const auto skill_found = std::filesystem::is_regular_file(skill_source / "SKILL.md", skill_error);
  const auto project_skill_path = absolute_normalized(default_project_skill_dir());
  const auto override = std::getenv("PMDOCS_DATA_DIR");
  InstallSkillOptions codex_options;
  codex_options.agent = "codex";
  codex_options.out_dir = default_project_skill_dir_for_agent("codex");
  const auto skill_targets = skill_install_targets(codex_options);
  std::vector<std::string> found_skill_packages;
  std::string companion_source = "missing";

  for (const auto& target : skill_targets) {
    skill_error.clear();
    if (std::filesystem::is_regular_file(target.source_root / "SKILL.md", skill_error)) {
      found_skill_packages.push_back(target.package_slug);

      if (target.package_slug == kCompanionSkillName) {
        companion_source = target.source_kind + ": " + target.source_root.string();
      }
    }
  }

  nlohmann::json diagnostics = {
    {"version", std::string{kVersion}},
    {"compiled_data_dir", compiled_data_dir().string()},
    {"data_dir", actual_data_dir.string()},
    {"skill_source", skill_source.string()},
    {"skill_found", skill_found},
    {"skill_packages", found_skill_packages},
    {"companion_skill_source", companion_source},
    {"project_skill_path", project_skill_path.string()},
  };

  if (!cwd_error) {
    diagnostics["cwd"] = cwd.string();
  }

  if (override != nullptr && *override != '\0') {
    diagnostics["data_dir_override"] = override;
  }

  std::ostringstream out;
  out << "pmdocs doctor\n";
  out << "version: " << diagnostics["version"].get<std::string>() << "\n";

  if (cwd_error) {
    out << "cwd: unavailable (" << cwd_error.message() << ")\n";
  } else {
    out << "cwd: " << diagnostics["cwd"].get<std::string>() << "\n";
  }

  out << "compiled_data_dir: " << diagnostics["compiled_data_dir"].get<std::string>() << "\n";

  if (diagnostics.contains("data_dir_override")) {
    out << "data_dir_override: " << diagnostics["data_dir_override"].get<std::string>() << "\n";
  }

  out << "data_dir: " << diagnostics["data_dir"].get<std::string>() << "\n";
  out << "skill_source: " << diagnostics["skill_source"].get<std::string>() << "\n";
  out << "skill_status: " << (skill_found ? "found" : "not found") << "\n";
  out << "skill_packages:";
  for (const auto& package_slug : found_skill_packages) {
    out << " " << package_slug;
  }
  out << "\n";
  out << "companion_skill_source: " << companion_source << "\n";
  out << "project_skill_path: " << diagnostics["project_skill_path"].get<std::string>() << "\n";

  const auto companion_found =
    std::ranges::find(found_skill_packages, std::string{kCompanionSkillName}) != found_skill_packages.end();
  std::vector<std::string> notes;

  if (!skill_found) {
    notes.push_back(
      "Bundled payload-markdown-docs skill data was not found, so `pmdocs install skill` cannot work. "
      "Reinstall pmdocs from a package that bundles skill data (the Debian package or the Homebrew formula), build with "
      "-Dinstall_skill_data=true, or set PMDOCS_DATA_DIR."
    );
  } else if (!companion_found) {
    notes.push_back(
      "The payload-markdown skill was found neither in this project's node_modules nor in the bundled skill data, "
      "so `pmdocs install skill` cannot install it. Install payload-markdown in the project, or reinstall pmdocs from "
      "the Debian package or the Homebrew formula."
    );
  }

  if (!notes.empty()) {
    out << "diagnostics:\n";
    for (const auto& note : notes) {
      out << "- " << note << "\n";
    }
  }

  // Missing skill data breaks a documented command: report it as degraded with
  // a non-zero exit so scripts and package tests notice.
  const auto healthy = skill_found && companion_found;
  out << "status: " << (healthy ? "ok" : "degraded") << "\n";

  return {
    .exit_code = healthy ? 0 : 1,
    .stdout_text = out.str(),
  };
}

struct ArgvBuffer {
  std::vector<std::string> storage;
  std::vector<char*> argv;
};

struct DocsOptionsRefs {
  CLI::Option* docs_root = nullptr;
  CLI::Option* llms = nullptr;
  CLI::Option* llms_full = nullptr;
  CLI::Option* skills = nullptr;
};

struct InstallOptionsRefs {
  CLI::Option* agent = nullptr;
  CLI::Option* claude = nullptr;
  CLI::Option* codex = nullptr;
  CLI::Option* out = nullptr;
};

struct InstallRoutesOptionsRefs {
  CLI::Option* payload_app = nullptr;
};

ArgvBuffer to_argv_buffer(const std::vector<std::string_view>& args) {
  ArgvBuffer buffer;
  buffer.storage.reserve(args.size() + 1);
  buffer.argv.reserve(args.size() + 1);
  buffer.storage.emplace_back("pmdocs");

  for (const auto argument : args) {
    buffer.storage.emplace_back(argument);
  }

  for (auto& argument : buffer.storage) {
    buffer.argv.push_back(argument.data());
  }

  return buffer;
}

} // namespace

std::filesystem::path compiled_data_dir() {
  return std::filesystem::path{PMDOCS_DATA_DIR};
}

std::filesystem::path data_dir() {
  if (const char* override_dir = std::getenv("PMDOCS_DATA_DIR")) {
    if (*override_dir != '\0') {
      return std::filesystem::path{override_dir};
    }
  }

  return compiled_data_dir();
}

std::filesystem::path bundled_skill_dir() {
  return bundled_skill_dir_for_agent("codex");
}

std::filesystem::path default_project_skill_dir() {
  return default_project_skill_dir_for_agent("codex");
}

CommandResult run_skill_install(const InstallSkillOptions& options) {
  try {
    auto planned_files = collect_planned_files(options);

    // Installs this tool (or payload-markdown's installer) wrote and nobody edited
    // since are replaced wholesale, so files a newer skill dropped do not linger.
    std::vector<std::filesystem::path> replace_roots;
    for (const auto& target : skill_install_targets(options)) {
      const auto status = skill_status_for(target, options.agent);
      const auto versioned = !manifest_string(status.manifest, "sha256").empty();

      if (status.status == "current" || status.status == "outdated" || status.status == "unavailable") {
        if (versioned || options.replace_unversioned) {
          replace_roots.push_back(status.target_root);
        }
      }
    }

    const auto is_replaced = [&](const PlannedFile& file) {
      return std::ranges::any_of(replace_roots, [&](const auto& root) {
        return is_below_or_equal(file.destination_path, root);
      });
    };

    if (!options.force) {
      std::vector<PlannedFile> checked;
      std::ranges::copy_if(planned_files, std::back_inserter(checked), [&](const auto& file) { return !is_replaced(file); });
      const auto conflicts = find_conflicts(checked);

      if (!conflicts.empty()) {
        return {
          .exit_code = 1,
          .stderr_text = format_conflicts(conflicts),
        };
      }
    }

    if (options.dry_run) {
      return make_stdout(format_install_plan(options, planned_files));
    }

    for (const auto& root : replace_roots) {
      std::error_code remove_error;
      std::filesystem::remove_all(root, remove_error);

      if (remove_error) {
        return {
          .exit_code = 1,
          .stderr_text = "Could not replace " + root.string() + ": " + remove_error.message() + "\n",
        };
      }
    }

    for (const auto& file : planned_files) {
      if (const auto error = ensure_directory_path(file.destination_path.parent_path())) {
        return {
          .exit_code = 1,
          .stderr_text = *error + "\n",
        };
      }

      std::error_code status_error;
      const auto status = std::filesystem::symlink_status(file.destination_path, status_error);
      const auto destination_exists = !status_error && std::filesystem::exists(status);

      if (status_error && status_error != std::errc::no_such_file_or_directory) {
        return {
          .exit_code = 1,
          .stderr_text = "Could not inspect destination: " + file.destination_path.string() + ": " + status_error.message() + "\n",
        };
      }

      if (destination_exists && !std::filesystem::is_regular_file(status)) {
        return {
          .exit_code = 1,
          .stderr_text = "Refusing to overwrite non-regular file: " + file.destination_path.string() + "\n",
        };
      }

      if (!options.force && destination_exists && read_file(file.destination_path) == file.content) {
        continue;
      }

      write_file(file.destination_path, file.content);
    }

    return make_stdout(format_install_plan(options, planned_files));
  } catch (const std::exception& error) {
    return {
      .exit_code = 1,
      .stderr_text = std::string{error.what()} + "\n",
    };
  }
}

namespace {

struct InstalledAgentSkills {
  InstallSkillOptions options;
  std::vector<SkillStatus> statuses;
};

// Agents whose payload-markdown-docs skill is installed (or the requested one).
std::vector<InstalledAgentSkills> installed_agent_skills(const SkillCheckOptions& check) {
  std::vector<InstalledAgentSkills> installed;
  std::vector<std::string> agents;

  if (!check.agent.empty()) {
    agents.push_back(check.agent);
  } else {
    agents = {"claude", "codex"};
  }

  for (const auto& agent : agents) {
    InstallSkillOptions options;
    options.agent = agent;
    options.out_dir = check.out_dir.empty() ? default_project_skill_dir_for_agent(agent) : check.out_dir;

    std::error_code error;
    if (check.agent.empty() && !std::filesystem::is_regular_file(absolute_normalized(options.out_dir) / "SKILL.md", error)) {
      continue;
    }

    const auto manifest = read_skill_manifest(absolute_normalized(options.out_dir));
    options.docs_root = !check.docs_root.empty() ? check.docs_root
      : !manifest_string(manifest, "docsRoot").empty() ? manifest_string(manifest, "docsRoot") : options.docs_root;
    options.package_manager = !check.package_manager.empty() ? check.package_manager
      : !manifest_string(manifest, "packageManager").empty() ? manifest_string(manifest, "packageManager") : options.package_manager;

    InstalledAgentSkills entry{.options = options};
    for (const auto& target : skill_install_targets(options)) {
      entry.statuses.push_back(skill_status_for(target, agent));
    }

    installed.push_back(std::move(entry));
  }

  return installed;
}

std::string describe_status(const SkillStatus& status) {
  std::ostringstream out;
  out << status.status;

  if (status.status == "outdated") {
    out << " (installed " << (status.installed_version.empty() ? "unversioned" : status.installed_version)
        << ", available " << (status.available_version.empty() ? "newer" : status.available_version) << ")";
  } else if (status.status == "current" && !status.installed_version.empty()) {
    out << " (" << status.installed_version << ")";
  } else if (status.status == "modified") {
    out << " (edited since install)";
  }

  return out.str();
}

bool needs_update(const SkillStatus& status) {
  return status.status == "outdated" || status.status == "missing";
}

} // namespace

CommandResult run_skill_check(const SkillCheckOptions& options) {
  try {
    const auto installed = installed_agent_skills(options);
    nlohmann::json report = nlohmann::json::array();
    std::ostringstream out;
    bool all_current = !installed.empty();
    bool any_modified = false;

    out << "pmdocs skill check\n\n";

    if (installed.empty()) {
      out << "No payload-markdown-docs skill is installed in .claude/skills or .agents/skills.\n"
          << "Install it with `pmdocs install skill --agent claude` or `--agent codex`.\n";
    }

    for (const auto& agent : installed) {
      for (const auto& status : agent.statuses) {
        all_current = all_current && status.status == "current";
        any_modified = any_modified || status.status == "modified";
        out << agent.options.agent << " " << status.package_slug << ": " << describe_status(status) << "\n";
        report.push_back({
          {"agent", agent.options.agent},
          {"package", status.package_slug},
          {"status", status.status},
          {"path", status.target_root.string()},
          {"installedVersion", status.installed_version},
          {"availableVersion", status.available_version},
          {"source", status.source_root.string()},
          {"sourceKind", status.source_kind},
        });
      }
    }

    if (!installed.empty() && !all_current) {
      out << "\nRun `pmdocs skill update` to install the current skills"
          << (any_modified ? " (add --force to replace locally edited ones)" : "") << ".\n";
    }

    out << "status: " << (all_current ? "current" : "stale") << "\n";

    if (options.json) {
      return {
        .exit_code = all_current ? 0 : 1,
        .stdout_text = nlohmann::json{{"status", all_current ? "current" : "stale"}, {"skills", report}}.dump(2) + "\n",
      };
    }

    return {
      .exit_code = all_current ? 0 : 1,
      .stdout_text = out.str(),
    };
  } catch (const std::exception& error) {
    return {
      .exit_code = 1,
      .stderr_text = std::string{error.what()} + "\n",
    };
  }
}

CommandResult run_skill_update(const SkillCheckOptions& options) {
  try {
    const auto installed = installed_agent_skills(options);

    if (installed.empty()) {
      return {
        .exit_code = 1,
        .stderr_text = "No payload-markdown-docs skill is installed in .claude/skills or .agents/skills. "
                       "Install it with `pmdocs install skill --agent claude` or `--agent codex`.\n",
      };
    }

    std::ostringstream out;
    std::ostringstream modified;
    out << (options.dry_run ? "pmdocs skill update dry-run" : "pmdocs skill update") << "\n\n";

    for (const auto& agent : installed) {
      for (const auto& status : agent.statuses) {
        if (status.status == "modified" && !options.force) {
          modified << "- " << status.target_root.string() << "\n";
        }
      }
    }

    if (!modified.str().empty()) {
      return {
        .exit_code = 1,
        .stderr_text = "These installed skills were edited since they were installed; not replacing them. "
                       "Keep the edits elsewhere, then run `pmdocs skill update --force`:\n" + modified.str(),
      };
    }

    for (const auto& agent : installed) {
      const auto stale = std::ranges::any_of(agent.statuses, [&](const auto& status) {
        return needs_update(status) || (options.force && status.status == "modified");
      });
      const auto settings_changed = (!options.docs_root.empty() || !options.package_manager.empty());

      if (!stale && !settings_changed) {
        out << agent.options.agent << ": already current\n";
        continue;
      }

      auto install = agent.options;
      install.force = options.force;
      install.dry_run = options.dry_run;
      install.replace_unversioned = true;

      const auto result = run_skill_install(install);
      if (result.exit_code != 0) {
        return result;
      }

      for (const auto& status : agent.statuses) {
        out << agent.options.agent << " " << status.package_slug << ": " << describe_status(status)
            << (options.dry_run ? " -> would update" : " -> updated") << "\n";
      }
    }

    return make_stdout(out.str());
  } catch (const std::exception& error) {
    return {
      .exit_code = 1,
      .stderr_text = std::string{error.what()} + "\n",
    };
  }
}

std::string stale_skill_notice() {
  if (const char* setting = std::getenv("PMDOCS_SKILL_CHECK"); setting != nullptr && std::string_view{setting} == "0") {
    return {};
  }

  try {
    std::vector<std::string> stale;

    for (const auto& agent : installed_agent_skills({})) {
      for (const auto& status : agent.statuses) {
        if (needs_update(status)) {
          stale.push_back(agent.options.agent + " " + status.package_slug + " " + describe_status(status));
        }
      }
    }

    if (stale.empty()) {
      return {};
    }

    std::ostringstream out;
    out << "pmdocs: the agent skill installed in this project is stale:\n";
    for (const auto& line : stale) {
      out << "  " << line << "\n";
    }
    out << "Run `pmdocs skill update` (agents: do so now, then re-read the skill). "
           "Set PMDOCS_SKILL_CHECK=0 to silence this.\n";

    return out.str();
  } catch (const std::exception&) {
    return {};
  }
}

CommandResult run_routes_install(const InstallRoutesOptions& options) {
  try {
    const auto planned_files = collect_asset_route_files(options);

    if (!options.force) {
      const auto conflicts = find_conflicts(planned_files);

      if (!conflicts.empty()) {
        return {
          .exit_code = 1,
          .stderr_text = format_route_conflicts(conflicts),
        };
      }
    }

    if (options.dry_run) {
      return make_stdout(format_routes_plan(options, planned_files));
    }

    if (const auto error = write_planned_files(planned_files, options.force)) {
      return {
        .exit_code = 1,
        .stderr_text = *error + "\n",
      };
    }

    return make_stdout(format_routes_plan(options, planned_files));
  } catch (const std::exception& error) {
    return {
      .exit_code = 1,
      .stderr_text = std::string{error.what()} + "\n",
    };
  }
}

CommandResult run(std::vector<std::string_view> args) {
  if (args.empty()) {
    return make_stdout(root_help_text());
  }

  InstallSkillOptions install_options;
  KeygenOptions keygen_options;
  DocsCommandOptions validate_options;
  DocsCommandOptions manifest_options;
  PlanCommandOptions plan_options;
  PushCommandOptions push_options;
  DocsOptionsRefs validate_options_refs;
  DocsOptionsRefs manifest_options_refs;
  DocsOptionsRefs plan_options_refs;
  DocsOptionsRefs push_options_refs;
  InstallOptionsRefs install_skill_options_refs;
  InstallOptionsRefs legacy_skill_install_options_refs;
  InstallRoutesOptions install_routes_options;
  InstallRoutesOptionsRefs install_routes_options_refs;
  bool doctor_requested = false;
  bool install_routes_requested = false;
  bool keygen_requested = false;
  bool manifest_requested = false;
  bool plan_requested = false;
  bool push_requested = false;
  bool skill_update_requested = false;
  bool validate_requested = false;

  CLI::App app{"Native CLI for Payload Markdown Docs.", "pmdocs"};
  app.set_help_flag("-h,--help", "Show this help.");
  app.set_version_flag("-V,--version", std::string{"pmdocs "} + std::string{kVersion});
  app.footer("The native pmdocs binary is the supported Payload Markdown Docs operator CLI.");

  auto* doctor = app.add_subcommand("doctor", "Show native CLI diagnostics.");
  doctor->callback([&doctor_requested]() {
    doctor_requested = true;
  });

  const auto add_install_skill_options = [](CLI::App* command, InstallSkillOptions& options) {
    InstallOptionsRefs refs;
    refs.agent = command->add_option("--agent", options.agent, "Agent target: codex or claude.");
    refs.codex = command->add_flag("--codex", options.codex, "Install the Codex skill pack.");
    refs.claude = command->add_flag("--claude", options.claude, "Install the Claude skill pack.");
    refs.out = command->add_option("--out", options.out_dir, "Output directory.");
    command->add_option("--docs-root", options.docs_root, "Docs root to render into installed guidance.")
      ->default_val(options.docs_root);
    command->add_option("--package-manager", options.package_manager, "Package manager to render into installed guidance.")
      ->default_val(options.package_manager);
    command->add_flag("--force", options.force, "Overwrite existing skill files.");
    command->add_flag("--dry-run", options.dry_run, "Print planned writes without changing files.");

    return refs;
  };

  auto* install = app.add_subcommand("install", "Install local AI-agent guidance or Next route files for docs assets.");
  auto* install_skill = install->add_subcommand("skill", "Install bundled AI-agent skill guidance into the current project.");
  install_skill_options_refs = add_install_skill_options(install_skill, install_options);
  auto* install_routes = install->add_subcommand("routes", "Install public Next asset route files.");
  install_routes_options_refs.payload_app = install_routes->add_option("--payload-app,--app", install_routes_options.payload_app_dir, "Payload app route group.");
  install_routes->add_flag("--force", install_routes_options.force, "Overwrite existing route files.");
  install_routes->add_flag("--dry-run", install_routes_options.dry_run, "Print planned writes without changing files.");
  install_routes->callback([&install_routes_requested]() {
    install_routes_requested = true;
  });

  auto* skill = app.add_subcommand("skill", "Manage local AI-agent skill guidance.");
  auto* skill_install = skill->add_subcommand("install", "Install bundled Codex skill guidance into the current project.");
  legacy_skill_install_options_refs = add_install_skill_options(skill_install, install_options);

  SkillCheckOptions skill_check_options;
  const auto add_skill_check_options = [](CLI::App* command, SkillCheckOptions& options) {
    command->add_option("--agent", options.agent, "Agent: codex or claude. Defaults to every installed one.")
      ->check(CLI::IsMember({"codex", "claude"}));
    command->add_option("--out", options.out_dir, "payload-markdown-docs skill directory, when installed with --out.");
  };

  auto* skill_check = skill->add_subcommand("check", "Report whether the installed skills are current.");
  add_skill_check_options(skill_check, skill_check_options);
  skill_check->add_flag("--json", skill_check_options.json, "Print JSON output.");

  auto* skill_update = skill->add_subcommand("update", "Update installed skills to the current versions.");
  add_skill_check_options(skill_update, skill_check_options);
  skill_update->add_option("--docs-root", skill_check_options.docs_root, "Docs root to render. Defaults to the installed value.");
  skill_update->add_option("--package-manager", skill_check_options.package_manager, "Package manager to render. Defaults to the installed value.")
    ->check(CLI::IsMember({"bun", "npm", "pnpm", "yarn"}));
  skill_update->add_flag("--force", skill_check_options.force, "Also replace skills edited since they were installed.");
  skill_update->add_flag("--dry-run", skill_check_options.dry_run, "Print what would be updated without changing files.");
  skill_update->callback([&skill_update_requested]() {
    skill_update_requested = true;
  });

  const auto add_docs_options = [](CLI::App* command, DocsCommandOptions& options) {
    DocsOptionsRefs refs;
    refs.docs_root = command->add_option("docs-root", options.docs_root, "Docs root path.");
    command->add_option("--docs", options.docs_flag, "Docs source root.");
    refs.skills = command->add_option("--skills", options.skills_root, "Skills source root.")
      ->default_val(options.skills_root.string());
    refs.llms = command->add_option("--llms", options.llms_path, "llms.txt path.")
      ->default_val(options.llms_path.string());
    refs.llms_full = command->add_option("--llms-full", options.llms_full_path, "llms-full.txt path.")
      ->default_val(options.llms_full_path.string());
    command->add_flag("--no-docs", options.no_docs, "Exclude Markdown docs records.");
    command->add_flag("--no-skills", options.no_skills, "Exclude skill artifacts.");
    command->add_flag("--no-llms", options.no_llms, "Exclude llms.txt.");
    command->add_flag("--no-llms-full", options.no_llms_full, "Exclude llms-full.txt.");
    command->add_flag("--skip-hidden", options.skip_hidden, "Skip hidden files and directories (names starting with a dot).");
    command->add_option("--source", options.source_id, "Docs set/source id.");
    if (command->get_name() == "validate" || command->get_name() == "plan") {
      command->add_option("--route-base", options.route_base, "Docs route base used for local route derivation.");
      command->add_option("--asset-route-base", options.asset_route_base, "Asset route base used for local asset routes.");
    }
    command->add_option("--repository", options.repository, "Source repository metadata.");
    command->add_option("--branch", options.branch, "Source branch metadata.");
    command->add_option("--commit", options.commit, "Source commit metadata.");
    command->add_option("--max-files", options.max_files, "Maximum docs file count and asset count.");
    command->add_option("--max-file-bytes", options.max_file_bytes, "Maximum size of a single docs file or asset.");
    command->add_option("--max-total-bytes", options.max_total_bytes, "Maximum total bytes of docs and asset contents.");
    command->add_option("--max-body-bytes", options.max_body_bytes, "Maximum serialized sync request body bytes (server maxBodyBytes).");
    command->add_flag("--json", options.print_json, "Print JSON output.");
    command->add_flag("--pretty", options.pretty, "Pretty-print JSON output.");
    return refs;
  };

  auto* validate = app.add_subcommand("validate", "Validate a local Markdown docs directory.");
  validate_options_refs = add_docs_options(validate, validate_options);
  validate->callback([&validate_requested]() {
    validate_requested = true;
  });

  auto* manifest = app.add_subcommand("manifest", "Print a JSON docs manifest.");
  manifest_options_refs = add_docs_options(manifest, manifest_options);
  manifest->callback([&manifest_requested]() {
    manifest_requested = true;
  });

  // The sync endpoint, its credentials and the server-side checks (push, and plan --endpoint).
  const auto add_endpoint_options = [](CLI::App* command, SyncEndpointOptions& options) {
    command->add_option("--endpoint", options.endpoint, "Full Payload sync endpoint URL.");
    command->add_flag("--allow-insecure-http", options.allow_insecure_http, "Allow a plain http:// endpoint on a non-loopback host.");
    command->add_option("--key-id", options.key_id, "Server-configured Ed25519 key id.");
    command->add_option("--private-key-file", options.private_key_file, "Private key file.");
    command->add_option("--private-key-env", options.private_key_env, "Private key environment variable.");
    command->add_flag("--github-oidc", options.github_oidc, "Use GitHub Actions OIDC bearer auth instead of Ed25519.");
    command->add_option("--oidc-token-env", options.oidc_token_env, "Environment variable containing an already-fetched OIDC token.");
    command->add_flag("--strict", options.strict, "Fail on warning-or-worse Markdown diagnostics or broken links.");
    command->add_flag("--full-check", options.full_check, "Have the server check every page, not only changed ones.");
  };

  auto* plan = app.add_subcommand("plan", "Build a dry sync plan against optional existing docs records.");
  plan_options_refs = add_docs_options(plan, plan_options);
  plan->add_option("--existing", plan_options.existing_path, "JSON array of existing docs records.");
  plan->add_option("--existing-assets", plan_options.existing_assets_path, "JSON array of existing asset records.");
  plan->add_flag("--publish", plan_options.publish, "Plan published output (like push --publish).");
  plan->add_option("--delete-behavior", plan_options.delete_behavior, "archive, delete, draft, or ignore.");
  add_endpoint_options(plan, plan_options);
  plan->callback([&plan_requested]() {
    plan_requested = true;
  });

  auto* push = app.add_subcommand("push", "Sign and upload a docs package manifest to a Payload sync endpoint.");
  push_options_refs = add_docs_options(push, push_options);
  add_endpoint_options(push, push_options);
  push->add_flag("--dry-run", push_options.dry_run, "Submit a dry-run request.");
  push->add_flag("--strict-routes", push_options.strict_routes, "Fail when public asset route files are missing.");
  push->add_flag("--publish", push_options.publish, "Request published output.");
  push->add_option("--delete-behavior", push_options.delete_behavior, "archive, delete, draft, or ignore.");
  push->callback([&push_requested]() {
    push_requested = true;
  });

  auto* keygen = app.add_subcommand("keygen", "Generate Ed25519 keys for signed sync.");
  keygen->add_option("--format", keygen_options.format, "pem or base64.")
    ->default_val(keygen_options.format);
  keygen->add_option("--out", keygen_options.out_dir, "Output directory.");
  keygen->add_flag("--force", keygen_options.force, "Overwrite existing key files.");
  keygen->callback([&keygen_requested]() {
    keygen_requested = true;
  });

  facts::FactsCommandOptions facts_options;
  bool facts_requested = false;
  facts::add_facts_commands(app, facts_options, facts_requested);

  auto parse_args = to_argv_buffer(args);

  try {
    app.parse(static_cast<int>(parse_args.argv.size()), parse_args.argv.data());
  } catch (const CLI::CallForHelp&) {
    if (args.size() >= 3 && args[0] == "install" && args[1] == "skill") {
      return make_stdout(skill_install_help_text());
    }

    if (args.size() >= 3 && args[0] == "install" && args[1] == "routes") {
      return make_stdout(install_routes_help_text());
    }

    if (args.size() >= 3 && args[0] == "skill" && args[1] == "install") {
      return make_stdout(skill_install_help_text());
    }

    if (args.size() >= 2 && args[0] == "install") {
      std::ostringstream out;
      out << "pmdocs install\n\n";
      out << "Usage:\n";
      out << "  pmdocs install skill --agent codex [options]\n";
      out << "  pmdocs install skill --agent claude [options]\n";
      out << "  pmdocs install routes [options]\n\n";
      out << "Commands:\n";
      out << "  skill    Install bundled AI-agent skill guidance into the current project.\n";
      out << "  routes   Install public Next asset route files.\n";

      return make_stdout(out.str());
    }

    if (args.size() >= 2 && args[0] == "doctor") {
      return make_stdout(doctor_help_text());
    }

    if (args.size() >= 2 && args[0] == "keygen") {
      return make_stdout(keygen_help_text());
    }

    if (args.size() >= 2 && args[0] == "facts") {
      return make_stdout(facts::facts_help_text(args.size() >= 3 && !args[1].starts_with("-") ? args[1] : std::string_view{}));
    }

    if (args.size() >= 2 && args[0] == "push") {
      return make_stdout(push_command_help_text());
    }

    if (args.size() >= 2 && (args[0] == "validate" || args[0] == "manifest" || args[0] == "plan")) {
      return make_stdout(docs_command_help_text(args[0]));
    }

    if (args.size() >= 2 && args[0] == "skill") {
      std::ostringstream out;
      out << "pmdocs skill\n\n";
      out << "Usage:\n";
      out << "  pmdocs skill install [options]\n";
      out << "  pmdocs skill check [--agent codex|claude] [--json]\n";
      out << "  pmdocs skill update [--agent codex|claude] [--force] [--dry-run]\n\n";
      out << "Commands:\n";
      out << "  install   Alias for pmdocs install skill. Defaults to Codex for compatibility.\n";
      out << "  check     Report whether the installed payload-markdown-docs and payload-markdown\n";
      out << "            skills are current (exit 1 when stale, missing or edited).\n";
      out << "  update    Replace outdated installed skills, keeping their --docs-root and\n";
      out << "            --package-manager. Edited skills need --force.\n\n";
      out << "validate and plan print a notice on stderr when the installed skill is stale\n";
      out << "(PMDOCS_SKILL_CHECK=0 silences it).\n";

      return make_stdout(out.str());
    }

    return make_stdout(root_help_text());
  } catch (const CLI::CallForVersion& error) {
    std::ostringstream out;
    std::ostringstream err;
    const auto exit_code = app.exit(error, out, err);

    return {
      .exit_code = exit_code,
      .stdout_text = out.str(),
      .stderr_text = err.str(),
    };
  } catch (const CLI::ParseError& error) {
    std::ostringstream out;
    std::ostringstream err;
    const auto exit_code = app.exit(error, out, err);

    return {
      .exit_code = exit_code,
      .stdout_text = out.str(),
      .stderr_text = err.str(),
    };
  }

  const auto normalize_install_options = [](
    InstallSkillOptions& options,
    const InstallOptionsRefs& refs,
    InstallCommandShape shape
  ) -> std::optional<CommandResult> {
    std::vector<std::string> requested_agents;

    if (refs.agent != nullptr && refs.agent->count() > 0) {
      if (!is_supported_agent(options.agent)) {
        return CommandResult{
          .exit_code = 1,
          .stderr_text = "--agent must be codex or claude.\n",
        };
      }

      requested_agents.push_back(options.agent);
    }

    if (options.codex) {
      requested_agents.push_back("codex");
    }
    if (options.claude) {
      requested_agents.push_back("claude");
    }

    std::ranges::sort(requested_agents);
    requested_agents.erase(std::unique(requested_agents.begin(), requested_agents.end()), requested_agents.end());

    if (requested_agents.empty()) {
      if (shape == InstallCommandShape::InstallSkillSubcommand) {
        return CommandResult{
          .exit_code = 1,
          .stderr_text = "Install skill requires --codex, --claude, or --agent codex|claude.\n",
        };
      }

      options.agent = "codex";
    } else if (requested_agents.size() > 1) {
      return CommandResult{
        .exit_code = 1,
        .stderr_text = "Install skill accepts one agent target at a time.\n",
      };
    } else {
      options.agent = requested_agents.front();
    }

    if (!is_supported_agent(options.agent)) {
      return CommandResult{
        .exit_code = 1,
        .stderr_text = "--agent must be codex or claude.\n",
      };
    }

    if (options.package_manager != "bun"
        && options.package_manager != "npm"
        && options.package_manager != "pnpm"
        && options.package_manager != "yarn") {
      return CommandResult{
        .exit_code = 1,
        .stderr_text = "--package-manager must be pnpm, npm, yarn, or bun.\n",
      };
    }

    if (refs.out == nullptr || refs.out->count() == 0) {
      options.out_dir = default_project_skill_dir_for_agent(options.agent);
    }

    return std::nullopt;
  };

  const auto normalize_install_routes_options = [](
    InstallRoutesOptions& options,
    const InstallRoutesOptionsRefs& refs
  ) -> std::optional<CommandResult> {
    std::error_code error;

    if (refs.payload_app == nullptr || refs.payload_app->count() == 0) {
      if (const auto detected = detect_payload_app_dir()) {
        options.payload_app_dir = *detected;
      } else {
        return CommandResult{
          .exit_code = 1,
          .stderr_text = "Could not find a Payload app route group. Pass --payload-app \"src/app/(payload)\" or --payload-app \"app/(payload)\".\n",
        };
      }
    }

    if (!std::filesystem::is_directory(options.payload_app_dir, error)) {
      return CommandResult{
        .exit_code = 1,
        .stderr_text = "Payload app route group does not exist: " + options.payload_app_dir.string() + "\n",
      };
    }

    return std::nullopt;
  };

  const auto finalize_docs_options = [](DocsCommandOptions& options, const DocsOptionsRefs& refs) {
    options.docs_root_explicit = refs.docs_root != nullptr && refs.docs_root->count() > 0;
    options.include_docs = !options.no_docs;
    options.include_llms = !options.no_llms;
    options.include_llms_full = !options.no_llms_full;
    options.include_skills = !options.no_skills;
    options.llms_path_explicit = refs.llms != nullptr && refs.llms->count() > 0;
    options.llms_full_path_explicit = refs.llms_full != nullptr && refs.llms_full->count() > 0;
    options.skills_root_explicit = refs.skills != nullptr && refs.skills->count() > 0;
  };

  if (validate_requested) {
    finalize_docs_options(validate_options, validate_options_refs);
  }
  if (manifest_requested) {
    finalize_docs_options(manifest_options, manifest_options_refs);
  }
  if (plan_requested) {
    finalize_docs_options(plan_options, plan_options_refs);
  }
  if (push_requested) {
    finalize_docs_options(push_options, push_options_refs);
  }

  if (doctor_requested) {
    return doctor_result();
  }

  if (facts_requested) {
    return facts::run_facts_command(facts_options);
  }

  if (args[0] == "facts") {
    return make_stdout(facts::facts_help_text({}));
  }

  if (install_routes_requested) {
    if (auto error = normalize_install_routes_options(install_routes_options, install_routes_options_refs)) {
      return *error;
    }

    return run_routes_install(install_routes_options);
  }

  if (install_skill->parsed()) {
    if (auto error = normalize_install_options(install_options, install_skill_options_refs, InstallCommandShape::InstallSkillSubcommand)) {
      return *error;
    }

    return run_skill_install(install_options);
  }

  if (skill_install->parsed()) {
    if (auto error = normalize_install_options(install_options, legacy_skill_install_options_refs, InstallCommandShape::LegacySkillInstall)) {
      return *error;
    }

    return run_skill_install(install_options);
  }

  if (keygen_requested) {
    return run_keygen_command(keygen_options);
  }

  if (skill_check->parsed()) {
    return run_skill_check(skill_check_options);
  }

  if (skill_update_requested) {
    return run_skill_update(skill_check_options);
  }

  // The stale-skill gate: agents run validate and plan constantly, so these are
  // where an outdated installed skill gets noticed.
  const auto with_skill_notice = [](CommandResult result) {
    result.stderr_text += stale_skill_notice();
    return result;
  };

  if (validate_requested) {
    return with_skill_notice(run_validate_command(validate_options));
  }

  if (manifest_requested) {
    return run_manifest_command(manifest_options);
  }

  if (plan_requested) {
    return with_skill_notice(run_plan_command(plan_options));
  }

  if (push_requested) {
    return run_push_command(push_options);
  }

  return make_stdout(root_help_text());
}

} // namespace pmdocs
