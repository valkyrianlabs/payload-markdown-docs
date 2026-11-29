#include "pmdocs/docs.hpp"
#include "pmdocs/contract.hpp"

#include "pmdocs_config.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <openssl/bio.h>
#include <openssl/buffer.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pmdocs {
namespace {

using json = nlohmann::ordered_json;

constexpr std::string_view kMissingAssetRoutesWarning =
  "Assets were included in the manifest, but public asset route files were not found.\n"
  "Run:\n"
  "pmdocs install routes --payload-app \"src/app/(payload)\"\n"
  "Without these route files, public /llms.txt and /skills routes will 404 outside /api.\n";

struct BioDeleter {
  void operator()(BIO* bio) const {
    BIO_free(bio);
  }
};

struct EvpPkeyDeleter {
  void operator()(EVP_PKEY* key) const {
    EVP_PKEY_free(key);
  }
};

struct EvpPkeyCtxDeleter {
  void operator()(EVP_PKEY_CTX* context) const {
    EVP_PKEY_CTX_free(context);
  }
};

struct EvpMdCtxDeleter {
  void operator()(EVP_MD_CTX* context) const {
    EVP_MD_CTX_free(context);
  }
};

struct Pkcs8Deleter {
  void operator()(PKCS8_PRIV_KEY_INFO* info) const {
    PKCS8_PRIV_KEY_INFO_free(info);
  }
};

struct CurlSlistDeleter {
  void operator()(curl_slist* list) const {
    curl_slist_free_all(list);
  }
};

struct CurlUrlDeleter {
  void operator()(CURLU* url) const {
    curl_url_cleanup(url);
  }
};

using BioPtr = std::unique_ptr<BIO, BioDeleter>;
using EvpPkeyPtr = std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>;
using EvpPkeyCtxPtr = std::unique_ptr<EVP_PKEY_CTX, EvpPkeyCtxDeleter>;
using EvpMdCtxPtr = std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter>;
using Pkcs8Ptr = std::unique_ptr<PKCS8_PRIV_KEY_INFO, Pkcs8Deleter>;
using CurlSlistPtr = std::unique_ptr<curl_slist, CurlSlistDeleter>;
using CurlUrlPtr = std::unique_ptr<CURLU, CurlUrlDeleter>;

void ensure_curl_initialized() {
  static const bool initialized = []() {
    const auto code = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (code != CURLE_OK) {
      throw std::runtime_error{"Could not initialize HTTP client."};
    }
    std::atexit(curl_global_cleanup);
    return true;
  }();

  (void)initialized;
}

using contract::Frontmatter;
using contract::Issue;
using contract::ParsedFrontmatter;
using contract::ValidatedAsset;
using contract::ValidatedFile;
using contract::ValidationResult;

struct WalkedDocsFile {
  std::string content;
  std::string path;
};

struct PackageAsset {
  std::string content;
  std::string content_type;
  std::string kind;
  std::string path;
  std::optional<std::string> route;
};

struct PublishPackageSummary {
  std::size_t assets = 0;
  std::size_t docs = 0;
  std::string llms = "missing";
  std::string llms_full = "missing";
  std::size_t skills = 0;
  // <docs root>/stack.toml: "present", "missing" or "invalid".
  std::string stack_toml = "missing";
};

struct PublishPackage {
  std::vector<PackageAsset> assets;
  std::vector<WalkedDocsFile> files;
  // The manifest `project` from stack.toml; absent when there is no (valid) file.
  std::optional<json> project;
  // Walk-level problems (invalid encoding) and notes (skipped, hidden paths).
  std::vector<Issue> issues;
  std::vector<Issue> warnings;
  PublishPackageSummary summary;
};

struct ExistingRecord {
  std::optional<bool> archived;
  std::string route;
  std::optional<std::string> source_hash;
  std::string source_path;
  std::optional<std::string> status;
  std::optional<std::string> title;
};

struct PlannedChange {
  std::optional<ExistingRecord> current;
  std::optional<ValidatedFile> desired;
  std::string reason;
  std::string source_path;
};

struct Plan {
  std::vector<PlannedChange> archive;
  std::vector<PlannedChange> create;
  std::vector<PlannedChange> delete_items;
  std::vector<PlannedChange> draft;
  std::vector<PlannedChange> unchanged;
  std::vector<PlannedChange> update;
  std::vector<Issue> warnings;
};

struct ExistingAssetRecord {
  std::optional<bool> archived;
  std::string content_type;
  std::string kind;
  std::optional<std::string> route;
  std::optional<std::string> source_hash;
  std::string source_path;
};

struct PlannedAssetChange {
  std::optional<ExistingAssetRecord> current;
  std::optional<ValidatedAsset> desired;
  std::string reason;
  std::string source_path;
};

struct AssetPlan {
  std::vector<PlannedAssetChange> archive;
  std::vector<PlannedAssetChange> create;
  std::vector<PlannedAssetChange> delete_items;
  std::vector<PlannedAssetChange> unchanged;
  std::vector<PlannedAssetChange> update;
  std::vector<Issue> warnings;
};

struct HttpResponse {
  json body;
  bool has_json = false;
  bool ok = false;
  long status = 0;
  std::string text;
};

class OpenSshBufferReader {
public:
  explicit OpenSshBufferReader(std::vector<unsigned char> bytes)
    : bytes_{std::move(bytes)}
  {}

  explicit OpenSshBufferReader(std::string bytes)
    : bytes_{bytes.begin(), bytes.end()}
  {}

  std::vector<unsigned char> read_bytes(std::size_t length) {
    if (bytes_.size() - offset_ < length) {
      throw std::runtime_error{"OpenSSH key data is truncated."};
    }

    std::vector<unsigned char> out(bytes_.begin() + static_cast<std::ptrdiff_t>(offset_), bytes_.begin() + static_cast<std::ptrdiff_t>(offset_ + length));
    offset_ += length;
    return out;
  }

  std::string read_string() {
    const auto length = read_u32();
    const auto bytes = read_bytes(length);
    return std::string{bytes.begin(), bytes.end()};
  }

  std::uint32_t read_u32() {
    if (bytes_.size() - offset_ < 4) {
      throw std::runtime_error{"OpenSSH key data is truncated."};
    }

    const auto value =
      (static_cast<std::uint32_t>(bytes_[offset_]) << 24U)
      | (static_cast<std::uint32_t>(bytes_[offset_ + 1]) << 16U)
      | (static_cast<std::uint32_t>(bytes_[offset_ + 2]) << 8U)
      | static_cast<std::uint32_t>(bytes_[offset_ + 3]);
    offset_ += 4;
    return value;
  }

private:
  std::vector<unsigned char> bytes_;
  std::size_t offset_ = 0;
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

// Writes a secret file that is never visible with a wider mode than 0600 (CLI-10):
// mkstemp creates the temporary file 0600 (O_EXCL), and rename() replaces the
// target atomically, including an existing --force target with a wider mode.
void write_private_file(const std::filesystem::path& path, std::string_view content) {
  auto temp_path = (path.parent_path() / ("." + path.filename().string() + ".tmp-XXXXXX")).string();
  const int fd = ::mkstemp(temp_path.data());

  if (fd < 0) {
    throw std::runtime_error{"Could not create private key file in " + path.parent_path().string() + ": " + std::strerror(errno)};
  }

  const auto cleanup = [&]() {
    ::close(fd);
    ::unlink(temp_path.c_str());
  };

  if (::fchmod(fd, 0600) != 0) {
    cleanup();
    throw std::runtime_error{"Could not restrict private key file permissions: " + std::string{std::strerror(errno)}};
  }

  std::size_t written = 0;

  while (written < content.size()) {
    const auto result = ::write(fd, content.data() + written, content.size() - written);

    if (result < 0) {
      if (errno == EINTR) {
        continue;
      }

      cleanup();
      throw std::runtime_error{"Could not write private key file: " + std::string{std::strerror(errno)}};
    }

    written += static_cast<std::size_t>(result);
  }

  if (::fsync(fd) != 0 || ::close(fd) != 0) {
    ::unlink(temp_path.c_str());
    throw std::runtime_error{"Could not finish writing private key file: " + std::string{std::strerror(errno)}};
  }

  if (::rename(temp_path.c_str(), path.c_str()) != 0) {
    const auto message = std::string{std::strerror(errno)};
    ::unlink(temp_path.c_str());
    throw std::runtime_error{"Could not write private key file " + path.string() + ": " + message};
  }
}

// Warns (does not refuse, so existing CI key files keep working) when a private
// key file is accessible by group or other users.
std::string private_key_permission_warning(const std::filesystem::path& path) {
  struct stat info {};

  if (::stat(path.c_str(), &info) != 0 || (info.st_mode & 077) == 0) {
    return {};
  }

  std::ostringstream mode;
  mode << std::oct << (info.st_mode & 0777);

  return "Warning: private key file " + path.string() + " is accessible by other users (mode 0" + mode.str()
    + "). Restrict it with: chmod 600 " + path.string() + "\n";
}

std::string trim(std::string_view value) {
  const auto first = value.find_first_not_of(" \t\r\n");

  if (first == std::string_view::npos) {
    return {};
  }

  const auto last = value.find_last_not_of(" \t\r\n");

  return std::string{value.substr(first, last - first + 1)};
}

std::string normalize_base64(std::string_view value) {
  std::string normalized;
  normalized.reserve(value.size());

  for (const auto ch : value) {
    if (!std::isspace(static_cast<unsigned char>(ch))) {
      normalized.push_back(ch);
    }
  }

  return normalized;
}

std::string base64_encode(const unsigned char* data, std::size_t size) {
  if (size > static_cast<std::size_t>(std::numeric_limits<int>::max() / 4 * 3)) {
    throw std::runtime_error{"Data is too large to base64 encode."};
  }

  std::string output(((size + 2) / 3) * 4, '\0');
  const auto written = EVP_EncodeBlock(
    reinterpret_cast<unsigned char*>(output.data()),
    data,
    static_cast<int>(size)
  );

  if (written < 0) {
    throw std::runtime_error{"Could not base64 encode data."};
  }

  output.resize(static_cast<std::size_t>(written));
  return output;
}

std::vector<unsigned char> base64_decode(std::string_view value) {
  const auto normalized = normalize_base64(value);

  if (normalized.empty() || normalized.size() % 4 != 0) {
    throw std::runtime_error{"Invalid base64 data."};
  }

  std::vector<unsigned char> output((normalized.size() / 4) * 3);
  const auto decoded = EVP_DecodeBlock(
    output.data(),
    reinterpret_cast<const unsigned char*>(normalized.data()),
    static_cast<int>(normalized.size())
  );

  if (decoded < 0) {
    throw std::runtime_error{"Invalid base64 data."};
  }

  auto padding = 0U;
  if (!normalized.empty() && normalized.back() == '=') {
    ++padding;
  }
  if (normalized.size() >= 2 && normalized[normalized.size() - 2] == '=') {
    ++padding;
  }

  output.resize(static_cast<std::size_t>(decoded) - padding);
  return output;
}

std::string bio_to_string(BIO* bio) {
  BUF_MEM* memory = nullptr;
  BIO_get_mem_ptr(bio, &memory);

  if (memory == nullptr || memory->data == nullptr) {
    return {};
  }

  return std::string{memory->data, memory->length};
}

std::string private_key_to_pem(EVP_PKEY* key) {
  BioPtr bio{BIO_new(BIO_s_mem())};
  if (!bio || PEM_write_bio_PrivateKey(bio.get(), key, nullptr, nullptr, 0, nullptr, nullptr) != 1) {
    throw std::runtime_error{"Could not encode private key PEM."};
  }

  return bio_to_string(bio.get());
}

std::string public_key_to_pem(EVP_PKEY* key) {
  BioPtr bio{BIO_new(BIO_s_mem())};
  if (!bio || PEM_write_bio_PUBKEY(bio.get(), key) != 1) {
    throw std::runtime_error{"Could not encode public key PEM."};
  }

  return bio_to_string(bio.get());
}

std::vector<unsigned char> private_key_to_pkcs8_der(EVP_PKEY* key) {
  Pkcs8Ptr info{EVP_PKEY2PKCS8(key)};
  if (!info) {
    throw std::runtime_error{"Could not convert private key to PKCS#8."};
  }

  const auto length = i2d_PKCS8_PRIV_KEY_INFO(info.get(), nullptr);
  if (length <= 0) {
    throw std::runtime_error{"Could not size private key DER."};
  }

  std::vector<unsigned char> der(static_cast<std::size_t>(length));
  auto* cursor = der.data();
  if (i2d_PKCS8_PRIV_KEY_INFO(info.get(), &cursor) != length) {
    throw std::runtime_error{"Could not encode private key DER."};
  }

  return der;
}

std::vector<unsigned char> public_key_to_spki_der(EVP_PKEY* key) {
  const auto length = i2d_PUBKEY(key, nullptr);
  if (length <= 0) {
    throw std::runtime_error{"Could not size public key DER."};
  }

  std::vector<unsigned char> der(static_cast<std::size_t>(length));
  auto* cursor = der.data();
  if (i2d_PUBKEY(key, &cursor) != length) {
    throw std::runtime_error{"Could not encode public key DER."};
  }

  return der;
}

EvpPkeyPtr generate_ed25519_evp_key() {
  EvpPkeyCtxPtr context{EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr)};
  if (!context || EVP_PKEY_keygen_init(context.get()) <= 0) {
    throw std::runtime_error{"Could not initialize Ed25519 key generation."};
  }

  EVP_PKEY* raw_key = nullptr;
  if (EVP_PKEY_keygen(context.get(), &raw_key) <= 0 || raw_key == nullptr) {
    throw std::runtime_error{"Could not generate Ed25519 key pair."};
  }

