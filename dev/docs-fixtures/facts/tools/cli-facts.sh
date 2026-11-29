#!/bin/sh
# A tiny project extractor for the fixture: one JSON fact per line on stdout.
# A real one reads the project's own registry (a usage JSON, an OpenAPI file).
set -eu
cat <<'JSON'
{"id":"cli:remote create","kind":"command","summary":"Create a remote.","args":"<name>"}
{"id":"cli:remote create --quota","kind":"option","type":"size","default":null,"summary":"Storage quota.","_source":"src/cli/remote.c:12"}
{"id":"cli:remote create --yes","kind":"option","type":"flag","default":false,"summary":"Skip the confirmation."}
{"id":"cli:remote create --json","kind":"option","type":"flag","summary":"Print JSON."}
{"id":"cli:remote create --retries","kind":"option","type":"n","default":3,"range":"1..20","summary":"How often a request is retried."}
JSON
