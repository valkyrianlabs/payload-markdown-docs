# Configuration

::docs-table[Transfer]{kind="fields" from="config:"}
| Key | Default | Meaning |
| --- | --- | --- |
| `transfer.max_parts_in_flight` | `4` | Parts uploaded at once. |
| `transfer.max_part_bytes` | `67108864` | Largest part sent in one request. |

:::entry[Server host]{fact="config:server.host" default="localhost"}
The host the server listens on.
:::

By default the server listens on :fact[`localhost`]{id="config:server.host" field="default"}
and uploads :fact[4]{id="config:transfer.max_parts_in_flight" field="default"} parts at once.