  return EvpPkeyPtr{raw_key};
}

void ensure_ed25519_private_key(EVP_PKEY* key) {
  if (key == nullptr || EVP_PKEY_base_id(key) != EVP_PKEY_ED25519) {
    throw std::runtime_error{
      "Private key must be an Ed25519 PKCS#8 PEM key, base64 PKCS#8 DER key, or unencrypted OpenSSH Ed25519 private key."
    };
  }
}

EvpPkeyPtr read_pem_private_key(const std::string& private_key) {
  BioPtr bio{BIO_new_mem_buf(private_key.data(), static_cast<int>(private_key.size()))};
  if (!bio) {
    throw std::runtime_error{"Could not read private key."};
  }

  EVP_PKEY* raw_key = PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr);
  EvpPkeyPtr key{raw_key};
  ensure_ed25519_private_key(key.get());
  return key;
}

EvpPkeyPtr read_der_private_key(const std::vector<unsigned char>& der) {
  const unsigned char* cursor = der.data();
  EVP_PKEY* raw_key = d2i_AutoPrivateKey(nullptr, &cursor, static_cast<long>(der.size()));
  EvpPkeyPtr key{raw_key};
  ensure_ed25519_private_key(key.get());
  return key;
}

std::string extract_pem_body(const std::string& input, std::string_view begin_marker, std::string_view end_marker) {
  const auto begin = input.find(begin_marker);
  const auto end = input.find(end_marker);

  if (begin == std::string::npos || end == std::string::npos || end <= begin) {
    throw std::runtime_error{"OpenSSH private key PEM is invalid."};
  }

  return input.substr(begin + begin_marker.size(), end - (begin + begin_marker.size()));
}

EvpPkeyPtr read_openssh_private_key(const std::string& private_key) {
  static constexpr std::string_view begin_marker = "-----BEGIN OPENSSH PRIVATE KEY-----";
  static constexpr std::string_view end_marker = "-----END OPENSSH PRIVATE KEY-----";
  const auto data = base64_decode(extract_pem_body(private_key, begin_marker, end_marker));
  const std::string magic{"openssh-key-v1\0", 15};

  if (data.size() < magic.size() || std::string{data.begin(), data.begin() + static_cast<std::ptrdiff_t>(magic.size())} != magic) {
    throw std::runtime_error{"OpenSSH private key magic header is invalid."};
  }

  std::vector<unsigned char> remainder(data.begin() + static_cast<std::ptrdiff_t>(magic.size()), data.end());
  OpenSshBufferReader reader{std::move(remainder)};
  const auto cipher_name = reader.read_string();
  const auto kdf_name = reader.read_string();
  reader.read_string();

  if (cipher_name != "none" || kdf_name != "none") {
    throw std::runtime_error{
      "Encrypted OpenSSH private keys are not supported. Use `pmdocs keygen --out .docs-sync` or provide an unencrypted PKCS#8 PEM Ed25519 private key."
    };
  }

  if (reader.read_u32() != 1U) {
    throw std::runtime_error{"OpenSSH private key must contain exactly one key."};
  }

  reader.read_string();
  OpenSshBufferReader private_reader{reader.read_string()};
  const auto check = private_reader.read_u32();
  const auto repeated_check = private_reader.read_u32();

  if (check != repeated_check) {
    throw std::runtime_error{"OpenSSH private key check values do not match."};
  }

  if (private_reader.read_string() != "ssh-ed25519") {
    throw std::runtime_error{"Only Ed25519 private keys are supported for docs sync signing."};
  }

  const auto public_key = private_reader.read_string();
  const auto private_bytes_string = private_reader.read_string();
  const std::vector<unsigned char> private_bytes(private_bytes_string.begin(), private_bytes_string.end());

  if (public_key.size() != 32 || private_bytes.size() != 64) {
    throw std::runtime_error{"OpenSSH Ed25519 private key payload is invalid."};
  }

  const std::vector<unsigned char> public_bytes(public_key.begin(), public_key.end());
  if (!std::equal(public_bytes.begin(), public_bytes.end(), private_bytes.begin() + 32)) {
    throw std::runtime_error{"OpenSSH Ed25519 private/public key data does not match."};
  }

  EVP_PKEY* raw_key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, private_bytes.data(), 32);
  EvpPkeyPtr key{raw_key};
  ensure_ed25519_private_key(key.get());
  return key;
}

EvpPkeyPtr read_ed25519_private_key(const std::string& private_key) {
  const auto trimmed = trim(private_key);

  try {
    if (trimmed.find("BEGIN OPENSSH PRIVATE KEY") != std::string::npos) {
      return read_openssh_private_key(trimmed);
    }

    if (trimmed.find("BEGIN") != std::string::npos) {
      return read_pem_private_key(trimmed);
    }

    return read_der_private_key(base64_decode(trimmed));
  } catch (const std::runtime_error& error) {
    const std::string message = error.what();
    if (message.find("Private key must be an Ed25519") != std::string::npos
        || message.find("OpenSSH") != std::string::npos
        || message.find("Only Ed25519") != std::string::npos
        || message.find("Encrypted OpenSSH") != std::string::npos) {
      throw;
    }

    throw std::runtime_error{
      "Private key must be an Ed25519 PKCS#8 PEM key, base64 PKCS#8 DER key, or unencrypted OpenSSH Ed25519 private key."
    };
  }
}

std::string sign_ed25519_base64(EVP_PKEY* key, std::string_view content) {
  EvpMdCtxPtr context{EVP_MD_CTX_new()};
  if (!context || EVP_DigestSignInit(context.get(), nullptr, nullptr, nullptr, key) <= 0) {
    throw std::runtime_error{"Could not initialize Ed25519 signing."};
  }

  std::size_t signature_size = 0;
  if (EVP_DigestSign(context.get(), nullptr, &signature_size, reinterpret_cast<const unsigned char*>(content.data()), content.size()) <= 0) {
    throw std::runtime_error{"Could not size Ed25519 signature."};
  }

  std::vector<unsigned char> signature(signature_size);
  if (EVP_DigestSign(context.get(), signature.data(), &signature_size, reinterpret_cast<const unsigned char*>(content.data()), content.size()) <= 0) {
    throw std::runtime_error{"Could not sign request."};
  }

  signature.resize(signature_size);
  return base64_encode(signature.data(), signature.size());
}

std::string random_uuid_v4() {
  std::array<unsigned char, 16> bytes = {};
  if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) {
    throw std::runtime_error{"Could not generate request nonce."};
  }

  bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0fU) | 0x40U);
  bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3fU) | 0x80U);

  std::ostringstream out;
  out << std::hex << std::setfill('0');
  for (std::size_t index = 0; index < bytes.size(); ++index) {
    if (index == 4 || index == 6 || index == 8 || index == 10) {
      out << '-';
    }
    out << std::setw(2) << static_cast<int>(bytes[index]);
  }

  return out.str();
}

std::string current_iso_timestamp() {
  const auto now = std::chrono::system_clock::now();
  const auto seconds = std::chrono::time_point_cast<std::chrono::seconds>(now);
  const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(now - seconds).count();
  const auto time = std::chrono::system_clock::to_time_t(seconds);
  std::tm utc = {};

#if defined(_WIN32)
  gmtime_s(&utc, &time);
#else
  gmtime_r(&time, &utc);
#endif

  std::ostringstream out;
  out << std::put_time(&utc, "%Y-%m-%dT%H:%M:%S");
  out << '.' << std::setw(3) << std::setfill('0') << millis << 'Z';
  return out.str();
}

std::string normalize_canonical_path(std::string path) {
  path = trim(path);
  path = "/" + path;

  std::string normalized;
  normalized.reserve(path.size());
  bool previous_slash = false;

  for (const auto ch : path) {
    if (ch == '/') {
      if (!previous_slash) {
        normalized.push_back(ch);
      }
      previous_slash = true;
      continue;
    }

    previous_slash = false;
    normalized.push_back(ch);
  }

  while (normalized.size() > 1 && normalized.back() == '/') {
    normalized.pop_back();
  }

  return normalized.empty() ? "/" : normalized;
}

std::string curl_error_message(CURLUcode code) {
  return curl_url_strerror(code);
}

std::string get_endpoint_path(const std::string& endpoint) {
  ensure_curl_initialized();
  CurlUrlPtr url{curl_url()};
  if (!url) {
    throw std::runtime_error{"Could not initialize URL parser."};
  }

  if (const auto code = curl_url_set(url.get(), CURLUPART_URL, endpoint.c_str(), 0); code != CURLUE_OK) {
    throw std::runtime_error{"--endpoint must be a valid full http:// or https:// URL."};
  }

  char* path = nullptr;
  const auto code = curl_url_get(url.get(), CURLUPART_PATH, &path, 0);
  if (code != CURLUE_OK || path == nullptr) {
    if (path != nullptr) {
      curl_free(path);
    }
    return "/";
  }

  std::string output = path;
  curl_free(path);
  return output.empty() ? "/" : output;
}

std::string validate_endpoint_url(const std::string& endpoint) {
  ensure_curl_initialized();
  CurlUrlPtr url{curl_url()};
  if (!url) {
    throw std::runtime_error{"Could not initialize URL parser."};
  }

  if (const auto code = curl_url_set(url.get(), CURLUPART_URL, endpoint.c_str(), 0); code != CURLUE_OK) {
    throw std::runtime_error{"--endpoint must be a valid full http:// or https:// URL."};
  }

  char* scheme = nullptr;
  if (const auto code = curl_url_get(url.get(), CURLUPART_SCHEME, &scheme, 0); code != CURLUE_OK || scheme == nullptr) {
    if (scheme != nullptr) {
      curl_free(scheme);
    }
    throw std::runtime_error{"--endpoint must be a full http:// or https:// URL."};
  }

  const std::string scheme_value = scheme;
  curl_free(scheme);
  if (scheme_value != "http" && scheme_value != "https") {
    throw std::runtime_error{"--endpoint must be a full http:// or https:// URL."};
  }

  char* host = nullptr;
  if (const auto code = curl_url_get(url.get(), CURLUPART_HOST, &host, 0); code != CURLUE_OK || host == nullptr || std::string{host}.empty()) {
    if (host != nullptr) {
      curl_free(host);
    }
    throw std::runtime_error{"--endpoint must be a full http:// or https:// URL."};
  }
  curl_free(host);

  char* normalized = nullptr;
  if (const auto code = curl_url_get(url.get(), CURLUPART_URL, &normalized, 0); code != CURLUE_OK || normalized == nullptr) {
    if (normalized != nullptr) {
      curl_free(normalized);
    }
    throw std::runtime_error{"Could not normalize endpoint URL: " + curl_error_message(code)};
  }

  std::string output = normalized;
  curl_free(normalized);
  return output;
}

struct EndpointParts {
  std::string scheme;
  std::string host;
};

EndpointParts endpoint_parts(const std::string& endpoint) {
  ensure_curl_initialized();
  CurlUrlPtr url{curl_url()};
  if (!url || curl_url_set(url.get(), CURLUPART_URL, endpoint.c_str(), 0) != CURLUE_OK) {
    throw std::runtime_error{"--endpoint must be a valid full http:// or https:// URL."};
  }

  EndpointParts parts;
  for (const auto& [part, target] : {std::pair{CURLUPART_SCHEME, &parts.scheme}, std::pair{CURLUPART_HOST, &parts.host}}) {
    char* value = nullptr;
    if (curl_url_get(url.get(), part, &value, 0) == CURLUE_OK && value != nullptr) {
      *target = value;
    }
    if (value != nullptr) {
      curl_free(value);
    }
  }

  return parts;
}

bool is_loopback_host(std::string host) {
  std::ranges::transform(host, host.begin(), [](const unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });

  if (host == "localhost" || host == "[::1]" || host == "::1") {
    return true;
  }

  // 127.0.0.0/8 as an IPv4 literal only ("127.example.com" is a DNS name).
  int octets = 0;
  std::size_t index = 0;
  std::string first;

  while (index <= host.size()) {
    const auto dot = host.find('.', index);
    const auto part = host.substr(index, dot == std::string::npos ? std::string::npos : dot - index);

    if (part.empty() || part.size() > 3 || !std::ranges::all_of(part, [](const char ch) { return ch >= '0' && ch <= '9'; })
        || std::stoi(part) > 255) {
      return false;
    }

    if (octets == 0) {
      first = part;
    }

    ++octets;

    if (dot == std::string::npos) {
      break;
    }

    index = dot + 1;
  }

  return octets == 4 && first == "127";
}

// Credentials (an OIDC bearer token, or a signed manifest) must not cross the
// network in clear text: the bearer token is not bound to the body and can be
// replayed (CLI-9). Plain http:// is allowed only for loopback hosts or with
// an explicit --allow-insecure-http.
std::optional<std::string> insecure_endpoint_error(const std::string& endpoint, bool allow_insecure_http) {
  const auto parts = endpoint_parts(endpoint);

  if (parts.scheme != "http" || allow_insecure_http || is_loopback_host(parts.host)) {
    return std::nullopt;
  }

  return "Refusing to send docs sync credentials over plain http:// to " + parts.host
    + ". Use an https:// endpoint, or pass --allow-insecure-http for a trusted network.\n";
}

std::size_t append_curl_response(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
  auto* output = static_cast<std::string*>(userdata);
  output->append(ptr, size * nmemb);
  return size * nmemb;
}

HttpResponse parse_http_response(long status, std::string text) {
  HttpResponse response;
  response.ok = status >= 200 && status < 300;
  response.status = status;
  response.text = std::move(text);

  if (!trim(response.text).empty()) {
    try {
      response.body = json::parse(response.text);
      response.has_json = true;
    } catch (const json::parse_error&) {
      response.body = nullptr;
    }
  } else {
    response.body = nullptr;
  }

  return response;
}

