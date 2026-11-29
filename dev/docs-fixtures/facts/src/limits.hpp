// Fixture source with fact markers for the built-in scanner.
#pragma once

inline constexpr unsigned max_parts_in_flight = 4;  // @fact config:transfer.max_parts_in_flight summary="Parts uploaded at once."
inline constexpr auto max_part_bytes = 64ull << 20;  // @fact config:transfer.max_part_bytes default=67108864
inline const char* default_host = "localhost";      // @fact config:server.host
