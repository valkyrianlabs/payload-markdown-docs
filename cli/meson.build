pmdocs_config = configuration_data()
pmdocs_config.set_quoted('PMDOCS_VERSION', meson.project_version())
pmdocs_config.set_quoted('PMDOCS_DATA_DIR', pmdocs_data_dir_full)

pmdocs_config_h = configure_file(
  input: 'config.hpp.in',
  output: 'pmdocs_config.hpp',
  configuration: pmdocs_config,
)

cli11_dep = dependency('CLI11', required: false)
if not cli11_dep.found()
  cli11_dep = dependency('cli11', required: false)
endif
if not cli11_dep.found()
  cli11_dep = dependency('CLI11', method: 'cmake', required: false)
endif
if not cli11_dep.found()
  error('CLI11 dependency not found. Install cli11 and ensure pkgconf/pkg-config or CMake can discover it.')
endif

nlohmann_json_dep = dependency('nlohmann_json', required: false)
if not nlohmann_json_dep.found()
  nlohmann_json_dep = dependency('nlohmann_json', method: 'cmake', required: false)
endif
if not nlohmann_json_dep.found()
  nlohmann_json_dep = dependency('nlohmann-json', required: false)
endif
if not nlohmann_json_dep.found()
  error('nlohmann-json dependency not found. Install nlohmann-json/nlohmann-json3-dev.')
endif

doctest_dep = dependency('doctest', required: false)
if not doctest_dep.found()
  doctest_dep = dependency('doctest', method: 'cmake', required: false)
endif
if not doctest_dep.found()
  error('doctest dependency not found. Install doctest/doctest-dev.')
endif

curl_dep = dependency('libcurl', required: false)
if not curl_dep.found()
  curl_dep = dependency('CURL', method: 'cmake', required: false)
endif
if not curl_dep.found()
  error('libcurl dependency not found. Install libcurl4-openssl-dev on Debian/Ubuntu or curl on Homebrew.')
endif

openssl_dep = dependency('openssl', version: '>=3.0', required: false)
if not openssl_dep.found()
  openssl_dep = dependency('OpenSSL', version: '>=3.0', method: 'cmake', required: false)
endif
if not openssl_dep.found()
  error('OpenSSL 3 dependency not found. Install libssl-dev on Debian/Ubuntu or openssl@3 on Homebrew.')
endif

tomlplusplus_dep = dependency('tomlplusplus', version: '>=3.0', required: false)
if not tomlplusplus_dep.found()
  tomlplusplus_dep = dependency('tomlplusplus', version: '>=3.0', method: 'cmake', modules: ['tomlplusplus::tomlplusplus'], required: false)
endif
if not tomlplusplus_dep.found()
  error('toml++ (tomlplusplus >= 3.0) dependency not found. Install libtomlplusplus-dev on Debian/Ubuntu or tomlplusplus on Homebrew.')
endif

pmdocs_include_dirs = include_directories('include')
pmdocs_deps = [
  cli11_dep,
  curl_dep,
  nlohmann_json_dep,
  openssl_dep,
  tomlplusplus_dep,
]

# The vendored payload-markdown directive spec, embedded so `pmdocs facts`
# reads docs tables with the kinds and grammar it was tested against.
pmdocs_pm_contract_dir = meson.project_source_root() / 'contracts' / 'payload-markdown'
# The Python Meson itself runs on, so no separate python3 is needed to build.
pmdocs_python = import('python').find_installation()
pmdocs_directive_spec_h = custom_target(
  'directive_spec_data.hpp',
  input: files('..' / 'contracts' / 'payload-markdown' / 'directive-spec.json'),
  output: 'directive_spec_data.hpp',
  command: [pmdocs_python, files('tools/embed_resource.py'), '@INPUT@', '@OUTPUT@', 'kDirectiveSpecJson'],
)

pmdocs_sources = files(
  'src/cli.cpp',
  'src/directive_spec.cpp',
  'src/docs.cpp',
  'src/docs_blocks.cpp',
  'src/docs_table.cpp',
  'src/facts.cpp',
  'src/inline_directives.cpp',
  'src/markdown_inline.cpp',
  'src/sync_contract.cpp',
)

pmdocs_lib = static_library(
  'pmdocs_core',
  pmdocs_sources,
  pmdocs_config_h,
  pmdocs_directive_spec_h,
  dependencies: pmdocs_deps,
  include_directories: pmdocs_include_dirs,
)

pmdocs_exe = executable(
  'pmdocs',
  files('src/main.cpp'),
  include_directories: pmdocs_include_dirs,
  link_with: pmdocs_lib,
  install: true,
)

pmdocs_test_exe = executable(
  'pmdocs_tests',
  files('tests/cli_tests.cpp'),
  dependencies: [
    doctest_dep,
    nlohmann_json_dep,
  ],
  include_directories: pmdocs_include_dirs,
  link_with: pmdocs_lib,
)