HttpResponse curl_json_request(const std::string& method, const std::string& url, const std::map<std::string, std::string>& headers, const std::optional<std::string>& body = std::nullopt) {
  ensure_curl_initialized();
  CURL* curl = curl_easy_init();
  if (curl == nullptr) {
    throw std::runtime_error{"Could not initialize HTTP client."};
  }

  std::string response_text;
  curl_slist* raw_headers = nullptr;
  for (const auto& [name, value] : headers) {
    const auto header = name + ": " + value;
    auto* next_headers = curl_slist_append(raw_headers, header.c_str());
    if (next_headers == nullptr) {
      curl_slist_free_all(raw_headers);
      curl_easy_cleanup(curl);
      throw std::runtime_error{"Could not prepare HTTP headers."};
    }
    raw_headers = next_headers;
  }
  CurlSlistPtr header_list{raw_headers};

  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, append_curl_response);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_text);
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list.get());
  const auto user_agent = std::string{"pmdocs/"} + PMDOCS_VERSION;
  curl_easy_setopt(curl, CURLOPT_USERAGENT, user_agent.c_str());

  std::string request_body_storage;
  if (method == "POST") {
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    request_body_storage = body.value_or("");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request_body_storage.data());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(request_body_storage.size()));
  } else if (method == "GET") {
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
  } else {
    curl_easy_cleanup(curl);
    throw std::runtime_error{"Unsupported HTTP method: " + method};
  }

  const auto code = curl_easy_perform(curl);
  long status = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
  curl_easy_cleanup(curl);

  if (code != CURLE_OK) {
    throw std::runtime_error{"HTTP request failed: " + std::string{curl_easy_strerror(code)}};
  }

  return parse_http_response(status, std::move(response_text));
}

std::string trim_response_text(const std::string& text) {
  auto trimmed = trim(text);
  if (trimmed.size() <= 1000) {
    return trimmed;
  }

  return trimmed.substr(0, 1000) + "...";
}

// Server failure details. Current servers send `routeCollisions` and
// `conflicts` next to `error`; newer servers add `error.issues`. Accept each
// array under `error` or at the top level, and tolerate its absence.
const json* failure_array(const json& body, const char* key) {
  if (body.contains("error") && body["error"].is_object() && body["error"].contains(key) && body["error"][key].is_array()) {
    return &body["error"][key];
  }

  if (body.contains(key) && body[key].is_array()) {
    return &body[key];
  }

  return nullptr;
}

std::string json_text(const json& value, const char* key) {
  if (value.is_object() && value.contains(key) && value[key].is_string()) {
    return value[key].get<std::string>();
  }

  return {};
}

json failure_details_to_json(const HttpResponse& response) {
  json details = {
    {"code", nullptr},
    {"message", nullptr},
    {"issues", json::array()},
    {"routeCollisions", json::array()},
    {"conflicts", json::array()},
  };

  if (!response.has_json || !response.body.is_object()) {
    return details;
  }

  if (response.body.contains("error") && response.body["error"].is_object()) {
    if (const auto code = json_text(response.body["error"], "code"); !code.empty()) {
      details["code"] = code;
    }
    if (const auto message = json_text(response.body["error"], "message"); !message.empty()) {
      details["message"] = message;
    }
  }

  for (const auto* key : {"issues", "routeCollisions", "conflicts"}) {
    if (const auto* items = failure_array(response.body, key)) {
      details[key] = *items;
    }
  }

  return details;
}

std::string format_failure_details(const json& details) {
  std::ostringstream out;

  if (!details["issues"].empty()) {
    out << "\nIssues:\n";
    for (const auto& item : details["issues"]) {
      const auto path = contract::terminal_safe(json_text(item, "path"));
      const auto code = contract::terminal_safe(json_text(item, "code"));
      const auto severity = json_text(item, "severity");
      std::string tag = severity == "warning" ? "warning" : "";
      if (!code.empty()) {
        tag += (tag.empty() ? "" : ": ") + code;
      }
      out << "- " << (path.empty() ? "" : path + ": ") << contract::terminal_safe(json_text(item, "message")) << (tag.empty() ? "" : " [" + tag + "]") << "\n";
    }
  }

  if (!details["routeCollisions"].empty()) {
    out << "\nRoute collisions:\n";
    for (const auto& item : details["routeCollisions"]) {
      const auto reason = contract::terminal_safe(json_text(item, "reason"));
      out << "- " << contract::terminal_safe(json_text(item, "route")) << (reason.empty() ? "" : " (" + reason + ")");
      if (item.is_object() && item.contains("paths") && item["paths"].is_array() && !item["paths"].empty()) {
        std::vector<std::string> paths;
        for (const auto& path : item["paths"]) {
          if (path.is_string()) {
            paths.push_back(contract::terminal_safe(path.get<std::string>()));
          }
        }
        out << ": ";
        for (std::size_t index = 0; index < paths.size(); ++index) {
          out << (index > 0 ? ", " : "") << paths[index];
        }
      }
      out << "\n";
    }
  }

  if (!details["conflicts"].empty()) {
    out << "\nConflicts:\n";
    for (const auto& item : details["conflicts"]) {
      const auto route = contract::terminal_safe(json_text(item, "route"));
      out << "- " << contract::terminal_safe(json_text(item, "sourcePath")) << ": " << contract::terminal_safe(json_text(item, "reason"))
          << (route.empty() ? "" : " (" + route + ")") << "\n";
    }
  }

  return out.str();
}

std::string format_server_failure(const HttpResponse& response) {
  if (response.has_json && response.body.is_object()) {
    const auto details = format_failure_details(failure_details_to_json(response));

    if (response.body.contains("error") && response.body["error"].is_object()
        && response.body["error"].contains("message") && response.body["error"]["message"].is_string()) {
      return contract::terminal_safe(response.body["error"]["message"].get<std::string>()) + "\n" + details;
    }

    if (response.body.contains("errors") && response.body["errors"].is_array()) {
      std::vector<std::string> messages;
      for (const auto& error : response.body["errors"]) {
        if (error.is_object() && error.contains("message") && error["message"].is_string()) {
          messages.push_back(contract::terminal_safe(error["message"].get<std::string>()));
        }
      }

      if (!messages.empty()) {
        std::ostringstream out;
        out << "Sync request failed with HTTP status " << response.status << ".\n\n";
        for (const auto& message : messages) {
          out << "- " << message << "\n";
        }
        return out.str() + details;
      }
    }
  }

  const auto text = trim_response_text(response.text);
  if (!text.empty()) {
    std::ostringstream out;
    out << "Sync request failed with HTTP status " << response.status << ".\n\n";
    // Line by line, so the body keeps its shape but never sends control sequences.
    std::istringstream lines{text};
    out << "Response body:\n";
    for (std::string line; std::getline(lines, line);) {
      out << contract::terminal_safe(line) << "\n";
    }
    return out.str();
  }

  return "Sync request failed with HTTP status " + std::to_string(response.status) + ".\n";
}

std::string url_encode_query_value(const std::string& value) {
  ensure_curl_initialized();
  CURL* curl = curl_easy_init();
  if (curl == nullptr) {
    throw std::runtime_error{"Could not initialize URL encoder."};
  }
  char* encoded = curl_easy_escape(curl, value.c_str(), static_cast<int>(value.size()));
  if (encoded == nullptr) {
    curl_easy_cleanup(curl);
    throw std::runtime_error{"Could not encode OIDC audience."};
  }

  std::string output = encoded;
  curl_free(encoded);
  curl_easy_cleanup(curl);
  return output;
}

void validate_github_oidc_request_url(const std::string& request_url) {
  ensure_curl_initialized();
  CurlUrlPtr url{curl_url()};
  if (!url) {
    throw std::runtime_error{"Could not initialize URL parser."};
  }

  if (curl_url_set(url.get(), CURLUPART_URL, request_url.c_str(), 0) != CURLUE_OK) {
    throw std::runtime_error{"ACTIONS_ID_TOKEN_REQUEST_URL is not a valid URL."};
  }

  char* scheme = nullptr;
  if (curl_url_get(url.get(), CURLUPART_SCHEME, &scheme, 0) != CURLUE_OK || scheme == nullptr) {
    if (scheme != nullptr) {
      curl_free(scheme);
    }
    throw std::runtime_error{"ACTIONS_ID_TOKEN_REQUEST_URL is not a valid URL."};
  }

  const std::string scheme_value = scheme;
  curl_free(scheme);
  if (scheme_value != "http" && scheme_value != "https") {
    throw std::runtime_error{"ACTIONS_ID_TOKEN_REQUEST_URL is not a valid URL."};
  }

  char* host = nullptr;
  if (curl_url_get(url.get(), CURLUPART_HOST, &host, 0) != CURLUE_OK || host == nullptr || std::string{host}.empty()) {
    if (host != nullptr) {
      curl_free(host);
    }
    throw std::runtime_error{"ACTIONS_ID_TOKEN_REQUEST_URL is not a valid URL."};
  }
  curl_free(host);
}

std::string add_audience_query_param(const std::string& request_url, const std::string& audience) {
  validate_github_oidc_request_url(request_url);

  const auto fragment_offset = request_url.find('#');
  const auto base = request_url.substr(0, fragment_offset);
  const auto fragment = fragment_offset == std::string::npos ? std::string{} : request_url.substr(fragment_offset);
  const auto separator = base.find('?') == std::string::npos ? '?' : '&';
  return base + separator + "audience=" + url_encode_query_value(audience) + fragment;
}

std::string read_github_oidc_token(const SyncEndpointOptions& options, const std::string& source_id) {
  if (options.oidc_token_env) {
    const auto* value = std::getenv(options.oidc_token_env->c_str());
    if (value == nullptr || *value == '\0') {
      throw std::runtime_error{"Environment variable \"" + *options.oidc_token_env + "\" is not set."};
    }

    return value;
  }

  const auto* request_url = std::getenv("ACTIONS_ID_TOKEN_REQUEST_URL");
  const auto* request_token = std::getenv("ACTIONS_ID_TOKEN_REQUEST_TOKEN");
  if (request_url == nullptr || *request_url == '\0' || request_token == nullptr || *request_token == '\0') {
    throw std::runtime_error{
      "GitHub OIDC push requires ACTIONS_ID_TOKEN_REQUEST_URL and ACTIONS_ID_TOKEN_REQUEST_TOKEN, or --oidc-token-env."
    };
  }

  const auto token_url = add_audience_query_param(request_url, source_id);
  const auto response = curl_json_request("GET", token_url, {{"Authorization", std::string{"bearer "} + request_token}});
  if (!response.ok || !response.has_json || !response.body.is_object() || !response.body.contains("value") || !response.body["value"].is_string()) {
    throw std::runtime_error{"Could not retrieve GitHub OIDC token. HTTP status " + std::to_string(response.status) + "."};
  }

  return response.body["value"].get<std::string>();
}

bool path_exists(const std::filesystem::path& path);

bool has_public_asset_routes() {
  static const std::array<std::filesystem::path, 3> candidates = {
    std::filesystem::path{"src/app/(payload)"},
    std::filesystem::path{"app/(payload)"},
    std::filesystem::path{"dev/app/(payload)"},
  };
  static const std::array<std::filesystem::path, 9> required = {
    std::filesystem::path{"payloadMarkdownDocsAssetRoute.ts"},
    std::filesystem::path{"llms.txt/route.ts"},
    std::filesystem::path{"llms-full.txt/route.ts"},
    std::filesystem::path{"plugins/[docsSetSlug]/llms.txt/route.ts"},
    std::filesystem::path{"plugins/[docsSetSlug]/llms-full.txt/route.ts"},
    std::filesystem::path{"plugins/[docsSetSlug]/skills/[agent]/[[...assetPath]]/route.ts"},
    std::filesystem::path{"[docsSetSlug]/llms.txt/route.ts"},
    std::filesystem::path{"[docsSetSlug]/llms-full.txt/route.ts"},
    std::filesystem::path{"[docsSetSlug]/skills/[agent]/[[...assetPath]]/route.ts"},
  };

  for (const auto& candidate : candidates) {
    bool all_found = true;
    for (const auto& file : required) {
      if (!path_exists(candidate / file)) {
        all_found = false;
        break;
      }
    }

    if (all_found) {
      return true;
    }
  }

  return false;
}

Issue issue(std::string code, std::string message, std::optional<std::string> path = std::nullopt) {
  return {
    .code = std::move(code),
    .message = std::move(message),
    .path = std::move(path),
  };
}

json issue_to_json(const Issue& item) {
  json output = {
    {"code", item.code},
    {"message", item.message},
  };

  if (item.path) {
    output["path"] = *item.path;
  }

  return output;
}

json issues_to_json(const std::vector<Issue>& issues) {
  json output = json::array();

  for (const auto& item : issues) {
    output.push_back(issue_to_json(item));
  }

  return output;
}

std::string format_issue(const Issue& item) {
  if (item.path) {
    return "- " + *item.path + ": " + item.message;
  }

  return "- " + item.message;
}

std::string format_issues(const std::vector<Issue>& issues) {
  std::ostringstream out;

  for (std::size_t index = 0; index < issues.size(); ++index) {
    if (index > 0) {
      out << '\n';
    }

    out << format_issue(issues[index]);
  }

  return out.str();
}

std::string json_string(const json& value, bool pretty) {
  // Output only: replace invalid UTF-8 instead of throwing a raw type_error.
  return value.dump(pretty ? 2 : -1, ' ', false, json::error_handler_t::replace) + "\n";
}

std::string get_repository_name() {
  const auto* repository = std::getenv("GITHUB_REPOSITORY");

  if (repository == nullptr || *repository == '\0') {
    return {};
  }

  const std::string value{repository};
  const auto slash = value.find('/');

  if (slash == std::string::npos) {
    return value;
  }

  return value.substr(slash + 1);
}

// Absolute, lexically normal, and without a trailing separator ("dir/" -> "dir").
std::filesystem::path normalized_directory(const std::filesystem::path& path) {
  auto normalized = std::filesystem::absolute(path).lexically_normal();

  if (!normalized.has_filename() && normalized.has_relative_path()) {
    normalized = normalized.parent_path();
  }

  return normalized;
}

