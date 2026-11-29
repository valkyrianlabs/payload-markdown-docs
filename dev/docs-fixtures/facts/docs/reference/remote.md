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
