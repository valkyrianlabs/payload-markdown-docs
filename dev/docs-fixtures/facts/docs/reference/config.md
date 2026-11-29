# Configuration

::docs-table[Transfer]{kind="fields" from="config:"}
| Key | Value | Meaning |
| --- | --- | --- |
| `transfer.max_parts_in_flight` | `4` | Parts uploaded at once. |
| `transfer.max_part_bytes` | `67108864` | Largest part sent in one request. |

:::entry[Server host]{fact="config:server.host" value="localhost"}
The host the server listens on.
:::