std::string default_source_id(const std::filesystem::path& docs_root) {
  if (const auto repository = get_repository_name(); !repository.empty()) {
    return repository;
  }

  const auto name = normalized_directory(docs_root).filename().string();

  return name == "docs" ? "local-docs" : name;
}

std::filesystem::path effective_docs_root(const DocsCommandOptions& options) {
  return options.docs_flag.value_or(options.docs_root);
}

bool effective_docs_root_explicit(const DocsCommandOptions& options) {
  return options.docs_flag.has_value() || options.docs_root_explicit;
}

std::string source_id_for(const DocsCommandOptions& options) {
  if (options.source_id && !options.source_id->empty()) {
    return *options.source_id;
  }

  auto source_id = default_source_id(effective_docs_root(options));

  if (source_id.empty()) {
    throw std::runtime_error{"Could not derive a docs set slug from the docs root. Pass --source <docs-set-slug>."};
  }

  return source_id;
}

std::string lower_copy(std::string value);

// Directories that are never docs content, skipped at any depth.
bool is_always_ignored_directory(const std::string& name) {
  return name == ".git" || name == "node_modules";
}

// Build output directories, skipped only directly below the walked root.
bool is_root_ignored_directory(const std::string& name) {
  return name == ".next" || name == "build" || name == "dist";
}

bool is_hidden_name(const std::string& name) {
  return name.size() > 1 && name.front() == '.' && name != "..";
}

bool is_markdown_like_extension(const std::string& extension) {
  const auto lower = lower_copy(extension);
  return lower == ".md" || lower == ".markdown" || lower == ".mdx" || lower == ".mdown";
}

// Path relative to the walked root for messages; always valid UTF-8.
std::string display_relative(const std::filesystem::path& path, const std::filesystem::path& root) {
  // Lexical, so a symlink is reported under its own name, not its target's.
  const auto relative = path.lexically_relative(root);
  return contract::sanitize_utf8(relative.empty() ? path.generic_string() : relative.generic_string());
}

struct WalkContext {
  std::filesystem::path root;
  std::string label;
  bool skip_hidden = false;
  std::vector<Issue>* issues = nullptr;
  std::vector<Issue>* warnings = nullptr;
};

// Shared directory walk for docs and skills. Calls `on_file` for regular
// files that pass the walk rules and reports everything it leaves out.
template <typename OnFile>
void walk_tree(const WalkContext& context, OnFile on_file) {
  std::error_code error;
  std::filesystem::recursive_directory_iterator iterator{context.root, error};
  const std::filesystem::recursive_directory_iterator end;

  if (error) {
    throw std::runtime_error{"Could not read " + context.label + " root: " + error.message()};
  }

  for (; iterator != end; iterator.increment(error)) {
    if (error) {
      throw std::runtime_error{"Could not walk " + context.label + " root: " + error.message()};
    }

    const auto& entry = *iterator;
    const auto status = entry.symlink_status(error);

    if (error) {
      throw std::runtime_error{"Could not inspect " + context.label + " entry: " + error.message()};
    }

    const auto name = entry.path().filename().string();
    const auto relative = display_relative(entry.path(), context.root);

    if (std::filesystem::is_symlink(status)) {
      if (std::filesystem::is_directory(entry.path(), error)) {
        iterator.disable_recursion_pending();
      }
      error.clear();

      context.warnings->push_back(issue("skipped_path", "Skipped symbolic link; symlinks are not followed.", relative));
      continue;
    }

    if (std::filesystem::is_directory(status)) {
      if (is_always_ignored_directory(name) || (iterator.depth() == 0 && is_root_ignored_directory(name))) {
        iterator.disable_recursion_pending();
        context.warnings->push_back(issue("skipped_path", "Skipped directory \"" + name + "\" (build output or tooling directory).", relative));
      } else if (context.skip_hidden && is_hidden_name(name)) {
        iterator.disable_recursion_pending();
        context.warnings->push_back(issue("skipped_path", "Skipped hidden directory (--skip-hidden).", relative));
      }

      continue;
    }

    if (!std::filesystem::is_regular_file(status)) {
      continue;
    }

    const auto hidden = std::ranges::any_of(entry.path().lexically_relative(context.root), [](const std::filesystem::path& part) {
      return is_hidden_name(part.string());
    });

    if (hidden && context.skip_hidden) {
      context.warnings->push_back(issue("skipped_path", "Skipped hidden file (--skip-hidden).", relative));
      continue;
    }

    on_file(entry.path(), relative, hidden);
  }
}

std::optional<std::string> read_utf8_file(
  const std::filesystem::path& path,
  const std::string& display_path,
  std::vector<Issue>& issues
) {
  const auto display_is_utf8 = contract::is_valid_utf8(path.generic_string());
  auto content = read_file(path);

  if (!display_is_utf8) {
    issues.push_back(issue("invalid_encoding", "File name is not valid UTF-8; rename the file.", display_path));
    return std::nullopt;
  }

  if (!contract::is_valid_utf8(content)) {
    issues.push_back(issue("invalid_encoding", "File content is not valid UTF-8; re-save the file as UTF-8.", display_path));
    return std::nullopt;
  }

  return content;
}

std::vector<WalkedDocsFile> walk_docs_files(
  const std::filesystem::path& root,
  bool skip_hidden,
  std::vector<Issue>& issues,
  std::vector<Issue>& warnings
) {
  const auto absolute_root = normalized_directory(root);
  std::error_code error;

  if (!std::filesystem::is_directory(absolute_root, error)) {
    throw std::runtime_error{"Docs root is not a directory: " + root.string()};
  }

  std::vector<WalkedDocsFile> files;
  const WalkContext context{
    .root = absolute_root,
    .label = "docs",
    .skip_hidden = skip_hidden,
    .issues = &issues,
    .warnings = &warnings,
  };

  walk_tree(context, [&](const std::filesystem::path& file_path, const std::string& relative, bool hidden) {
    const auto extension = file_path.extension().string();

    if (extension != ".md") {
      if (is_markdown_like_extension(extension)) {
        warnings.push_back(issue("skipped_path", "Skipped Markdown file with extension \"" + extension + "\"; docs pages must use lowercase .md.", relative));
      }

      return;
    }

    const auto content = read_utf8_file(file_path, relative, issues);

    if (!content) {
      return;
    }

    const auto normalized = contract::normalize_docs_path(relative);

    if (!normalized.ok) {
      issues.push_back(issue(normalized.code, normalized.message, relative));
      return;
    }

    if (hidden) {
      warnings.push_back(issue("hidden_path", "Hidden file is included in the docs package; pass --skip-hidden to exclude hidden files.", normalized.path));
    }

    files.push_back({
      .content = *content,
      .path = normalized.path,
    });
  });

  std::ranges::sort(files, [](const auto& left, const auto& right) {
    const auto left_path = lower_copy(left.path);
    const auto right_path = lower_copy(right.path);

    return left_path == right_path ? left.path < right.path : left_path < right_path;
  });

  return files;
}

bool path_exists(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::exists(path, error);
}

std::string lower_copy(std::string value) {
  std::ranges::transform(value, value.begin(), [](const auto ch) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  });

  return value;
}

std::vector<PackageAsset> walk_skill_files(
  const std::filesystem::path& root,
  const std::string& source_id,
  bool skip_hidden,
  std::vector<Issue>& issues,
  std::vector<Issue>& warnings
) {
  static const std::set<std::string> allowed_extensions = {".json", ".md", ".txt", ".yaml", ".yml"};
  const auto absolute_root = normalized_directory(root);
  const auto skill_package_root = absolute_root / source_id;
  std::error_code error;

  if (source_id.empty() || !std::filesystem::is_directory(skill_package_root, error)) {
    return {};
  }

  std::vector<PackageAsset> files;
  const WalkContext context{
    .root = skill_package_root,
    .label = "skills",
    .skip_hidden = skip_hidden,
    .issues = &issues,
    .warnings = &warnings,
  };

  walk_tree(context, [&](const std::filesystem::path& file_path, const std::string& relative, bool hidden) {
    const auto display = "skills/" + source_id + "/" + relative;

    if (!allowed_extensions.contains(lower_copy(file_path.extension().string()))) {
      warnings.push_back(issue("skipped_path", "Skipped skill file type; only .md, .txt, .json, .yaml and .yml files are published.", display));
      return;
    }

    const auto content = read_utf8_file(file_path, display, issues);

    if (!content) {
      return;
    }

    const auto normalized = contract::normalize_asset_path(display);

    if (!normalized.ok) {
      issues.push_back(issue(normalized.code, normalized.message, display));
      return;
    }

    if (hidden) {
      warnings.push_back(issue("hidden_path", "Hidden file is included in the skill package; pass --skip-hidden to exclude hidden files.", normalized.path));
    }

    files.push_back({
      .content = *content,
      .content_type = contract::asset_content_type(normalized.path),
      .kind = "skill",
      .path = normalized.path,
    });
  });

  std::ranges::sort(files, [](const auto& left, const auto& right) {
    const auto left_path = lower_copy(left.path);
    const auto right_path = lower_copy(right.path);

    return left_path == right_path ? left.path < right.path : left_path < right_path;
  });

  return files;
}

std::optional<PackageAsset> read_optional_asset_file(
  const std::filesystem::path& file_path,
  const std::string& asset_path,
  const std::string& kind,
  const std::string& route,
  std::vector<Issue>& issues,
  bool& present
) {
  const auto absolute_path = std::filesystem::absolute(file_path).lexically_normal();
  present = path_exists(absolute_path);

  if (!present) {
    return std::nullopt;
  }

  const auto normalized = contract::normalize_asset_path(asset_path);

  if (!normalized.ok) {
    throw std::runtime_error{normalized.message};
  }

  const auto content = read_utf8_file(absolute_path, normalized.path, issues);

  if (!content) {
    return std::nullopt;
  }

  return PackageAsset{
    .content = *content,
    .content_type = contract::asset_content_type(normalized.path),
    .kind = kind,
    .path = normalized.path,
    .route = route,
  };
}

constexpr std::string_view kStackTomlName = "stack.toml";

// stack.toml findings carry the file as their path and name the key in the
// message, so an agent can find both.
Issue stack_toml_issue(const Issue& finding) {
  auto located = finding;

  if (finding.path && *finding.path != kStackTomlName && !finding.message.starts_with(*finding.path + " ")) {
    located.message = *finding.path + ": " + finding.message;
  }

  located.path = std::string{kStackTomlName};
  return located;
}

// <docs root>/stack.toml (project title, description and technology stack;
// agents maintain it). A missing file leaves the manifest without `project`, so
// the docs set's project metadata stays as it is.
void read_stack_toml(const std::filesystem::path& docs_root, PublishPackage& package) {
  const auto path = normalized_directory(docs_root) / kStackTomlName;
  std::error_code error;
  const auto status = std::filesystem::symlink_status(path, error);

  if (error || !std::filesystem::exists(status)) {
    return;
  }

  // Same policy as the docs walk, which already reported the skipped symlink.
  if (std::filesystem::is_symlink(status)) {
    return;
  }

  if (!std::filesystem::is_regular_file(status)) {
    package.issues.push_back(issue("invalid_stack_toml", "stack.toml must be a regular file.", std::string{kStackTomlName}));
    package.summary.stack_toml = "invalid";
    return;
  }

  const auto parsed = contract::parse_stack_toml(read_file(path));

  for (const auto& finding : parsed.issues) {
    package.issues.push_back(stack_toml_issue(finding));
  }
  for (const auto& finding : parsed.warnings) {
    package.warnings.push_back(stack_toml_issue(finding));
  }

  if (parsed.ok) {
    package.project = parsed.project;
    package.summary.stack_toml = "present";
  } else {
    package.summary.stack_toml = "invalid";
  }
}

PublishPackage collect_publish_package(const DocsCommandOptions& options, const std::string& source_id) {
  PublishPackage package;
  const auto docs_root = effective_docs_root(options);

  if (options.include_docs) {
    const auto absolute_docs_root = normalized_directory(docs_root);

    if (!path_exists(absolute_docs_root)) {
      throw std::runtime_error{
        effective_docs_root_explicit(options)
          ? "Docs root does not exist: " + docs_root.string()
          : "Docs root does not exist: ./docs. Pass --docs <path> or --no-docs."
      };
    }

    package.files = walk_docs_files(docs_root, options.skip_hidden, package.issues, package.warnings);
    read_stack_toml(docs_root, package);
  }

  std::vector<PackageAsset> skill_assets;

  if (options.include_skills) {
    const auto absolute_skills_root = normalized_directory(options.skills_root);

    if (!path_exists(absolute_skills_root)) {
      if (options.skills_root_explicit) {
        throw std::runtime_error{"Skills root does not exist: " + options.skills_root.string()};
      }
    } else {
      skill_assets = walk_skill_files(options.skills_root, source_id, options.skip_hidden, package.issues, package.warnings);
    }
  }

  bool llms_present = false;
  const auto llms_asset =
    options.include_llms && (path_exists(std::filesystem::absolute(options.llms_path).lexically_normal()) || options.llms_path_explicit)
      ? read_optional_asset_file(options.llms_path, "llms.txt", "llms", "/llms.txt", package.issues, llms_present)
      : std::optional<PackageAsset>{};

  if (options.include_llms && options.llms_path_explicit && !llms_present) {
    throw std::runtime_error{"llms.txt file does not exist: " + options.llms_path.string()};
  }

  bool llms_full_present = false;
  const auto llms_full_asset =
    options.include_llms_full && (path_exists(std::filesystem::absolute(options.llms_full_path).lexically_normal()) || options.llms_full_path_explicit)
      ? read_optional_asset_file(options.llms_full_path, "llms-full.txt", "llms-full", "/llms-full.txt", package.issues, llms_full_present)
      : std::optional<PackageAsset>{};

  if (options.include_llms_full && options.llms_full_path_explicit && !llms_full_present) {
    throw std::runtime_error{"llms-full.txt file does not exist: " + options.llms_full_path.string()};
  }

  if (llms_asset) {
    package.assets.push_back(*llms_asset);
  }

  if (llms_full_asset) {
    package.assets.push_back(*llms_full_asset);
  }

  package.assets.insert(package.assets.end(), skill_assets.begin(), skill_assets.end());

  if (package.files.empty() && package.assets.empty() && package.issues.empty()) {
    throw std::runtime_error{"Publish package is empty. Enable at least one of docs, skills, llms.txt, or llms-full.txt."};
  }

  const auto by_path = [](const Issue& left, const Issue& right) {
    return left.path.value_or("") < right.path.value_or("");
  };
  std::ranges::stable_sort(package.issues, by_path);
  std::ranges::stable_sort(package.warnings, by_path);

  package.summary.assets = package.assets.size();
  package.summary.docs = package.files.size();
  package.summary.llms = llms_present ? "present" : "missing";
  package.summary.llms_full = llms_full_present ? "present" : "missing";
  package.summary.skills = skill_assets.size();

  return package;
}

