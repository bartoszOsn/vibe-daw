#pragma once

namespace vibe::commands
{
/**
    What a caller (one RPC connection) may do (T-024, PRD §3 autonomy levels, ARCHITECTURE §7).

    - `full`: every command (default for in-process callers and connections without `?access=`).
    - `read`: only commands whose schema flag `mutates` is false (queries and analysis). Commands with
      `mutates: true` fail with `permission_denied` before they run.

    Which commands are `mutates: true` follows the ADR-021 rule: anything that changes the project, writes a
    file at a caller-chosen path, changes engine settings or devices, or controls transport or recording.
*/
enum class AccessLevel
{
    full,
    read,
};
} // namespace vibe::commands
