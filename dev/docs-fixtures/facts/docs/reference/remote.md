# orbit remote create

`orbit remote create <name>` adds a remote. `--dry-run` is documented here
but not in the registry yet, so its row is marked as the author's (`fact` = `-`).

::docs-table[orbit remote create]{kind="options" from="cli:remote create" omit="--json" complete}
| Option | Type | Default | Range | Summary | fact |
| --- | --- | --- | --- | --- | --- |
| `--quota <size>` | `size` | — | | Storage quota. | |
| `--yes` | `flag` | `false` | | Skip the prompt in scripts. | |
| `--retries` | `n` | `3` | `1..20` | | |
| `--dry-run` | `flag` | | | Print what would happen. | - |

Retries at a glance (a plain table, bound cell by cell):

| Setting | Value |
| --- | --- |
| Retries | :fact[`3`]{id="cli:remote create --retries" field="default"} |
| Range | :fact[1..20]{id="cli:remote create --retries" field="range"} |