json package_summary_to_json(const PublishPackageSummary& summary) {
  return {
    {"assets", summary.assets},
    {"docs", summary.docs},
    {"llms", summary.llms},
    {"llmsFull", summary.llms_full},
    {"skills", summary.skills},
    {"stackToml", summary.stack_toml},
  };
}

// What the manifest `project` carries, for validate/plan output.
json project_summary_to_json(const std::optional<json>& project) {
  if (!project) {
    return nullptr;
  }

  json categories = json::array();
  std::size_t technologies = 0;

  if (project->contains("stack")) {
    for (const auto& category : (*project)["stack"]) {
      categories.push_back({
        {"category", category["category"]},
        {"items", category["items"].size()},
      });
      technologies += category["items"].size();
    }
  }

  return {
    {"categories", categories},
    {"description", project->contains("description")},
    {"technologies", technologies},
    {"title", project->contains("title")},
  };
}

std::string format_project_summary(const PublishPackageSummary& summary, const std::optional<json>& project) {
  std::ostringstream out;
  out << "stack.toml: " << summary.stack_toml;

  if (project) {
    const auto details = project_summary_to_json(project);
    std::vector<std::string> parts;

    if (details["title"].get<bool>()) {
      parts.emplace_back("title");
    }
    if (details["description"].get<bool>()) {
      parts.emplace_back("description");
    }

    const auto technologies = details["technologies"].get<std::size_t>();
    parts.push_back(
      technologies == 0
        ? std::string{"empty stack, clears the synchronized stack"}
        : std::to_string(technologies) + (technologies == 1 ? " technology" : " technologies") + " in "
            + std::to_string(details["categories"].size()) + (details["categories"].size() == 1 ? " category" : " categories")
    );

    std::string joined;
    for (const auto& part : parts) {
      joined += (joined.empty() ? "" : ", ") + part;
    }
    out << " (" << joined << ")";

    if (technologies > 0) {
      std::string categories;
      for (const auto& category : details["categories"]) {
        categories += (categories.empty() ? "" : ", ") + category["category"].get<std::string>() + " ("
          + std::to_string(category["items"].get<std::size_t>()) + ")";
      }
      out << "\nStack: " << categories;
    }
  }

  out << "\n";
  return out.str();
}

json source_to_json(const std::string& source_id, const DocsCommandOptions& options) {
  json source = json::object();
  source["id"] = source_id;

  if (options.branch) {
    source["branch"] = *options.branch;
  }
  if (options.commit) {
    source["commit"] = *options.commit;
  }
  if (options.repository) {
    source["repository"] = *options.repository;
  }

  return source;
}

json build_manifest(
  const PublishPackage& package,
  const std::string& source_id,
  const DocsCommandOptions& options,
  const std::optional<std::string>& delete_behavior = std::nullopt,
  const std::optional<std::string>& mode = std::nullopt,
  const std::optional<bool>& publish = std::nullopt,
  const std::optional<json>& checks = std::nullopt
) {
  json manifest = json::object();
  // Version 2 marks a request that requires strict checks: servers that predate sync
  // diagnostics reject it before doing anything (contracts/README.md, "Sync checks").
  const auto strict = checks && checks->contains("strict") && (*checks)["strict"].is_boolean() && (*checks)["strict"].get<bool>();
  manifest["version"] = strict ? 2 : 1;
  manifest["source"] = source_to_json(source_id, options);
  if (package.project) {
    manifest["project"] = *package.project;
  }
  if (mode) {
    manifest["mode"] = *mode;
  }
  if (delete_behavior) {
    manifest["deleteBehavior"] = *delete_behavior;
  }
  if (publish) {
    manifest["publish"] = *publish;
  }
  // Sent only for --strict / --full-check, so other request bodies stay byte-identical.
  if (checks) {
    manifest["checks"] = *checks;
  }
  manifest["assets"] = json::array();
  manifest["files"] = json::array();

  for (const auto& asset : package.assets) {
    json asset_json = {
      {"content", asset.content},
      {"contentType", asset.content_type},
      {"kind", asset.kind},
      {"path", asset.path},
      {"sha256", sha256_hex(asset.content)},
    };

    if (asset.route) {
      asset_json["route"] = *asset.route;
    }

    manifest["assets"].push_back(std::move(asset_json));
  }

  for (const auto& file : package.files) {
    manifest["files"].push_back({
      {"path", file.path},
      {"content", file.content},
      {"sha256", sha256_hex(file.content)},
    });
  }

  return manifest;
}

using contract::is_valid_delete_behavior;

// Route bases used for local route derivation. The server derives them from the
// docs set (group route, slug, route mode); `--route-base` and
// `--asset-route-base` let validate/plan match grouped or product-nested sets.
std::string route_base_for(const DocsCommandOptions& options, const std::string& source_id) {
  return contract::normalize_route_path(options.route_base.value_or("/" + source_id));
}

std::string asset_route_base_for(const DocsCommandOptions& options, const std::string& source_id) {
  return contract::normalize_route_path(options.asset_route_base.value_or(route_base_for(options, source_id)));
}

ValidationResult validate_manifest(const json& manifest, const DocsCommandOptions& options, const std::string& source_id) {
  contract::ValidationOptions validation_options;
  validation_options.asset_route_base = asset_route_base_for(options, source_id);
  validation_options.route_base = route_base_for(options, source_id);
  validation_options.max_file_bytes = options.max_file_bytes.value_or(contract::kDefaultMaxFileBytes);
  validation_options.max_files = options.max_files.value_or(contract::kDefaultMaxFiles);
  validation_options.max_assets = options.max_files.value_or(contract::kDefaultMaxFiles);
  validation_options.max_total_bytes = options.max_total_bytes.value_or(contract::kDefaultMaxTotalBytes);

  return contract::validate_manifest(manifest, validation_options);
}

void merge_package_findings(ValidationResult& validation, const PublishPackage& package) {
  validation.issues.insert(validation.issues.begin(), package.issues.begin(), package.issues.end());
  validation.warnings.insert(validation.warnings.begin(), package.warnings.begin(), package.warnings.end());
  validation.ok = validation.ok && package.issues.empty();
}

std::string format_warnings_block(const std::vector<Issue>& warnings) {
  if (warnings.empty()) {
    return {};
  }

  return "Warnings:\n" + format_issues(warnings) + "\n";
}

// The server rejects request bodies above maxBodyBytes (413) before it looks at
// the manifest, so the serialized body size is the binding limit (CLI-5).
void check_body_size(ValidationResult& validation, std::size_t body_bytes, const DocsCommandOptions& options, bool exact) {
  const auto max_body_bytes = options.max_body_bytes.value_or(contract::kDefaultMaxBodyBytes);

  if (body_bytes <= max_body_bytes) {
    return;
  }

  validation.issues.push_back(issue(
    "body_too_large",
    std::string{exact ? "Sync request body is " : "Sync request body would be up to "} + std::to_string(body_bytes)
      + " bytes, above the server limit of " + std::to_string(max_body_bytes)
      + " bytes (sync maxBodyBytes). Split the docs package, or raise the server limit and pass --max-body-bytes."
  ));
  validation.ok = false;
}

// In-manifest route collisions (X-8, CLI-6). The sync endpoint rejects exact
// collisions with `route_collision`; `as_warnings` keeps push advisory because
// only the server knows the docs set's real route base.
void add_route_collision_findings(ValidationResult& validation, bool as_warnings) {
  for (const auto& collision : contract::find_route_collisions(validation)) {
    const auto exact = collision.reason == "exact_route_collision";

    for (const auto& path : collision.paths) {
      std::string others;

      for (const auto& other : collision.paths) {
        if (other != path) {
          others += (others.empty() ? "" : ", ") + other;
        }
      }

      std::string routes;
      for (const auto& route : collision.routes) {
        routes += (routes.empty() ? "" : ", ") + route;
      }

      auto finding = exact
        ? issue("route_collision", "Route \"" + collision.route + "\" is also derived by " + others + ".", path)
        : issue("route_case_collision", "Routes " + routes + " differ only in letter case (" + others + ").", path);

      if (exact && !as_warnings) {
        validation.issues.push_back(std::move(finding));
        validation.ok = false;
      } else {
        validation.warnings.push_back(std::move(finding));
      }
    }
  }
}

json validated_file_to_json(const ValidatedFile& file) {
  return {
    {"content", file.content},
    {"frontmatter", contract::frontmatter_to_json(file.frontmatter)},
    {"path", file.path},
    {"route", file.route},
    {"sha256", file.sha256},
    {"title", file.title},
  };
}

json validated_asset_to_json(const ValidatedAsset& asset) {
  json output = {
    {"content", asset.content},
    {"contentType", asset.content_type},
    {"kind", asset.kind},
    {"path", asset.path},
    {"sha256", asset.sha256},
  };

  if (asset.route) {
    output["route"] = *asset.route;
  }

  return output;
}

json validation_to_json(const ValidationResult& validation) {
  json output = json::object();
  output["ok"] = validation.ok;

  if (validation.ok) {
    json data = json::object();
    data["assets"] = json::array();
    for (const auto& asset : validation.assets) {
      data["assets"].push_back(validated_asset_to_json(asset));
    }
    data["deleteBehavior"] = validation.delete_behavior;
    data["files"] = json::array();
    for (const auto& file : validation.files) {
      data["files"].push_back(validated_file_to_json(file));
    }
    data["mode"] = validation.mode_dry_run ? "dry-run" : "sync";
    data["publish"] = validation.publish;
    if (validation.project) {
      data["project"] = *validation.project;
    }
    data["source"] = json::object({{"id", validation.source_id}});
    if (validation.source_branch) {
      data["source"]["branch"] = *validation.source_branch;
    }
    if (validation.source_commit) {
      data["source"]["commit"] = *validation.source_commit;
    }
    if (validation.source_repository) {
      data["source"]["repository"] = *validation.source_repository;
    }
    data["version"] = 1;
    output["data"] = data;
  }

  output["issues"] = issues_to_json(validation.issues);
  output["warnings"] = issues_to_json(validation.warnings);

  return output;
}

std::string format_validation_summary(const std::filesystem::path& root, const std::string& source_id, std::size_t file_count, const PublishPackageSummary& summary, const ValidationResult& validation, const std::optional<json>& project) {
  std::ostringstream out;
  out << "pmdocs validate\n\n";
  out << "Source: " << source_id << "\n";
  out << "Root: " << root.string() << "\n";
  out << "Files: " << file_count << "\n";
  out << "Assets: " << summary.assets << "\n";
  out << "Skills: " << summary.skills << "\n";
  out << "llms.txt: " << summary.llms << "\n";
  out << "llms-full.txt: " << summary.llms_full << "\n";
  out << format_project_summary(summary, project);
  out << "Status: " << (validation.ok ? "valid" : "invalid") << "\n";

  if (!validation.warnings.empty()) {
    out << "\nWarnings:\n" << format_issues(validation.warnings) << "\n";
  }

  if (!validation.ok && !validation.issues.empty()) {
    out << "\nErrors:\n" << format_issues(validation.issues) << "\n";
  }

  return out.str();
}

std::vector<ExistingRecord> load_existing_records(const std::filesystem::path& path) {
  json parsed;
  try {
    parsed = json::parse(read_file(path));
  } catch (const std::exception& error) {
    throw std::runtime_error{"Could not read --existing file: " + std::string{error.what()}};
  }

  if (!parsed.is_array()) {
    throw std::runtime_error{"--existing must point to a JSON array of existing docs records."};
  }

  std::vector<ExistingRecord> records;

  for (const auto& item : parsed) {
    if (!item.is_object() || !item.contains("route") || !item["route"].is_string() || !item.contains("sourcePath") || !item["sourcePath"].is_string()) {
      throw std::runtime_error{"--existing must point to a JSON array of existing docs records."};
    }

    ExistingRecord record = {
      .route = item["route"].get<std::string>(),
      .source_path = item["sourcePath"].get<std::string>(),
    };

    if (item.contains("archived") && item["archived"].is_boolean()) {
      record.archived = item["archived"].get<bool>();
    }
    if (item.contains("sourceHash") && item["sourceHash"].is_string()) {
      record.source_hash = item["sourceHash"].get<std::string>();
    }
    if (item.contains("status") && item["status"].is_string()) {
      record.status = item["status"].get<std::string>();
    }
    if (item.contains("title") && item["title"].is_string()) {
      record.title = item["title"].get<std::string>();
    }

    records.push_back(record);
  }

  return records;
}

