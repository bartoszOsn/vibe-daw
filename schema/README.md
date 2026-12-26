# Command schema

Single source of truth for every engine command (see `docs/ARCHITECTURE.md` §3). The build generates
C++ and TypeScript types from these files; nothing generated is checked in.

## Layout

| Path | Contents |
|---|---|
| `commands/<name>.json` | One command per file; file name = command name (`track.create.json`) |
| `notifications/<name>.json` | One engine -> client notification per file (`project.changed.json`) |
| `types/<Name>.json` | Shared object/enum types, referenced with `{"$ref": "../types/<Name>.json"}` |
| `codegen/generate.py` | Generator (Python 3.10+, standard library only) |
| `codegen/test_generate.py` | Generator unit tests |
| `ts/` | TypeScript package `@vibe-daw/schema` (`ts/generated/` is gitignored) |

## Command file

```json
{
  "name": "project.get",
  "description": "Shown to agents (MCP tool description) and used as doc comment.",
  "details": "Optional: rare cases and background, only shown when an agent asks (describe_tool).",
  "undoable": false,
  "mutates": false,
  "mcp": true,
  "params": { "type": "object", "properties": {}, "additionalProperties": false },
  "result": { "$ref": "../types/Project.json" }
}
```

`undoable`: the command is one undo step. `mutates`: the command can change project state; after it
succeeds the RPC server broadcasts `project.changed` (see below). Every undoable command must set
`mutates: true`; non-undoable commands that change state (`project.new`, `edit.undo`, `edit.redo`) set it
too. Queries (`project.get`) set `mutates: false`.

`mutates` is also the permission flag (T-024): a client that connects with `?access=read`
(`ws://127.0.0.1:7653/?access=read`) can run only `mutates: false` commands; every other command fails with
`permission_denied` (-32012, `data.method`). Rule (ADR-021): `mutates: true` if the command changes the
project, writes a file at a caller-chosen path, changes engine settings or devices, or starts/stops
transport or recording. Writing engine-owned temp/cache files does not count. Neither do live notes (`track.noteOn`,
`track.noteOff`, `track.playNote`, T-125): they only make sound. Watching and measuring live data (`live.watch`, `live.getData`, T-127) only reads.
Sample previews (`samples.startPreview`, ..., T-149) only make sound, too. A read-only client may name only files in the
sample folders there and in `analysis.analyzeFile`; links that lead out of them do not count as inside.

### Text for agents

The MCP tool list (names, descriptions, params schemas) is in the context of every agent for the whole session, so its
size is limited (T-192). `mcp-server/test/toolList.test.ts` fails above **2048 characters per description**, **6 KB per
tool** or **240 KB in total**. Some clients cut a longer description without telling the agent. Rules for a new command:

- `description`: what it does, units, ranges, defaults, side effects, undo and errors: all that a correct ordinary call
  needs. Mention a parameter's meaning once, at the parameter.
- `details` (optional): rare cases, exact timing, file formats, background. An agent reads it with the MCP tool
  `describe_tool`; the description then ends with a pointer to it. Nothing that prevents a wrong call or a loss of work
  belongs only here.
- Name other commands by their command name (`notes.list`): the MCP server writes the tool name (`list_notes`) instead.
  A name in double quotes (`"notes.list"`) is a value and stays. Write no shorthand such as `edit.undo/redo` or `clip.*`
  (only `edit.batch` does, because its entries take command names).
- The MCP server shortens some results (T-208, `mcp-server/src/shortResults.ts`): a new command that returns a changed
  `Track` belongs into `COMMANDS_WITHOUT_CLIPS` there (a test asks for the decision). `batch_edit` has its own description,
  in `mcp-server/src/batchEdit.ts`: update it when `edit.batch` accepts other commands.
- Do not list the result fields in the description: a line "Returns {clip: Clip}." is generated from `result`. The result
  schema itself is not in the tool list, an agent looks up its types with `describe_tool`. So explain in the
  `description` only what an agent has to know about the result without asking.
- Over the budget: shorten first. Raising a limit needs an ADR.

## Notification file

Notifications are JSON-RPC 2.0 notifications (no `id`) that the engine sends to every connected client
(`live.*`: only to the clients that asked for them).
File: `{"name", "description", "params"}`; `params` follows the same rules as command params and
generates `<Notification>Params` (`project.changed` → `ProjectChangedParams`). A notification may not
share a name with a command.

`project.changed` is sent after every successful command with `mutates: true`, whichever client sent it
(and also for JSON-RPC notifications, which get no response). Params: `cause` (the command name),
`version` (counter, +1 per change since engine start, so a client can detect gaps) and `project` (the
`project.get` snapshot after the change; absent when no project is open) and, only when the engine changed the
project on its own between commands (T-110), `reason` (`{code, message}`, e.g. `devicesChanged` when a device-list
rebuild discarded a recording). A finer-grained diff may be added later as an additional optional field.

