// UI-to-MCP parity check (T-025, PRD §8 "every UI operation is available through MCP").
//
// Static analysis with the TypeScript compiler API (type checker, not regex) over the UI program
// (ui/tsconfig.json). It collects every engine command the UI can send and fails, naming the command,
// when one is unknown to schema/commands/ or has `mcp: false` there. It also rejects raw WebSocket use
// outside the typed client (src/engine/rpcClient.ts), so no call can bypass the check.
//
// The only exception are `subscriptions` below: they only start and stop notifications.
//
// What counts as a command call:
// - `EngineClient.call(method, ...)` (any receiver, also `client["call"](...)`; resolved by signature).
// - `batchEntry(method, params)` (src/engine/batch.ts): the inner commands of an edit.batch.
// - An object literal whose contextual type is the generated `BatchCommand` (e.g. `{ method: "clip.move" }`
//   in a `BatchCommand[]`): also an edit.batch entry.
// The method argument must have a statically known type: a string literal or a union of string literals
// (a type parameter counts through its constraint, e.g. `<N extends "transport.play" | "transport.stop">`).
// A method typed `string` or the whole `CommandName` is reported as dynamic, and so is any use of
// `EngineClient.call` / `batchEntry` other than a direct call (`const f = client.call`, `.bind`, ...).
//
// Limits (documented in ui/README.md): batch entries built as untyped objects (`const e = { method: x }`
// without a `BatchCommand` annotation) and values cast through `as`/`unknown` are not seen; the check
// trusts the declared types of the program. Only ui/src is analysed (e2e tests act as the agent).
//
// Usage: node --experimental-strip-types scripts/mcpParity.ts [--schema <schemaDir>] [files...]
// Without files it analyses the UI program; exit code 1 and one line per problem when the check fails.
// This file has no relative imports so that Node can run it directly with type stripping.
import { readdirSync, readFileSync } from "node:fs";
import { dirname, join, relative, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import ts from "typescript";

/** How a command call was found. */
export type CallKind = "call" | "batchEntry" | "BatchCommand";

export interface CommandCall {
  method: string;
  kind: CallKind;
  /** Path relative to the UI package (forward slashes). */
  file: string;
  line: number;
}

export type FindingKind = "dynamic-method" | "escaping-reference" | "raw-websocket";

/** A construct that the check cannot verify or that bypasses the typed client. */
export interface Finding {
  kind: FindingKind;
  file: string;
  line: number;
  detail: string;
}

export interface Analysis {
  calls: CommandCall[];
  findings: Finding[];
}

export interface SchemaCommand {
  name: string;
  mcp: boolean;
  /** Whether it can change state. */
  mutates: boolean;
  /** Path of the command file relative to the schema directory. */
  file: string;
}

/**
 * Commands the UI may use although they are `mcp: false`, with the command that gives an agent the same data. Only for
 * commands that start or stop engine notifications: a tool call has one answer and cannot receive a stream. Never for
 * anything that does something in the engine. The check refuses an entry with `mutates: true`, and one whose
 * counterpart is not a query with `mcp: true`.
 */
export const subscriptions: ReadonlyMap<string, string> = new Map([
  ["live.watch", "live.getData"],
  ["live.unwatch", "live.getData"],
]);

const here = dirname(fileURLToPath(import.meta.url));
/** The UI package directory (ui/). */
export const uiDir = resolve(here, "..");
/** The command schema directory (schema/). */
export const schemaDir = resolve(uiDir, "..", "schema");

/** Files that make up the typed client: the only place allowed to use WebSocket directly. */
const clientFile = "src/engine/rpcClient.ts";
const batchFile = "src/engine/batch.ts";

function normalize(path: string): string {
  return resolve(path).replaceAll("\\", "/");
}

function relativeToUi(path: string): string {
  return relative(uiDir, path).replaceAll("\\", "/");
}

/** Reads schema/commands/*.json: command name -> mcp flag. */
export function loadSchemaCommands(dir: string = schemaDir): Map<string, SchemaCommand> {
  const commandsDir = join(dir, "commands");
  const commands = new Map<string, SchemaCommand>();
  for (const entry of readdirSync(commandsDir).sort()) {
    if (!entry.endsWith(".json")) continue;
    const json: unknown = JSON.parse(readFileSync(join(commandsDir, entry), "utf8"));
    if (typeof json !== "object" || json === null) throw new Error(`${entry}: not a JSON object`);
    const { name, mcp, mutates } = json as { name?: unknown; mcp?: unknown; mutates?: unknown };
    if (typeof name !== "string" || typeof mcp !== "boolean")
      throw new Error(`${entry}: needs a string "name" and a boolean "mcp"`);
    commands.set(name, { name, mcp, mutates: mutates !== false, file: `commands/${entry}` });
  }
  return commands;
}

function loadProgram(rootFiles: readonly string[] | undefined): ts.Program {
  const configPath = join(uiDir, "tsconfig.json");
  const parsed = ts.getParsedCommandLineOfConfigFile(configPath, undefined, {
    ...ts.sys,
    onUnRecoverableConfigFileDiagnostic: (diagnostic) => {
      throw new Error(ts.flattenDiagnosticMessageText(diagnostic.messageText, "\n"));
    },
  });
  if (parsed === undefined) throw new Error(`cannot read ${configPath}`);
  const files = rootFiles?.map((file) => resolve(file)) ?? parsed.fileNames;
  return ts.createProgram({ rootNames: files, options: parsed.options });
}

/** The declaration node of a symbol, following import aliases. */
function declarationOf(checker: ts.TypeChecker, symbol: ts.Symbol | undefined): ts.Declaration | undefined {
  if (symbol === undefined) return undefined;
  const target = symbol.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(symbol) : symbol;
  return target.valueDeclaration ?? target.declarations?.[0];
}

/** The full CommandName union (`keyof CommandMap`) means "any command": the method is chosen at run time. */
function isAnyCommand(type: ts.Type): boolean {
  return type.aliasSymbol?.name === "CommandName" || (type.flags & ts.TypeFlags.Index) !== 0;
}

/** String literal values of a method argument's type, or undefined when it is not statically known. */
function methodNames(checker: ts.TypeChecker, expression: ts.Expression): string[] | undefined {
  let type = checker.getTypeAtLocation(expression);
  if (type.flags & ts.TypeFlags.TypeParameter) {
    // The declared constraint names the CommandName alias, which the resolved constraint loses.
    const declaration = type.getSymbol()?.declarations?.find(ts.isTypeParameterDeclaration);
    const declared = declaration?.constraint;
    if (declared === undefined) return undefined;
    if (ts.isTypeReferenceNode(declared)) {
      const name = declarationOf(checker, checker.getSymbolAtLocation(declared.typeName));
      if (name !== undefined && ts.isTypeAliasDeclaration(name) && name.name.text === "CommandName")
        return undefined;
    }
    if (isAnyCommand(checker.getTypeFromTypeNode(declared))) return undefined;
    const constraint = checker.getBaseConstraintOfType(type);
    if (constraint === undefined) return undefined;
    type = constraint;
  }
  if (isAnyCommand(type)) return undefined;
  const members = type.isUnion() ? type.types : [type];
  const names: string[] = [];
  for (const member of members) {
    if (!member.isStringLiteral()) return undefined;
    names.push(member.value);
  }
  return names;
}

/** Whether `node` (an identifier naming a function) is the callee of a call expression. */
function isCallee(node: ts.Node): boolean {
  let current: ts.Node = node;
  while (
    (ts.isPropertyAccessExpression(current.parent) && current.parent.name === current) ||
    (ts.isElementAccessExpression(current.parent) && current.parent.argumentExpression === current) ||
    ts.isParenthesizedExpression(current.parent) ||
    ts.isNonNullExpression(current.parent)
  ) {
    current = current.parent;
  }
  return ts.isCallExpression(current.parent) && current.parent.expression === current;
}

function isWebSocketLibDeclaration(declaration: ts.Declaration | undefined): boolean {
  if (declaration === undefined) return false;
  if (!declaration.getSourceFile().hasNoDefaultLib) return false; // lib.*.d.ts only
  let node: ts.Node | undefined = declaration;
  while (node !== undefined) {
    if (
      (ts.isInterfaceDeclaration(node) || ts.isVariableDeclaration(node)) &&
      node.name.getText() === "WebSocket"
    )
      return true;
    node = node.parent;
  }
  return false;
}

/**
 * Collects the command calls of the UI program (or of `rootFiles`, e.g. test fixtures, compiled with the
 * UI compiler options) and the findings that make the check fail regardless of the schema.
 */
export function analyzeUi(rootFiles?: readonly string[]): Analysis {
  const program = loadProgram(rootFiles);
  const checker = program.getTypeChecker();
  const uiRoot = `${normalize(uiDir)}/`;
  const clientPath = normalize(join(uiDir, clientFile));
  const batchPath = normalize(join(uiDir, batchFile));

  const clientSource = program.getSourceFile(clientPath);
  const batchSource = program.getSourceFile(batchPath);
  let callMethod: ts.Declaration | undefined;
  let batchEntryFn: ts.Declaration | undefined;
  clientSource?.forEachChild((node) => {
    if (ts.isClassDeclaration(node) && node.name?.text === "EngineClient")
      callMethod = node.members.find((m) => ts.isMethodDeclaration(m) && m.name.getText() === "call");
  });
  batchSource?.forEachChild((node) => {
    if (ts.isFunctionDeclaration(node) && node.name?.text === "batchEntry") batchEntryFn = node;
  });
  if (rootFiles === undefined && (callMethod === undefined || batchEntryFn === undefined))
    throw new Error(`EngineClient.call (${clientFile}) or batchEntry (${batchFile}) not found`);

  const calls: CommandCall[] = [];
  const findings: Finding[] = [];

  for (const source of program.getSourceFiles()) {
    const fileName = normalize(source.fileName);
    if (source.isDeclarationFile || !fileName.startsWith(uiRoot) || fileName.includes("/node_modules/"))
      continue;
    const file = relativeToUi(fileName);
    const isClient = fileName === clientPath;
    const lineOf = (node: ts.Node): number => source.getLineAndCharacterOfPosition(node.getStart()).line + 1;
    const report = (kind: FindingKind, node: ts.Node, detail: string): void => {
      findings.push({ kind, file, line: lineOf(node), detail });
    };
    const collect = (
      kind: CallKind,
      node: ts.Node,
      method: ts.Expression | undefined,
      what: string,
    ): void => {
      const names = method === undefined ? undefined : methodNames(checker, method);
      if (names === undefined) {
        report(
          "dynamic-method",
          node,
          `${what}: the command name is not statically known (${node.getText()})`,
        );
        return;
      }
      for (const name of names) calls.push({ method: name, kind, file, line: lineOf(node) });
    };

    const visit = (node: ts.Node): void => {
      if (ts.isCallExpression(node)) {
        const declaration = checker.getResolvedSignature(node)?.declaration;
        if (declaration !== undefined && declaration === callMethod)
          collect("call", node, node.arguments[0], "EngineClient.call");
        else if (declaration !== undefined && declaration === batchEntryFn)
          collect("batchEntry", node, node.arguments[0], "batchEntry");
        else if (
          !isClient &&
          ts.isPropertyAccessExpression(node.expression) &&
          node.expression.name.text === "send"
        ) {
          const symbol = checker.getSymbolAtLocation(node.expression.name);
          if (isWebSocketLibDeclaration(declarationOf(checker, symbol)))
            report("raw-websocket", node, "WebSocket.send outside the typed client (use EngineClient.call)");
        }
      } else if (ts.isNewExpression(node) && !isClient) {
        const signature = checker.getResolvedSignature(node);
        const created = signature === undefined ? undefined : checker.getReturnTypeOfSignature(signature);
        if (created !== undefined && isWebSocketLibDeclaration(declarationOf(checker, created.getSymbol())))
          report("raw-websocket", node, "new WebSocket outside the typed client (use EngineClient)");
      } else if (
        ts.isIdentifier(node) &&
        !ts.isImportSpecifier(node.parent) &&
        !ts.isExportSpecifier(node.parent)
      ) {
        const declaration = declarationOf(checker, checker.getSymbolAtLocation(node));
        const isTarget =
          declaration !== undefined && (declaration === callMethod || declaration === batchEntryFn);
        const isOwnName =
          declaration !== undefined &&
          (declaration as ts.NamedDeclaration).name === node &&
          declaration.parent !== undefined;
        if (isTarget && !isOwnName && !isCallee(node))
          report(
            "escaping-reference",
            node,
            `${node.text} used other than as a direct call (${node.parent.getText()})`,
          );
      } else if (ts.isObjectLiteralExpression(node) && !isInside(node, batchEntryFn)) {
        const contextual = checker.getContextualType(node);
        if (
          contextual?.getSymbol()?.name === "BatchCommand" ||
          contextual?.aliasSymbol?.name === "BatchCommand"
        ) {
          const property = node.properties.find((p) => p.name?.getText() === "method");
          const value =
            property === undefined
              ? undefined
              : ts.isPropertyAssignment(property)
                ? property.initializer
                : ts.isShorthandPropertyAssignment(property)
                  ? property.name
                  : undefined;
          collect("BatchCommand", node, value, "BatchCommand literal");
        }
      }
      node.forEachChild(visit);
    };
    source.forEachChild(visit);
  }
  return { calls, findings };
}

function isInside(node: ts.Node, container: ts.Node | undefined): boolean {
  if (container === undefined) return false;
  return (
    node.getSourceFile() === container.getSourceFile() &&
    node.pos >= container.pos &&
    node.end <= container.end
  );
}

/** Whether `command` is a listed subscription, and an agent can query the same data. */
function hasAgentCounterpart(command: SchemaCommand, commands: ReadonlyMap<string, SchemaCommand>): boolean {
  if (command.mutates) return false;
  const counterpart = commands.get(subscriptions.get(command.name) ?? "");
  return counterpart !== undefined && counterpart.mcp && !counterpart.mutates;
}

/** One line per problem: unknown commands, `mcp: false` commands and findings. Empty when the check passes. */
export function parityProblems(analysis: Analysis, commands: ReadonlyMap<string, SchemaCommand>): string[] {
  const problems: string[] = [];
  for (const call of analysis.calls) {
    const command = commands.get(call.method);
    const where = `${call.file}:${String(call.line)}`;
    if (command === undefined)
      problems.push(
        `${where}: unknown command "${call.method}" (${call.kind}): no schema/commands/${call.method}.json`,
      );
    else if (!command.mcp && !hasAgentCounterpart(command, commands))
      problems.push(
        `${where}: command "${call.method}" (${call.kind}) has mcp: false in schema/${command.file}; ` +
          "every UI operation must be available through MCP",
      );
  }
  for (const finding of analysis.findings)
    problems.push(`${finding.file}:${String(finding.line)}: ${finding.kind}: ${finding.detail}`);
  return problems;
}

function main(argv: readonly string[]): number {
  const args = [...argv];
  let dir = schemaDir;
  const schemaIndex = args.indexOf("--schema");
  if (schemaIndex >= 0) {
    const value = args[schemaIndex + 1];
    if (value === undefined) throw new Error("--schema needs a directory");
    dir = resolve(value);
    args.splice(schemaIndex, 2);
  }
  const analysis = analyzeUi(args.length > 0 ? args : undefined);
  const problems = parityProblems(analysis, loadSchemaCommands(dir));
  const methods = [...new Set(analysis.calls.map((call) => call.method))].sort();
  if (problems.length > 0) {
    for (const problem of problems) console.error(`mcp-parity: ${problem}`);
    console.error(`mcp-parity: FAILED (${String(problems.length)} problem(s))`);
    return 1;
  }
  const available = methods.filter((name) => !subscriptions.has(name));
  console.log(
    `mcp-parity: OK, the UI uses ${String(available.length)} commands, all with mcp: true: ${available.join(", ")}`,
  );
  return 0;
}

const entry = process.argv[1];
if (entry !== undefined && import.meta.url === pathToFileURL(resolve(entry)).href) {
  process.exitCode = main(process.argv.slice(2));
}