std::vector<ExistingAssetRecord> load_existing_asset_records(const std::filesystem::path& path) {
  json parsed;
  try {
    parsed = json::parse(read_file(path));
  } catch (const std::exception& error) {
    throw std::runtime_error{"Could not read --existing-assets file: " + std::string{error.what()}};
  }

  const auto invalid = std::runtime_error{
    "--existing-assets must point to a JSON array of existing asset records with string sourcePath, contentType, and kind."
  };

  if (!parsed.is_array()) {
    throw invalid;
  }

  std::vector<ExistingAssetRecord> records;

  for (const auto& item : parsed) {
    if (!item.is_object() || !item.contains("sourcePath") || !item["sourcePath"].is_string()
        || !item.contains("contentType") || !item["contentType"].is_string() || !item.contains("kind") || !item["kind"].is_string()) {
      throw invalid;
    }

    ExistingAssetRecord record = {
      .content_type = item["contentType"].get<std::string>(),
      .kind = item["kind"].get<std::string>(),
      .source_path = item["sourcePath"].get<std::string>(),
    };

    if (item.contains("archived") && item["archived"].is_boolean()) {
      record.archived = item["archived"].get<bool>();
    }
    if (item.contains("route") && item["route"].is_string()) {
      record.route = item["route"].get<std::string>();
    }
    if (item.contains("sourceHash") && item["sourceHash"].is_string()) {
      record.source_hash = item["sourceHash"].get<std::string>();
    }

    records.push_back(record);
  }

  return records;
}

Plan plan_docs_sync(const ValidationResult& desired, const std::vector<ExistingRecord>& existing, const std::optional<std::string>& delete_behavior_override) {
  Plan plan;
  const auto effective_delete_behavior = delete_behavior_override.value_or(desired.delete_behavior);
  std::map<std::string, ExistingRecord> existing_by_source_path;
  std::vector<std::string> existing_source_path_order;

  for (const auto& record : existing) {
    if (existing_by_source_path.contains(record.source_path)) {
      plan.warnings.push_back(issue("duplicate_existing_path", "Existing docs contain duplicate sourcePath \"" + record.source_path + "\".", record.source_path));
      continue;
    }

    existing_by_source_path[record.source_path] = record;
    existing_source_path_order.push_back(record.source_path);
  }

  std::set<std::string> desired_paths;

  for (const auto& desired_file : desired.files) {
    desired_paths.insert(desired_file.path);
    const auto current = existing_by_source_path.find(desired_file.path);

    if (current == existing_by_source_path.end()) {
      plan.create.push_back({
        .desired = desired_file,
        .reason = "No existing doc has this sourcePath.",
        .source_path = desired_file.path,
      });
      continue;
    }

    const auto desired_status = desired.publish ? "published" : "draft";
    const auto has_status_mismatch = current->second.status && *current->second.status != desired_status;

    const auto has_source_hash_mismatch = !current->second.source_hash || *current->second.source_hash != desired_file.sha256;
    const auto has_route_mismatch = current->second.route != desired_file.route;

    if (!has_source_hash_mismatch && !has_status_mismatch && !has_route_mismatch) {
      plan.unchanged.push_back({
        .current = current->second,
        .desired = desired_file,
        .reason = "Existing source hash matches desired source hash.",
        .source_path = desired_file.path,
      });
      continue;
    }

    plan.update.push_back({
      .current = current->second,
      .desired = desired_file,
      .reason = has_status_mismatch
        ? "Existing draft status differs from desired publish state."
        : has_source_hash_mismatch
          ? "Existing source hash differs from desired source hash."
          : "Existing route differs from desired route.",
      .source_path = desired_file.path,
    });
  }

  for (const auto& source_path : existing_source_path_order) {
    if (desired_paths.contains(source_path)) {
      continue;
    }

    const auto current = existing_by_source_path.at(source_path);
    // Already-archived records stay archived (DOCS-10); only hard delete applies to them.
    if (current.archived.value_or(false) && effective_delete_behavior != "delete") {
      continue;
    }
    PlannedChange change = {
      .current = current,
      .reason = "Existing doc is missing from desired manifest.",
      .source_path = source_path,
    };

    if (effective_delete_behavior == "archive") {
      plan.archive.push_back(change);
    } else if (effective_delete_behavior == "delete") {
      plan.delete_items.push_back(change);
    } else if (effective_delete_behavior == "draft") {
      plan.draft.push_back(change);
    }
  }

  return plan;
}

AssetPlan plan_docs_assets_sync(const ValidationResult& desired, const std::vector<ExistingAssetRecord>& existing, const std::optional<std::string>& delete_behavior_override) {
  AssetPlan plan;
  const auto effective_delete_behavior = delete_behavior_override.value_or(desired.delete_behavior);
  std::map<std::string, ExistingAssetRecord> existing_by_source_path;
  std::vector<std::string> existing_source_path_order;

  for (const auto& record : existing) {
    if (existing_by_source_path.contains(record.source_path)) {
      plan.warnings.push_back(issue("duplicate_existing_path", "Existing assets contain duplicate sourcePath \"" + record.source_path + "\".", record.source_path));
      continue;
    }

    existing_by_source_path[record.source_path] = record;
    existing_source_path_order.push_back(record.source_path);
  }

  std::set<std::string> desired_paths;

  for (const auto& desired_asset : desired.assets) {
    desired_paths.insert(desired_asset.path);
    const auto current = existing_by_source_path.find(desired_asset.path);

    if (current == existing_by_source_path.end()) {
      plan.create.push_back({
        .desired = desired_asset,
        .reason = "No existing asset has this sourcePath.",
        .source_path = desired_asset.path,
      });
      continue;
    }

    const auto has_source_hash_mismatch = !current->second.source_hash || *current->second.source_hash != desired_asset.sha256;
    const auto has_route_mismatch = current->second.route != desired_asset.route;
    const auto has_content_type_mismatch = current->second.content_type != desired_asset.content_type;
    const auto has_kind_mismatch = current->second.kind != desired_asset.kind;
    const auto is_archived = current->second.archived.value_or(false);

    if (!has_source_hash_mismatch && !has_route_mismatch && !has_content_type_mismatch && !has_kind_mismatch && !is_archived) {
      plan.unchanged.push_back({
        .current = current->second,
        .desired = desired_asset,
        .reason = "Existing source hash matches desired source hash.",
        .source_path = desired_asset.path,
      });
      continue;
    }

    plan.update.push_back({
      .current = current->second,
      .desired = desired_asset,
      .reason = is_archived
        ? "Existing asset is archived and should be reactivated."
        : has_source_hash_mismatch
          ? "Existing source hash differs from desired source hash."
          : has_route_mismatch
            ? "Existing route differs from desired route."
            : has_content_type_mismatch
              ? "Existing content type differs from desired content type."
              : "Existing asset kind differs from desired kind.",
      .source_path = desired_asset.path,
    });
  }

  for (const auto& source_path : existing_source_path_order) {
    if (desired_paths.contains(source_path)) {
      continue;
    }

    const auto current = existing_by_source_path.at(source_path);
    // Already-archived records stay archived (DOCS-10); only hard delete applies to them.
    if (current.archived.value_or(false) && effective_delete_behavior != "delete") {
      continue;
    }
    PlannedAssetChange change = {
      .current = current,
      .reason = "Existing asset is missing from desired manifest.",
      .source_path = source_path,
    };

    if (effective_delete_behavior == "archive" || effective_delete_behavior == "draft") {
      plan.archive.push_back(change);
    } else if (effective_delete_behavior == "delete") {
      plan.delete_items.push_back(change);
    }
  }

  return plan;
}

json existing_record_to_json(const ExistingRecord& record) {
  json output = {
    {"route", record.route},
    {"sourcePath", record.source_path},
  };

  if (record.archived) {
    output["archived"] = *record.archived;
  }
  if (record.source_hash) {
    output["sourceHash"] = *record.source_hash;
  }
  if (record.status) {
    output["status"] = *record.status;
  }
  if (record.title) {
    output["title"] = *record.title;
  }

  return output;
}

json existing_asset_record_to_json(const ExistingAssetRecord& record) {
  json output = {
    {"contentType", record.content_type},
    {"kind", record.kind},
    {"sourcePath", record.source_path},
  };

  if (record.archived) {
    output["archived"] = *record.archived;
  }
  if (record.route) {
    output["route"] = *record.route;
  }
  if (record.source_hash) {
    output["sourceHash"] = *record.source_hash;
  }

  return output;
}

json planned_change_to_json(const PlannedChange& change) {
  json output = {
    {"reason", change.reason},
    {"sourcePath", change.source_path},
  };

  if (change.current) {
    output["current"] = existing_record_to_json(*change.current);
  }
  if (change.desired) {
    output["desired"] = validated_file_to_json(*change.desired);
  }

  return output;
}

json planned_asset_change_to_json(const PlannedAssetChange& change) {
  json output = {
    {"reason", change.reason},
    {"sourcePath", change.source_path},
  };

  if (change.current) {
    output["current"] = existing_asset_record_to_json(*change.current);
  }
  if (change.desired) {
    output["desired"] = validated_asset_to_json(*change.desired);
  }

  return output;
}

json changes_to_json(const std::vector<PlannedChange>& changes) {
  json output = json::array();

  for (const auto& change : changes) {
    output.push_back(planned_change_to_json(change));
  }

  return output;
}

json asset_changes_to_json(const std::vector<PlannedAssetChange>& changes) {
  json output = json::array();

  for (const auto& change : changes) {
    output.push_back(planned_asset_change_to_json(change));
  }

  return output;
}

json plan_to_json(const Plan& plan) {
  return {
    {"archive", changes_to_json(plan.archive)},
    {"create", changes_to_json(plan.create)},
    {"delete", changes_to_json(plan.delete_items)},
    {"draft", changes_to_json(plan.draft)},
    {"unchanged", changes_to_json(plan.unchanged)},
    {"update", changes_to_json(plan.update)},
    {"warnings", issues_to_json(plan.warnings)},
  };
}

json asset_plan_to_json(const AssetPlan& plan) {
  return {
    {"archive", asset_changes_to_json(plan.archive)},
    {"create", asset_changes_to_json(plan.create)},
    {"delete", asset_changes_to_json(plan.delete_items)},
    {"unchanged", asset_changes_to_json(plan.unchanged)},
    {"update", asset_changes_to_json(plan.update)},
    {"warnings", issues_to_json(plan.warnings)},
  };
}

std::string format_plan_summary(
  const Plan& plan,
  const AssetPlan& asset_plan,
  const PublishPackageSummary& summary,
  const std::optional<json>& project,
  const std::string& route_base,
  bool publish
) {
  std::ostringstream out;
  out << "pmdocs plan\n\n";
  out << "Route base: " << route_base << "\n";
  out << "Publish: " << (publish ? "yes" : "no") << "\n";
  out << "Docs: " << summary.docs << "\n";
  out << "Assets: " << summary.assets << "\n";
  out << "Skills: " << summary.skills << "\n";
  out << "llms.txt: " << summary.llms << "\n";
  out << "llms-full.txt: " << summary.llms_full << "\n";
  out << format_project_summary(summary, project) << "\n";
  out << "Create: " << plan.create.size() << "\n";
  out << "Update: " << plan.update.size() << "\n";
  out << "Unchanged: " << plan.unchanged.size() << "\n";
  out << "Archive: " << plan.archive.size() << "\n";
  out << "Delete: " << plan.delete_items.size() << "\n";
  out << "Draft: " << plan.draft.size() << "\n";
  out << "Warnings: " << plan.warnings.size() << "\n";
  out << "\n";
  out << "Asset create: " << asset_plan.create.size() << "\n";
  out << "Asset update: " << asset_plan.update.size() << "\n";
  out << "Asset unchanged: " << asset_plan.unchanged.size() << "\n";
  out << "Asset archive: " << asset_plan.archive.size() << "\n";
  out << "Asset delete: " << asset_plan.delete_items.size() << "\n";
  out << "Asset warnings: " << asset_plan.warnings.size() << "\n";

  auto warnings = plan.warnings;
  warnings.insert(warnings.end(), asset_plan.warnings.begin(), asset_plan.warnings.end());

  if (!warnings.empty()) {
    out << "\nWarnings:\n" << format_issues(warnings) << "\n";
  }

  return out.str();
}

constexpr std::string_view kProjectNotAcknowledgedWarning =
  "Warning: the server did not report on the project metadata from stack.toml. It predates project metadata "
  "support (payload-markdown-docs < 1.3.0) and ignored it: the docs were synced, but the docs set's technology "
  "stack, title and description were NOT. Upgrade payload-markdown-docs on the server.\n";

// The sync response's `project` report (sent only when the manifest had `project`):
// {"applied", "stack", "title", "description"}.
std::string format_project_report(const json& report) {
  const auto field = [&report](const char* key) {
    return report.contains(key) && report[key].is_string() ? report[key].get<std::string>() : std::string{"unknown"};
  };
  const auto applied = report.contains("applied") && report["applied"].is_boolean() && report["applied"].get<bool>();

  return "Project metadata: stack " + field("stack") + ", title " + field("title") + ", description " + field("description")
    + (applied ? "" : " (not applied)") + "\n";
}

// The manifest `checks` object for --strict / --full-check (contracts/README.md, "Sync checks").
std::optional<json> checks_for(const SyncEndpointOptions& remote) {
  if (!remote.strict && !remote.full_check) {
    return std::nullopt;
  }

  json checks = json::object();
  if (remote.full_check) {
    checks["full"] = true;
  }
  if (remote.strict) {
    checks["strict"] = true;
  }

  return checks;
}

constexpr std::string_view kDiagnosticsUnavailableMessage =
  "The server did not report Markdown diagnostics, so --strict could not be enforced.";

constexpr std::string_view kStrictRefusedMessage =
  "The server predates sync diagnostics (payload-markdown-docs < 1.4.0) and refused the strict request "
  "(manifest version 2) before doing anything: nothing was written. Upgrade payload-markdown-docs on the "
  "server, or run without --strict.";

// An older server's answer to a strict request: invalid_manifest with an invalid_version issue.
bool is_strict_refusal(const HttpResponse& response) {
  if (!response.has_json || !response.body.is_object() || !response.body.contains("error") || !response.body["error"].is_object()) {
    return false;
  }

  const auto& error = response.body["error"];
  if (json_text(error, "code") != "invalid_manifest" || !error.contains("issues") || !error["issues"].is_array()) {
    return false;
  }

  for (const auto& issue_json : error["issues"]) {
    if (json_text(issue_json, "code") == "invalid_version") {
      return true;
    }
  }

  return false;
}