`mixer.meters` (T-050) is sent to every client about 20 times per second while the transport plays (never
while stopped); its params are the `mixer.getMeters` result (`MixerMeters`: a post-fader meter per track and
the master output meter, levels in dBFS with -160 = -inf). Clients that do not show meters can ignore it.

`transport.recordingProgress` (T-073) is sent at the same rate while a recording runs (transport.record until the take
is stopped, including the count-in; never otherwise): `startBeat`, `currentBeat` (the playhead; below startBeat during
the count-in) and `takes` (per recorded track `{trackId, start, end}`: the range recorded so far; MIDI tracks also carry `notes`, the
notes recorded so far, T-074), so a client can draw the clips growing. The finished clips arrive with the project.changed of the command that finished the take; a
take the engine ended by itself (or a recording that could not start) is announced by a project.changed with cause
`transport.record`.

`transport.buttonRefused` (T-190) is sent when a transport button of a MIDI keyboard could not do its command (`command`,
`code`, `reason`, `message`, as in the error of a call), because no client called the command and would get the error.

`live.data` (T-127) is sent only to clients that watch a device or track with `live.watch`, about 30 times per second:
input and output spectrum, peak levels and the compressor's gain reduction, for the graphs of the device panels. A slow
client misses messages instead of being disconnected. `live.ended` tells it that its watch ended because the target or the
project went away. `live.watch` and `live.unwatch` have `mcp: false`: an MCP tool call cannot receive a stream. Their
counterpart for agents is the query `live.getData`: the same data of one target, measured once.

`samples.previewEnded` (T-149) tells every client that a sample preview is over, and why (played to its end, stopped,
replaced by another one, audio device changed, file no longer readable). The position while it plays is in the query
`samples.getPreview`.

`params` and `result` are JSON Schema objects (or a `$ref` to a shared object type). Supported keywords:
`type` (object, string, number, integer, boolean, array, or `["string", "null"]`), `properties`, `required`,
`additionalProperties` (boolean only; `false` makes parsing reject unknown properties), `items`,
`enum` (strings), `$ref` (relative file path, no fragments; `description` may sit next to it, and `enum` with the values of a shared enum that this command
accepts: only documentation, the generated type stays the shared one and the handler rejects the others),
`minimum`/`maximum` (number/integer fields, enforced when parsing), `title`, `description`,
`default`/`examples` (documentation only — handlers apply defaults). Anything else is an error.
A property `{"type": "object", "additionalProperties": true}` without `properties` (and without `title`) is a
free-form object: any JSON object is accepted and kept as is (C++ `nlohmann::json`, TypeScript `object`);
`edit.batch` uses it for the params and results of the commands it runs.

Naming: params/result types are `<Command>Params` / `<Command>Result` (`project.get` →
`ProjectGetParams`); inline nested objects and enums are `<Parent><Property>` unless they set `title`;
shared types use their `title` (or file name). Properties not in `required` are `std::optional` in C++
and `?:` in TypeScript. Type titles and command names may not map to identifiers the generator itself
emits (`SchemaError`, `CommandInfo`, `CommandMap`, `JsonSchema`, ... see `RESERVED_TYPE_NAMES`).

Parsing (`from_json`): an optional property sent as `null` is treated as absent (a required one may not
be `null`). The exception is an optional property of type `["string", "null"]`, where `null` is a value of its own
(`track.move` `parentId`: no group); it is `std::optional<std::optional<std::string>>` in C++ (outer: given) and
`string | null` in TypeScript. An integer field accepts a number with no fractional part such as `4.0` and rejects `4.5`.
Text may be any Unicode; C++ string literals hold its UTF-8 bytes as escapes, so the generated C++ is
pure ASCII.

## Generated code

- C++ (`build/<preset>/schema/generated/`, library `vibe::schema`, namespace `vibe::schema`): structs,
  enums with `toString`, nlohmann::json `to_json`/`from_json` (throws `vibe::schema::SchemaError` naming
  the JSON path), `commands::<Command>` traits (`name`, `undoable`, `mcp`, `Params`, `Result`),
  `commands::All`, `notifications::<Notification>` traits (`name`, `Params`), `commandRegistry` (sorted by command name, checked by a `static_assert`) and
  `findCommand()`. `vibe/schema/Samples.h` provides deterministic
  sample values for round-trip tests.
- TypeScript (`ts/generated/commands.ts`): interfaces, `CommandMap` (method → `{params, result}`),
  `CommandName`, `CommandParams<N>`, `CommandResult<N>`, `commandNames` and `commandRegistry` with the
  `$ref`-resolved JSON Schemas of params and result (for MCP tool definitions); `resultDocs` and `typeDocs`, the result
  schemas and named types with `#/types/<Name>` references instead (for `describe_tool`); `NotificationMap`,
  `NotificationName`, `NotificationParams<N>` and `notificationRegistry` for notifications.

Adding a command (read "Text for agents" above first): drop a new file into `commands/` and build — CMake re-globs and regenerates both
outputs. Outputs are only rewritten (atomically) when their content changes, so a no-op regeneration
rebuilds nothing. Standalone TS generation: `pnpm codegen`; type check: `pnpm -r typecheck`.