pmdocs_contract_test_exe = executable(
  'pmdocs_contract_tests',
  files('tests/contract_tests.cpp'),
  dependencies: [
    doctest_dep,
    nlohmann_json_dep,
  ],
  include_directories: pmdocs_include_dirs,
  link_with: pmdocs_lib,
)

pmdocs_docs_table_test_exe = executable(
  'pmdocs_docs_table_tests',
  files('tests/docs_table_tests.cpp'),
  dependencies: [
    doctest_dep,
    nlohmann_json_dep,
  ],
  include_directories: pmdocs_include_dirs,
  link_with: pmdocs_lib,
)

pmdocs_facts_test_exe = executable(
  'pmdocs_facts_tests',
  files('tests/facts_tests.cpp'),
  dependencies: [
    doctest_dep,
    nlohmann_json_dep,
  ],
  include_directories: pmdocs_include_dirs,
  link_with: pmdocs_lib,
)

pmdocs_contract_vectors_dir = meson.project_source_root() / 'contracts' / 'vectors'
pmdocs_contract_test_env = environment()
pmdocs_contract_test_env.set('PMDOCS_CONTRACT_VECTORS_DIR', pmdocs_contract_vectors_dir)

pmdocs_test_env = environment()
pmdocs_test_env.set('PMDOCS_DATA_DIR', meson.project_source_root())
pmdocs_docs_fixture = meson.project_source_root() / 'dev' / 'docs-fixtures' / 'basic'
pmdocs_project_fixture = meson.project_source_root() / 'dev' / 'docs-fixtures' / 'project'

test('pmdocs help', pmdocs_exe, args: ['--help'])
test('pmdocs version', pmdocs_exe, args: ['--version'])
test('pmdocs doctor', pmdocs_exe, args: ['doctor'], env: pmdocs_test_env)
test('pmdocs install skill help', pmdocs_exe, args: ['install', 'skill', '--help'], env: pmdocs_test_env)
test('pmdocs install skill dry-run', pmdocs_exe, args: ['install', 'skill', '--agent', 'codex', '--dry-run'], env: pmdocs_test_env)
test('pmdocs install routes help', pmdocs_exe, args: ['install', 'routes', '--help'], env: pmdocs_test_env)
test('pmdocs skill install help', pmdocs_exe, args: ['skill', 'install', '--help'], env: pmdocs_test_env)
test('pmdocs skill install dry-run', pmdocs_exe, args: ['skill', 'install', '--dry-run'], env: pmdocs_test_env)
test('pmdocs validate fixture', pmdocs_exe, args: ['validate', pmdocs_docs_fixture, '--source', 'payload-markdown-docs'])
test('pmdocs manifest fixture', pmdocs_exe, args: ['manifest', pmdocs_docs_fixture, '--source', 'payload-markdown-docs'])
test('pmdocs plan fixture', pmdocs_exe, args: ['plan', pmdocs_docs_fixture, '--source', 'payload-markdown-docs'])
test('pmdocs validate project fixture', pmdocs_exe, args: ['validate', pmdocs_project_fixture, '--source', 'payload-markdown-docs', '--no-skills'])
test('pmdocs manifest project fixture', pmdocs_exe, args: ['manifest', pmdocs_project_fixture, '--source', 'payload-markdown-docs', '--no-skills'])
test('pmdocs unit tests', pmdocs_test_exe)
test('pmdocs contract vectors', pmdocs_contract_test_exe, env: pmdocs_contract_test_env)

pmdocs_docs_table_test_env = environment()
pmdocs_docs_table_test_env.set('PMDOCS_PM_CONTRACT_DIR', pmdocs_pm_contract_dir)
pmdocs_facts_fixture_docs = meson.project_source_root() / 'dev' / 'docs-fixtures' / 'facts' / 'docs'
test('pmdocs facts check fixture', pmdocs_exe, args: ['facts', 'check', '--docs', pmdocs_facts_fixture_docs])
test('pmdocs facts ls fixture', pmdocs_exe, args: ['facts', 'ls', 'cli:', '--docs', pmdocs_facts_fixture_docs])
test('pmdocs facts export fixture', pmdocs_exe, args: ['facts', 'export', '--docs', pmdocs_facts_fixture_docs])
test('pmdocs facts fill dry-run fixture', pmdocs_exe, args: ['facts', 'fill', '--dry-run', '--docs', pmdocs_facts_fixture_docs])
test('pmdocs facts unused fixture', pmdocs_exe, args: ['facts', 'unused', '--docs', pmdocs_facts_fixture_docs])
test('pmdocs facts unit tests', pmdocs_facts_test_exe)
test('pmdocs docs-table vectors', pmdocs_docs_table_test_exe, env: pmdocs_docs_table_test_env)

summary(
  {
    'CLI11': cli11_dep.found(),
    'libcurl': curl_dep.version(),
    'nlohmann_json': nlohmann_json_dep.found(),
    'OpenSSL': openssl_dep.version(),
    'toml++': tomlplusplus_dep.version(),
    'doctest': doctest_dep.found(),
  },
  section: 'Native CLI dependencies',
)