std::string plural(long long count, std::string_view word) {
  return std::to_string(count) + " " + std::string{word} + (count == 1 ? "" : "s");
}

// The diagnostics section of plan/push output: a summary line, then one
// `path:line:col severity code message` line per finding, grouped by file.
std::string format_diagnostics_section(
  const std::optional<contract::DiagnosticsReport>& report,
  bool strict_requested,
  bool checks_requested
) {
  std::ostringstream out;

  if (!report) {
    // Older servers: mentioned only when checks were asked for (the --strict error says more).
    if (strict_requested || checks_requested) {
      out << "Diagnostics: not reported (server predates sync diagnostics, payload-markdown-docs < 1.4.0)\n";
    }
    return out.str();
  }

  if (report->status == "disabled") {
    out << "Diagnostics: turned off on the server (sync.diagnostics: false)\n";
  } else {
    std::vector<std::string> counts;
    if (report->errors > 0) {
      counts.push_back(plural(report->errors, "error"));
    }
    if (report->warnings > 0) {
      counts.push_back(plural(report->warnings, "warning"));
    }
    if (report->infos > 0) {
      counts.push_back(std::to_string(report->infos) + " info");
    }

    std::string joined;
    for (const auto& part : counts) {
      joined += (joined.empty() ? "" : ", ") + part;
    }

    out << "Diagnostics: " << (joined.empty() ? std::string{"none"} : joined) << " ("
        << (report->scope == "full" ? "full check" : "changed pages") << ", "
        << report->pages_checked << " of " << plural(report->pages_total, "page") << " checked"
        << (report->pages_unchecked > 0 ? ", " + std::to_string(report->pages_unchecked) + " not checked (render budget)" : "")
        << (report->status == "failed" ? ", check failed" : "") << ")\n";
  }

  for (const auto& ignored : report->ignored) {
    out << "Ignored by the server: " << contract::terminal_safe(ignored) << "\n";
  }

  if (report->strict || strict_requested) {
    out << "Strict checks: " << (report->passed ? "passed" : "failed") << "\n";
  }

  std::optional<std::string> group;
  for (const auto& item : report->items) {
    const auto path = item.path.value_or("");
    if (!group || *group != path) {
      out << "\n";
      group = path;
    }
    out << contract::format_diagnostic(item) << "\n";
  }

  if (report->omitted > 0) {
    out << "\n... and " << report->omitted << " more (the sync run has every item)\n";
  }

  return out.str();
}

// The `diagnostics` object of --json output: the server's report as sent, or null.
json diagnostics_to_json(const HttpResponse& response) {
  if (response.has_json && response.body.is_object() && response.body.contains("diagnostics") && response.body["diagnostics"].is_object()) {
    return response.body["diagnostics"];
  }

  return nullptr;
}

CommandResult validate_or_manifest(const DocsCommandOptions& options, bool print_manifest) {
  try {
    const auto source_id = source_id_for(options);
    const auto package = collect_publish_package(options, source_id);
    const auto manifest = build_manifest(package, source_id, options);
    auto validation = validate_manifest(manifest, options, source_id);
    merge_package_findings(validation, package);
    add_route_collision_findings(validation, false);
    // Longest push shape: mode "dry-run", deleteBehavior "archive", publish false.
    const auto push_body_bytes = build_manifest(package, source_id, options, "archive", "dry-run", false).dump().size();
    check_body_size(validation, push_body_bytes, options, false);

    if (print_manifest) {
      if (!validation.ok) {
        return {
          .exit_code = 1,
          .stderr_text = "Manifest is invalid.\n\nErrors:\n" + format_issues(validation.issues) + "\n",
        };
      }

      return {
        .exit_code = 0,
        .stdout_text = json_string(manifest, options.pretty),
        .stderr_text = format_warnings_block(validation.warnings),
      };
    }

    if (options.print_json) {
      json output = {
        {"fileCount", package.files.size()},
        {"package", package_summary_to_json(package.summary)},
        {"project", project_summary_to_json(package.project)},
        {"requestBodyBytes", push_body_bytes},
        {"root", effective_docs_root(options).string()},
        {"sourceId", source_id},
        {"validation", validation_to_json(validation)},
      };

      return {
        .exit_code = validation.ok ? 0 : 1,
        .stdout_text = json_string(output, options.pretty),
      };
    }

    return {
      .exit_code = validation.ok ? 0 : 1,
      .stdout_text = format_validation_summary(effective_docs_root(options), source_id, package.files.size(), package.summary, validation, package.project),
    };
  } catch (const std::exception& error) {
    return {
      .exit_code = 1,
      .stderr_text = std::string{error.what()} + "\n",
    };
  }
}

} // namespace

std::string sha256_hex(std::string_view input) {
  static constexpr std::array<std::uint32_t, 64> k = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
  };
  std::array<std::uint32_t, 8> hash = {
    0x6a09e667U,
    0xbb67ae85U,
    0x3c6ef372U,
    0xa54ff53aU,
    0x510e527fU,
    0x9b05688cU,
    0x1f83d9abU,
    0x5be0cd19U,
  };
  std::vector<std::uint8_t> bytes(input.begin(), input.end());
  const auto bit_length = static_cast<std::uint64_t>(bytes.size()) * 8U;
  bytes.push_back(0x80U);

  while ((bytes.size() % 64U) != 56U) {
    bytes.push_back(0U);
  }

  for (int shift = 56; shift >= 0; shift -= 8) {
    bytes.push_back(static_cast<std::uint8_t>((bit_length >> shift) & 0xffU));
  }

  for (std::size_t chunk = 0; chunk < bytes.size(); chunk += 64) {
    std::array<std::uint32_t, 64> w = {};

    for (std::size_t index = 0; index < 16; ++index) {
      const auto offset = chunk + index * 4;
      w[index] =
        (static_cast<std::uint32_t>(bytes[offset]) << 24U) |
        (static_cast<std::uint32_t>(bytes[offset + 1]) << 16U) |
        (static_cast<std::uint32_t>(bytes[offset + 2]) << 8U) |
        static_cast<std::uint32_t>(bytes[offset + 3]);
    }

    for (std::size_t index = 16; index < 64; ++index) {
      const auto s0 = std::rotr(w[index - 15], 7) ^ std::rotr(w[index - 15], 18) ^ (w[index - 15] >> 3U);
      const auto s1 = std::rotr(w[index - 2], 17) ^ std::rotr(w[index - 2], 19) ^ (w[index - 2] >> 10U);
      w[index] = w[index - 16] + s0 + w[index - 7] + s1;
    }

    auto a = hash[0];
    auto b = hash[1];
    auto c = hash[2];
    auto d = hash[3];
    auto e = hash[4];
    auto f = hash[5];
    auto g = hash[6];
    auto h = hash[7];

    for (std::size_t index = 0; index < 64; ++index) {
      const auto s1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
      const auto choice = (e & f) ^ ((~e) & g);
      const auto temp1 = h + s1 + choice + k[index] + w[index];
      const auto s0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
      const auto majority = (a & b) ^ (a & c) ^ (b & c);
      const auto temp2 = s0 + majority;

      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }

    hash[0] += a;
    hash[1] += b;
    hash[2] += c;
    hash[3] += d;
    hash[4] += e;
    hash[5] += f;
    hash[6] += g;
    hash[7] += h;
  }

  std::ostringstream out;
  out << std::hex << std::setfill('0');

  for (const auto word : hash) {
    out << std::setw(8) << word;
  }

  return out.str();
}

std::string endpoint_path(const std::string& endpoint) {
  return get_endpoint_path(endpoint);
}

std::string build_canonical_signing_string(
  const std::string& body_sha256,
  const std::string& method,
  const std::string& path,
  const std::string& timestamp,
  const std::string& nonce
) {
  std::string normalized_method = method;
  std::ranges::transform(normalized_method, normalized_method.begin(), [](const unsigned char ch) {
    return static_cast<char>(std::toupper(ch));
  });

  std::string normalized_hash = body_sha256;
  std::ranges::transform(normalized_hash, normalized_hash.begin(), [](const unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });

  return "v1\n"
    + normalized_method
    + "\n"
    + normalize_canonical_path(path)
    + "\n"
    + timestamp
    + "\n"
    + nonce
    + "\n"
    + normalized_hash;
}

GeneratedKeyPair generate_ed25519_key_pair(const std::string& format) {
  const auto key = generate_ed25519_evp_key();

  if (format == "pem") {
    return {
      .private_key = private_key_to_pem(key.get()),
      .public_key = public_key_to_pem(key.get()),
    };
  }

  if (format == "base64") {
    const auto private_der = private_key_to_pkcs8_der(key.get());
    const auto public_der = public_key_to_spki_der(key.get());
    return {
      .private_key = base64_encode(private_der.data(), private_der.size()),
      .public_key = base64_encode(public_der.data(), public_der.size()),
    };
  }

  throw std::runtime_error{"--format must be pem or base64."};
}

SignedDocsRequest sign_docs_sync_request(
  const std::string& body,
  const std::string& endpoint,
  const std::string& key_id,
  const std::string& private_key,
  const std::string& nonce,
  const std::string& timestamp
) {
  const auto body_sha256 = sha256_hex(body);
  const auto canonical = build_canonical_signing_string(
    body_sha256,
    "POST",
    get_endpoint_path(endpoint),
    timestamp,
    nonce
  );
  const auto key = read_ed25519_private_key(private_key);
  const auto signature = sign_ed25519_base64(key.get(), canonical);

  return {
    .body = body,
    .headers = {
      {"Content-Type", "application/json"},
      {"X-VL-MD-DOCS-Body-SHA256", body_sha256},
      {"X-VL-MD-DOCS-Key-Id", key_id},
      {"X-VL-MD-DOCS-Nonce", nonce},
      {"X-VL-MD-DOCS-Signature", signature},
      {"X-VL-MD-DOCS-Timestamp", timestamp},
    },
  };
}

CommandResult run_keygen_command(const KeygenOptions& options) {
  try {
    const auto keys = generate_ed25519_key_pair(options.format);

    if (!options.out_dir) {
      return {
        .exit_code = 0,
        .stdout_text = "Public key:\n\n" + trim(keys.public_key) + "\n\nPrivate key:\n\n" + trim(keys.private_key) + "\n",
      };
    }

    const auto out_dir = normalized_directory(*options.out_dir);
    const auto public_key_path = out_dir / "docs-sync-public.pem";
    const auto private_key_path = out_dir / "docs-sync-private.pem";
    std::error_code error;
    const auto public_exists = std::filesystem::exists(std::filesystem::symlink_status(public_key_path, error));
    error.clear();
    const auto private_exists = std::filesystem::exists(std::filesystem::symlink_status(private_key_path, error));
    error.clear();

    if (!options.force && (public_exists || private_exists)) {
      return {
        .exit_code = 1,
        .stderr_text = "Key files already exist. Use --force to overwrite docs-sync-public.pem and docs-sync-private.pem.\n",
      };
    }

    if (!std::filesystem::exists(out_dir, error)) {
      error.clear();
      std::filesystem::create_directories(out_dir.parent_path(), error);

      // The key directory itself is created owner-only.
      if (error || (::mkdir(out_dir.c_str(), 0700) != 0 && errno != EEXIST)) {
        return {
          .exit_code = 1,
          .stderr_text = "Could not create output directory: " + (error ? error.message() : std::string{std::strerror(errno)}) + "\n",
        };
      }
    }

    write_file(public_key_path, trim(keys.public_key) + "\n");
    write_private_file(private_key_path, trim(keys.private_key) + "\n");

    return {
      .exit_code = 0,
      .stdout_text = "Wrote public key: " + public_key_path.string() + "\nWrote private key: " + private_key_path.string() + " (mode 0600)\n",
    };
  } catch (const std::exception& error) {
    return {
      .exit_code = 1,
      .stderr_text = std::string{error.what()} + "\n",
    };
  }
}

std::vector<DocsMarkdownPage> read_docs_markdown_pages(const std::filesystem::path& docs_root, std::vector<std::string>& problems) {
  std::vector<Issue> issues;
  std::vector<Issue> warnings;
  std::vector<DocsMarkdownPage> pages;

  for (auto& file : walk_docs_files(docs_root, false, issues, warnings)) {
    pages.push_back({std::move(file.content), std::move(file.path)});
  }

  for (const auto& item : issues) {
    problems.push_back((item.path ? *item.path + ": " : std::string{}) + item.message);
  }

  return pages;
}

CommandResult run_validate_command(const DocsCommandOptions& options) {
  return validate_or_manifest(options, false);
}

CommandResult run_manifest_command(const DocsCommandOptions& options) {
  return validate_or_manifest(options, true);
}

namespace {

struct RemoteSyncRequest {
  std::string_view command;  // "push" or "plan"
  std::optional<std::string> delete_behavior;
  bool dry_run = false;
  bool publish = false;
  bool strict_routes = false;
};

CommandResult run_remote_sync(const DocsCommandOptions& docs, const SyncEndpointOptions& remote, const RemoteSyncRequest& call) {
  // Warnings for stderr; kept outside the try so late failures still show them.
  std::string notices;
  const auto& options = remote;

  try {
    if (options.endpoint.empty()) {
      return {
        .exit_code = 1,
        .stderr_text = std::string{call.command == "push" ? "Push" : "Plan"} + " requires --endpoint <url>.\n",
      };
    }

    const auto endpoint = validate_endpoint_url(options.endpoint);

    if (const auto error = insecure_endpoint_error(endpoint, options.allow_insecure_http)) {
      return {
        .exit_code = 1,
        .stderr_text = *error,
      };
    }

    if (call.delete_behavior && !is_valid_delete_behavior(*call.delete_behavior)) {
      return {
        .exit_code = 1,
        .stderr_text = "--delete-behavior for " + std::string{call.command} + " must be archive, delete, draft, or ignore.\n",
      };
    }

    if (options.github_oidc) {
      if (options.key_id) {
        return {
          .exit_code = 1,
          .stderr_text = "Do not use --key-id with --github-oidc.\n",
        };
      }

      if (options.private_key_file || options.private_key_env) {
        return {
          .exit_code = 1,
          .stderr_text = "Do not use Ed25519 private key flags with --github-oidc.\n",
        };
      }
    } else {
      if (!options.key_id) {
        return {
          .exit_code = 1,
          .stderr_text = std::string{call.command == "push" ? "Push" : "Plan --endpoint"} + " requires --key-id <id>.\n",
        };
      }

      if (options.private_key_file && options.private_key_env) {
        return {
          .exit_code = 1,
          .stderr_text = "Use either --private-key-file or --private-key-env, not both.\n",
        };
      }

      if (!options.private_key_file && !options.private_key_env) {
        return {
          .exit_code = 1,
          .stderr_text = std::string{call.command == "push" ? "Push" : "Plan --endpoint"} + " requires --private-key-file or --private-key-env.\n",
        };
      }
    }

    const auto source_id = source_id_for(docs);
    const auto package = collect_publish_package(docs, source_id);
    const auto mode = call.dry_run ? std::string{"dry-run"} : std::string{"sync"};
    const auto delete_behavior = call.delete_behavior.value_or("archive");
    const auto manifest = build_manifest(
      package,
      source_id,
      docs,
      delete_behavior,
      mode,
      call.publish,
      checks_for(remote)
    );
    auto validation = validate_manifest(manifest, docs, source_id);
    merge_package_findings(validation, package);
    add_route_collision_findings(validation, true);
    const auto body = manifest.dump();
    check_body_size(validation, body.size(), docs, true);

    if (!validation.ok) {
      return {
        .exit_code = 1,
        .stderr_text = "Manifest is invalid.\n\nErrors:\n" + format_issues(validation.issues) + "\n",
      };
    }

    notices += format_warnings_block(validation.warnings);
    if (call.command == "push" && !package.assets.empty() && !has_public_asset_routes()) {
      if (call.strict_routes) {
        return {
          .exit_code = 1,
          .stderr_text = std::string{kMissingAssetRoutesWarning},
        };
      }

      notices += kMissingAssetRoutesWarning;
    }

    SignedDocsRequest request;

    if (options.github_oidc) {
      const auto token = read_github_oidc_token(options, source_id);
      request = {
        .body = body,
        .headers = {
          {"Authorization", "Bearer " + token},
          {"Content-Type", "application/json"},
          {"X-VL-MD-DOCS-Body-SHA256", sha256_hex(body)},
        },
      };
    } else {
      std::string private_key;
      if (options.private_key_env) {
        const auto* value = std::getenv(options.private_key_env->c_str());
        if (value == nullptr || *value == '\0') {
          return {
            .exit_code = 1,
            .stderr_text = "Environment variable \"" + *options.private_key_env + "\" is not set.\n",
          };
        }
        private_key = value;
      } else {
        try {
          notices += private_key_permission_warning(*options.private_key_file);
          private_key = read_file(*options.private_key_file);
        } catch (const std::exception& error) {
          return {
            .exit_code = 1,
            .stderr_text = notices + "Could not read private key file: " + error.what() + "\n",
          };
        }
      }

      request = sign_docs_sync_request(
        body,
        endpoint,
        *options.key_id,
        private_key,
        random_uuid_v4(),
        current_iso_timestamp()
      );
    }

    const auto response = curl_json_request("POST", endpoint, request.headers, request.body);
    const auto response_ok = response.ok && response.has_json && response.body.is_object()
      && response.body.contains("ok") && response.body["ok"].is_boolean() && response.body["ok"].get<bool>();
    const auto project_sent = manifest.contains("project");
    const auto project_reported = response_ok && response.body.contains("project") && response.body["project"].is_object();
    const auto diagnostics = response.has_json ? contract::parse_diagnostics_report(response.body) : std::nullopt;
    // The server's strict verdict (from --strict or the docs set setting), or --strict
    // against a server that did not check. Only answered requests are judged.
    const auto answered = response_ok || diagnostics.has_value();
    const auto diagnostics_failed = answered && contract::diagnostics_failed(diagnostics, remote.strict);
    const auto diagnostics_unavailable = response_ok && remote.strict && !diagnostics;

    // Older servers ignore `project` without saying so (they accept unknown manifest keys).
    if (response_ok && project_sent && !project_reported) {
      notices += kProjectNotAcknowledgedWarning;
    }

    // Strict requests use manifest version 2, which older servers refuse before doing anything.
    const auto strict_refused = remote.strict && !response_ok && is_strict_refusal(response);

    if (strict_refused) {
      notices += "Error: " + std::string{kStrictRefusedMessage} + "\n";
    }

    // A server that accepted a strict request but sent no diagnostics (should not happen).
    if (diagnostics_unavailable) {
      notices += "Error: " + std::string{kDiagnosticsUnavailableMessage} + "\n";
    }

    if (docs.print_json) {
      json output = {
        {"endpoint", endpoint},
        {"mode", mode},
        {"package", package_summary_to_json(package.summary)},
        {"response", response.has_json ? response.body : json(nullptr)},
        {"sourceId", source_id},
        {"status", response.status},
      };

      if (project_sent) {
        output["project"] = {
          {"acknowledged", project_reported},
          {"sent", true},
        };

        if (response_ok && !project_reported) {
          output["warnings"] = json::array({issue_to_json(issue(
            "project_not_acknowledged",
            "The server ignored the project metadata from stack.toml (payload-markdown-docs < 1.3.0): docs were synced, the stack, title and description were not."
          ))});
        }
      }

      if (diagnostics_unavailable || strict_refused) {
        if (!output.contains("warnings")) {
          output["warnings"] = json::array();
        }
        output["warnings"].push_back(issue_to_json(issue(
          "diagnostics_unavailable",
          std::string{strict_refused ? kStrictRefusedMessage : kDiagnosticsUnavailableMessage}
        )));
      }

      // The server's report as sent (null from servers before 1.4), and the verdict.
      output["diagnostics"] = diagnostics_to_json(response);
      output["diagnosticsFailed"] = diagnostics_failed;

      if (!response_ok) {
        // Normalized failure details; arrays are empty when the server sent none.
        output["failure"] = failure_details_to_json(response);
      }

      return {
        .exit_code = response_ok && !diagnostics_failed ? 0 : 1,
        .stdout_text = json_string(output, docs.pretty),
        .stderr_text = notices,
      };
    }

    if (!response_ok) {
      // A rejected strict sync carries the full diagnostics: print those instead of the
      // per-issue summary the server adds for older clients.
      if (diagnostics) {
        const auto message = response.has_json && response.body.is_object() && response.body.contains("error")
            && response.body["error"].is_object()
          ? json_text(response.body["error"], "message")
          : std::string{};

        return {
          .exit_code = 1,
          .stderr_text = notices + (message.empty() ? "Sync request failed with HTTP status " + std::to_string(response.status) + "." : contract::terminal_safe(message))
            + "\n\n" + format_diagnostics_section(diagnostics, remote.strict, remote.full_check),
        };
      }

      return {
        .exit_code = 1,
        .stderr_text = notices + (strict_refused ? std::string{} : format_server_failure(response)),
      };
    }

    const auto summary = response.body.contains("summary") && response.body["summary"].is_object()
      ? response.body["summary"]
      : json::object();
    const auto response_delete_behavior = response.body.contains("deleteBehavior") && response.body["deleteBehavior"].is_string()
      ? response.body["deleteBehavior"].get<std::string>()
      : delete_behavior;
    const auto response_publish_requested = response.body.contains("publishRequested") && response.body["publishRequested"].is_boolean()
      ? response.body["publishRequested"].get<bool>()
      : call.publish;

    const auto summary_count = [&summary](std::string_view key) -> int {
      const auto key_string = std::string{key};
      return summary.contains(key_string) && summary[key_string].is_number_integer()
        ? summary[key_string].get<int>()
        : 0;
    };

    std::ostringstream out;
    out << "pmdocs " << call.command << "\n\n";
    out << "Endpoint: " << endpoint << "\n";
    out << "Mode: " << mode << "\n";
    out << "Source: " << source_id << "\n";
    out << "Publish requested: " << (response_publish_requested ? "yes" : "no") << "\n";
    out << "Delete behavior: " << response_delete_behavior << "\n\n";
    out << "Create: " << summary_count("create") << "\n";
    out << "Update: " << summary_count("update") << "\n";
    out << "Unchanged: " << summary_count("unchanged") << "\n";
    out << "Archive: " << summary_count("archive") << "\n";
    out << "Delete: " << summary_count("delete") << "\n";
    out << "Draft: " << summary_count("draft") << "\n";
    out << "Asset create: " << summary_count("assetCreate") << "\n";
    out << "Asset update: " << summary_count("assetUpdate") << "\n";
    out << "Asset unchanged: " << summary_count("assetUnchanged") << "\n";
    out << "Asset archive: " << summary_count("assetArchive") << "\n";
    out << "Asset delete: " << summary_count("assetDelete") << "\n";
    out << "Warnings: " << summary_count("warnings") << "\n\n";
    out << "Status: " << (mode == "sync" ? "applied" : "accepted") << "\n";

    if (response.body.contains("syncRunId") && response.body["syncRunId"].is_string()) {
      out << "Sync run: " << response.body["syncRunId"].get<std::string>() << "\n";
    }

    if (project_reported) {
      out << format_project_report(response.body["project"]);
    } else if (project_sent) {
      out << "Project metadata: not synchronized (server too old)\n";
    }

    if (const auto section = format_diagnostics_section(diagnostics, remote.strict, remote.full_check); !section.empty()) {
      out << "\n" << section;
    }

    if (diagnostics_failed && diagnostics) {
      notices += "Strict checks failed: " + plural(diagnostics->errors, "error") + " and "
        + plural(diagnostics->warnings, "warning") + "."
        + (mode == "sync" ? "" : " A sync of these docs would be rejected.") + "\n";
    }

    return {
      .exit_code = diagnostics_failed ? 1 : 0,
      .stdout_text = out.str(),
      .stderr_text = notices,
    };
  } catch (const std::exception& error) {
    return {
      .exit_code = 1,
      .stderr_text = notices + std::string{error.what()} + "\n",
    };
  }
}

} // namespace

CommandResult run_plan_command(const PlanCommandOptions& options) {
  if (!options.endpoint.empty()) {
    if (options.existing_path || options.existing_assets_path) {
      return {
        .exit_code = 1,
        .stderr_text = "--existing and --existing-assets plan against local records; with --endpoint the server plans against its own.\n",
      };
    }

    // A server dry run: the server's plan plus its renderer diagnostics and link checks.
    return run_remote_sync(options, options, {
      .command = "plan",
      .delete_behavior = options.delete_behavior,
      .dry_run = true,
      .publish = options.publish,
      .strict_routes = false,
    });
  }

  if (options.strict || options.full_check) {
    return {
      .exit_code = 1,
      .stderr_text = std::string{options.strict ? "--strict" : "--full-check"}
        + " needs --endpoint: Markdown diagnostics and link checks come from the server's payload-markdown renderer.\n",
    };
  }

  try {
    if (options.delete_behavior && !is_valid_delete_behavior(*options.delete_behavior)) {
      return {
        .exit_code = 1,
        .stderr_text = "--delete-behavior must be archive, delete, draft, or ignore.\n",
      };
    }

    const auto source_id = source_id_for(options);
    const auto package = collect_publish_package(options, source_id);
    const auto manifest = build_manifest(package, source_id, options, options.delete_behavior, std::nullopt, options.publish);
    auto validation = validate_manifest(manifest, options, source_id);
    merge_package_findings(validation, package);
    add_route_collision_findings(validation, false);
    check_body_size(validation, build_manifest(package, source_id, options, "archive", "dry-run", false).dump().size(), options, false);

    if (!validation.ok) {
      return {
        .exit_code = 1,
        .stderr_text = "Manifest is invalid.\n\nErrors:\n" + format_issues(validation.issues) + "\n",
      };
    }

    std::vector<ExistingRecord> existing;
    if (options.existing_path) {
      existing = load_existing_records(*options.existing_path);
    }

    std::vector<ExistingAssetRecord> existing_assets;
    if (options.existing_assets_path) {
      existing_assets = load_existing_asset_records(*options.existing_assets_path);
    }

    auto plan = plan_docs_sync(validation, existing, options.delete_behavior);
    auto asset_plan = plan_docs_assets_sync(validation, existing_assets, options.delete_behavior);
    const auto route_base = route_base_for(options, source_id);

    if (options.print_json) {
      return {
        .exit_code = 0,
        .stdout_text = json_string({
          {"assets", asset_plan_to_json(asset_plan)},
          {"docs", plan_to_json(plan)},
          {"package", package_summary_to_json(package.summary)},
          {"project", project_summary_to_json(package.project)},
          {"publish", options.publish},
          {"routeBase", route_base},
        }, options.pretty),
        .stderr_text = format_warnings_block(validation.warnings),
      };
    }

    return {
      .exit_code = 0,
      .stdout_text = format_plan_summary(plan, asset_plan, package.summary, package.project, route_base, options.publish),
      .stderr_text = format_warnings_block(validation.warnings),
    };
  } catch (const std::exception& error) {
    return {
      .exit_code = 1,
      .stderr_text = std::string{error.what()} + "\n",
    };
  }
}

CommandResult run_push_command(const PushCommandOptions& options) {
  return run_remote_sync(options, options, {
    .command = "push",
    .delete_behavior = options.delete_behavior,
    .dry_run = options.dry_run,
    .publish = options.publish,
    .strict_routes = options.strict_routes,
  });
}

} // namespace pmdocs
