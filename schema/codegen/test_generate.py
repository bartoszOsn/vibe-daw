"""Unit tests for the schema code generator (run: python3 -m unittest discover -s schema/codegen)."""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import generate as gen  # noqa: E402

SCHEMA_DIR = Path(__file__).resolve().parent.parent


def command(name: str, params: dict | None = None, result: dict | None = None, **extra: object) -> dict:
    data = {
        "name": name,
        "description": f"{name} command",
        "undoable": True,
        "mutates": True,
        "mcp": False,
        "params": params or {"type": "object", "properties": {}, "additionalProperties": False},
        "result": result or {"type": "object", "properties": {}, "additionalProperties": False},
    }
    data.update(extra)
    return data


class Workspace:
    """A temporary schema/ directory with commands/ and types/."""

    def __init__(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        (self.root / "commands").mkdir()
        (self.root / "types").mkdir()
        (self.root / "notifications").mkdir()

    def add(self, rel: str, data: dict) -> Path:
        path = self.root / rel
        path.write_text(json.dumps(data), encoding="utf-8")
        return path

    def parse(self) -> gen.Model:
        return gen.parse_commands(
            sorted((self.root / "commands").glob("*.json")), sorted((self.root / "notifications").glob("*.json"))
        )

    def close(self) -> None:
        self._tmp.cleanup()


def compile_and_run(model: gen.Model, main_cpp: str, workdir: Path) -> subprocess.CompletedProcess[str] | None:
    """Compiles the generated C++ for ``model`` plus ``main_cpp`` and runs it. Needs VIBE_CODEGEN_CXX (a
    GCC/Clang-style compiler) and VIBE_CODEGEN_INCLUDES ('|'-separated nlohmann/json include dirs), which
    the CTest registration sets; returns None when they are not available."""
    cxx = os.environ.get("VIBE_CODEGEN_CXX")
    includes = [d for d in os.environ.get("VIBE_CODEGEN_INCLUDES", "").split("|") if d]
    if not cxx or not includes or not shutil.which(cxx):
        return None
    gen.generate(model, workdir / "cpp", None)
    (workdir / "main.cpp").write_text(main_cpp, encoding="utf-8")
    exe = workdir / "check"
    cmd = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-o", str(exe), str(workdir / "main.cpp"),
           str(workdir / "cpp" / "src" / "Commands.cpp"), "-I", str(workdir / "cpp" / "include")]
    for d in includes:
        cmd += ["-isystem", d]
    build = subprocess.run(cmd, capture_output=True, text=True)
    if build.returncode != 0:
        raise AssertionError(f"generated C++ does not compile:\n{build.stderr}")
    return subprocess.run([str(exe)], capture_output=True, text=True)


class GeneratorTests(unittest.TestCase):
    def setUp(self) -> None:
        self.ws = Workspace()

    def tearDown(self) -> None:
        self.ws.close()

    def test_seed_schema_parses_and_contains_t005_commands(self) -> None:
        model = gen.parse_commands(sorted((SCHEMA_DIR / "commands").glob("*.json")))
        names = [c.name for c in model.commands]
        self.assertEqual(names, sorted(names))
        for required in ("project.new", "project.get", "edit.undo", "edit.redo"):
            self.assertIn(required, names)

    def test_nested_inline_objects_arrays_enums_and_optional_fields(self) -> None:
        self.ws.add(
            "commands/clip.make.json",
            command(
                "clip.make",
                params={
                    "type": "object",
                    "properties": {
                        "position": {
                            "type": "object",
                            "properties": {"bar": {"type": "integer", "minimum": 1}},
                            "required": ["bar"],
                            "additionalProperties": False,
                        },
                        "notes": {"type": "array", "items": {"type": "number"}},
                        "mode": {"enum": ["a-b", "c"]},
                    },
                    "required": ["position"],
                    "additionalProperties": False,
                },
            ),
        )
        model = self.ws.parse()
        names = [t.name for t in model.named]
        # Dependencies are emitted before the types that use them.
        self.assertLess(names.index("ClipMakeParamsPosition"), names.index("ClipMakeParams"))
        params = model.commands[0].params.target
        self.assertEqual([f.required for f in params.fields], [True, False, False])
        header = gen.generate_cpp_header(model)
        self.assertIn("ClipMakeParamsPosition position;", header)
        self.assertIn("std::optional<std::vector<double>> notes;", header)
        self.assertIn("a_b,", header)
        source = gen.generate_cpp_source(model)
        self.assertIn('if (s == "a-b")', source)
        self.assertIn("checkRange<std::int64_t>", source)
        ts = gen.generate_ts(model)
        self.assertIn("position: ClipMakeParamsPosition;", ts)
        self.assertIn("notes?: readonly number[];", ts)
        self.assertIn('export type ClipMakeParamsMode = "a-b" | "c";', ts)
        self.assertIn('"clip.make": { params: ClipMakeParams; result: ClipMakeResult };', ts)

    def test_nullable_string_tells_null_from_absent(self) -> None:
        nullable = {"type": ["string", "null"]}
        params = {"type": "object", "properties": {"parent": nullable}, "additionalProperties": False}
        self.ws.add("commands/a.b.json", command("a.b", params=params))
        model = self.ws.parse()
        self.assertIn("std::optional<std::optional<std::string>> parent;", gen.generate_cpp_header(model))
        self.assertIn("  parent?: string | null;", gen.generate_ts(model))
        main = """
#include "vibe/schema/Commands.h"
#include "vibe/schema/Samples.h"
int main()
{
    using Params = vibe::schema::ABParams;
    const auto parse = [] (const char* text) { return nlohmann::json::parse (text).get<Params>(); };
    const auto absent = parse ("{}");
    const auto null = parse (R"({"parent": null})");
    const auto given = parse (R"({"parent": "g"})");
    const bool parsed = ! absent.parent && null.parent && ! *null.parent && given.parent && *given.parent == "g";
    const bool written = nlohmann::json (absent).dump() == "{}" && nlohmann::json (null).dump() == R"({"parent":null})"
                         && nlohmann::json (given).dump() == R"({"parent":"g"})";
    const auto sample = vibe::schema::samples::full<Params>();
    return parsed && written && sample.parent && *sample.parent ? 0 : 1;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            run = compile_and_run(model, main, Path(tmp))
        if run is not None:
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

        params["required"] = ["parent"]
        self.ws.add("commands/a.b.json", command("a.b", params=params))
        with self.assertRaises(gen.SchemaError):
            self.ws.parse()
        array = {"type": "object", "properties": {"parents": {"type": "array", "items": nullable}}}
        self.ws.add("commands/a.b.json", command("a.b", params=array))
        with self.assertRaises(gen.SchemaError):
            self.ws.parse()

    def test_ref_to_shared_type_is_generated_once_and_resolved_in_ts_schema(self) -> None:
        self.ws.add(
            "types/Thing.json",
            {"title": "Thing", "type": "object", "properties": {"x": {"type": "string"}}, "required": ["x"]},
        )
        ref = {"$ref": "../types/Thing.json"}
        self.ws.add("commands/thing.get.json", command("thing.get", result=ref))
        self.ws.add(
            "commands/thing.set.json",
            command("thing.set", params={"type": "object", "properties": {"thing": ref}, "required": ["thing"]}),
        )
        model = self.ws.parse()
        self.assertEqual([t.name for t in model.named].count("Thing"), 1)
        self.assertIn("using ThingGetResult = Thing;", gen.generate_cpp_header(model))
        ts = gen.generate_ts(model)
        self.assertIn("export type ThingGetResult = Thing;", ts)
        registry, docs = ts.split("export const resultDocs", 1)
        self.assertNotIn('"$ref"', registry)
        self.assertEqual(model.commands[0].result_schema["properties"], {"x": {"type": "string"}})
        # T-192: the docs keep the references and describe the type once.
        self.assertEqual(model.commands[0].result_doc, {"$ref": "#/types/Thing"})
        self.assertEqual(list(model.type_docs), ["Thing"])
        self.assertEqual(docs.count('"title": "Thing"'), 1)

    def test_t192_enum_next_to_a_ref_narrows_the_schema_but_not_the_type(self) -> None:
        self.ws.add("types/Kind.json", {"title": "Kind", "type": "string", "enum": ["a", "b", "c"]})

        def params(values: object) -> dict:
            return {"type": "object", "properties": {"kind": {"$ref": "../types/Kind.json", "enum": values}}}

        self.ws.add("commands/x.y.json", command("x.y", params=params(["a", "b"])))
        model = self.ws.parse()
        self.assertEqual(model.commands[0].params_schema["properties"]["kind"]["enum"], ["a", "b"])
        self.assertEqual(model.type_docs["Kind"]["enum"], ["a", "b", "c"])
        self.assertIn("std::optional<Kind> kind;", gen.generate_cpp_header(model))
        for values in ([], ["d"], "a", ["a", "a"]):  # repeated value: T-208
            self.ws.add("commands/x.y.json", command("x.y", params=params(values)))
            with self.assertRaisesRegex(gen.SchemaError, "enum next to"):
                self.ws.parse()

    def test_t192_type_docs_keep_the_type_description_and_nested_references(self) -> None:
        self.ws.add("types/In.json", {"title": "In", "description": "inner", "type": "object", "properties": {"x": {"type": "string"}}})
        self.ws.add(
            "types/Out.json",
            {"title": "Out", "type": "object", "properties": {"in": {"$ref": "In.json", "description": "here"}}},
        )
        params = {"type": "object", "properties": {"out": {"$ref": "../types/Out.json"}}}
        self.ws.add("commands/a.b.json", command("a.b", params=params))
        docs = self.ws.parse().type_docs
        self.assertEqual(docs["In"]["description"], "inner")
        self.assertEqual(docs["Out"]["properties"]["in"], {"$ref": "#/types/In", "description": "here"})

    def test_t192_details_are_optional_and_in_the_ts_registry_only(self) -> None:
        self.ws.add("commands/a.b.json", command("a.b", details="A rare case."))
        self.ws.add("commands/a.c.json", command("a.c"))
        model = self.ws.parse()
        self.assertEqual(gen.generate_ts(model).count('details: "A rare case.",'), 1)
        self.assertNotIn("A rare case.", gen.generate_cpp_header(model))
        self.ws.add("commands/a.c.json", command("a.c", details=" "))
        with self.assertRaisesRegex(gen.SchemaError, "'details' must be"):
            self.ws.parse()

    def test_registry_metadata(self) -> None:
        self.ws.add("commands/b.two.json", command("b.two", undoable=False, mutates=False, mcp=True))
        self.ws.add("commands/a.one.json", command("a.one"))
        model = self.ws.parse()
        header = gen.generate_cpp_header(model)
        self.assertIn('CommandInfo{"a.one", "a.one command", true, true, false},', header)
        self.assertIn('CommandInfo{"b.two", "b.two command", false, false, true},', header)
        self.assertIn("static constexpr bool mutates = false;", header)
        self.assertIn("using All = std::tuple<AOne, BTwo>;", header)
        ts = gen.generate_ts(model)
        self.assertIn('export const commandNames = ["a.one", "b.two"] as const', ts)

    def test_registry_is_sorted_by_command_name_with_dotted_prefix_names(self) -> None:
        # File name order is 'project.save.as.json' < 'project.save.json'; the registry must use name order.
        for name in ("project.save", "project.save.as", "project.saveAll"):
            self.ws.add(f"commands/{name}.json", command(name))
        model = self.ws.parse()
        expected = ["project.save", "project.save.as", "project.saveAll"]
        self.assertEqual([c.name for c in model.commands], expected)
        header = gen.generate_cpp_header(model)
        positions = [header.index(f'CommandInfo{{"{n}"') for n in expected]
        self.assertEqual(positions, sorted(positions))
        self.assertIn("using All = std::tuple<ProjectSave, ProjectSaveAs, ProjectSaveAll>;", header)
        self.assertIn("static_assert (std::is_sorted (commandRegistry.begin()", gen.generate_cpp_source(model))
        ts = gen.generate_ts(model)
        self.assertIn('export const commandNames = ["project.save", "project.save.as", "project.saveAll"] as const', ts)

        main = """
#include "vibe/schema/Commands.h"
#include <cstdio>
int main()
{
    int failures = 0;
    for (const char* name : {"project.save", "project.save.as", "project.saveAll"})
    {
        const auto* info = vibe::schema::findCommand (name);
        if (info == nullptr || info->name != name)
        {
            std::printf ("findCommand(%s) failed\\n", name);
            ++failures;
        }
    }
    return failures;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            run = compile_and_run(model, main, Path(tmp))
        if run is None:
            self.skipTest("VIBE_CODEGEN_CXX / VIBE_CODEGEN_INCLUDES not set (set by CTest)")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_non_ascii_and_emoji_text_is_emitted_as_portable_utf8(self) -> None:
        description = 'Zażółć gęślą jaźń \U0001F600 "q" \\ 1\u00e9'
        self.ws.add(
            "commands/a.b.json",
            command(
                "a.b",
                description=description,
                params={
                    "type": "object",
                    "description": "Größe \U0001F3B5",
                    "properties": {"mode": {"enum": ["dur", "moll\u00e9"], "description": "Tonart \U0001F3B9"}},
                    "additionalProperties": False,
                },
            ),
        )
        model = self.ws.parse()
        header = gen.generate_cpp_header(model)
        source = gen.generate_cpp_source(model)
        for text in (header, source, gen.SampleWriter().generate(model)):
            self.assertTrue(text.isascii(), "generated C++ must be pure ASCII")
        self.assertIn("\\360\\237\\230\\200", header)  # U+1F600 as UTF-8 octal escapes
        self.assertIn("U+1F3B5", header)  # in a doc comment
        self.assertEqual(gen.cpp_string('1\u00e92"\\'), '"1\\303\\2512\\"\\\\"')
        self.assertIn(description, gen.generate_ts(model))  # TypeScript keeps the text as is

        expected = ", ".join(str(b) for b in description.encode("utf-8"))
        main = f"""
#include "vibe/schema/Commands.h"
#include <string_view>
int main()
{{
    constexpr unsigned char expected[] = {{{expected}}};
    const std::string_view text = vibe::schema::commandRegistry[0].description;
    if (text.size() != sizeof (expected))
        return 1;
    for (std::size_t i = 0; i < text.size(); ++i)
        if (static_cast<unsigned char> (text[i]) != expected[i])
            return 2;
    return vibe::schema::toString (vibe::schema::ABParamsMode::moll_) == "moll\u00e9" ? 0 : 3;
}}
"""
        with tempfile.TemporaryDirectory() as tmp:
            run = compile_and_run(model, main, Path(tmp))
        if run is None:
            self.skipTest("VIBE_CODEGEN_CXX / VIBE_CODEGEN_INCLUDES not set (set by CTest)")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_reserved_generated_identifiers_are_rejected(self) -> None:
        for title in ("SchemaError", "CommandInfo", "CommandMap", "JsonSchema", "Record"):
            with self.subTest(title=title):
                ws = Workspace()
                try:
                    ws.add(
                        "commands/a.b.json",
                        command("a.b", params={"type": "object", "properties": {"x": {"type": "object", "title": title, "properties": {}}}}),
                    )
                    with self.assertRaisesRegex(gen.SchemaError, f"type name '{title}' is reserved"):
                        ws.parse()
                finally:
                    ws.close()
        with self.subTest(command="command.info"):
            self.ws.add("commands/command.info.json", command("command.info"))
            with self.assertRaisesRegex(gen.SchemaError, "maps to 'CommandInfo', which is reserved"):
                self.ws.parse()

    def test_reader_accepts_null_optionals_and_integral_floats(self) -> None:
        self.ws.add(
            "commands/a.b.json",
            command("a.b", params={"type": "object", "properties": {"n": {"type": "integer"}}, "additionalProperties": False}),
        )
        source = gen.generate_cpp_source(gen.parse_commands([self.ws.root / "commands" / "a.b.json"]))
        self.assertIn('if (const auto it = j.find ("n"); it != j.end() && ! it->is_null())', source)
        self.assertIn("std::trunc (d) != d", source)

    def test_free_form_object_property_is_raw_json(self) -> None:
        # T-028 (edit.batch): {"type": "object", "additionalProperties": true} without properties keeps any object.
        free = {"type": "object", "additionalProperties": True}
        self.ws.add(
            "commands/a.b.json",
            command(
                "a.b",
                params={
                    "type": "object",
                    "properties": {"p": free, "q": free, "list": {"type": "array", "items": free}},
                    "required": ["p"],
                    "additionalProperties": False,
                },
            ),
        )
        model = self.ws.parse()
        self.assertEqual([t.name for t in model.named if not isinstance(t, gen.EnumType)], ["ABParams", "ABResult"])
        header = gen.generate_cpp_header(model)
        self.assertIn("nlohmann::json p = nlohmann::json::object();", header)
        self.assertIn("std::optional<nlohmann::json> q;", header)
        self.assertIn("std::optional<std::vector<nlohmann::json>> list;", header)
        ts = gen.generate_ts(model)
        self.assertIn("p: object;", ts)
        self.assertIn("list?: readonly object[];", ts)

        main = """
#include "vibe/schema/Commands.h"
#include <cstdio>
int main()
{
    const auto params = nlohmann::json::parse (R"({"p": {"x": [1, {"y": null}]}, "list": [{}, {"z": "s"}]})");
    const auto parsed = params.get<vibe::schema::ABParams>();
    if (nlohmann::json (parsed) != params)
        return 1;
    try
    {
        (void) nlohmann::json::parse (R"({"p": [1]})").get<vibe::schema::ABParams>();
        return 2;
    }
    catch (const vibe::schema::SchemaError& error)
    {
        if (std::string (error.what()) != "ABParams.p: expected an object")
        {
            std::printf ("%s\\n", error.what());
            return 3;
        }
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            run = compile_and_run(model, main, Path(tmp))
        if run is None:
            self.skipTest("VIBE_CODEGEN_CXX / VIBE_CODEGEN_INCLUDES not set (set by CTest)")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_errors(self) -> None:
        cases = {
            "cannot be a named type": (
                "commands/x.y.json",
                command("x.y", params={"type": "object", "properties": {"a": {"type": "object", "title": "T", "additionalProperties": True}}}),
            ),
            "file name must be": ("commands/x.y.json", command("x.z")),
            "invalid command name": ("commands/Bad.json", command("Bad")),
            "unknown key": ("commands/x.y.json", command("x.y", extra=1)),
            "'undoable' is required": ("commands/x.y.json", {k: v for k, v in command("x.y").items() if k != "undoable"}),
            "'mutates' is required": ("commands/x.y.json", {k: v for k, v in command("x.y").items() if k != "mutates"}),
            "undoable command must have 'mutates'": ("commands/x.y.json", command("x.y", mutates=False)),
            "unsupported keyword": (
                "commands/x.y.json",
                command("x.y", params={"type": "object", "properties": {"a": {"type": "string", "pattern": "x"}}}),
            ),
            "only string enums": ("commands/x.y.json", command("x.y", params={"type": "object", "properties": {"a": {"type": "integer", "enum": ["a"]}}})),
            "must be an object type": ("commands/x.y.json", command("x.y", result={"type": "string"})),
            "does not exist": ("commands/x.y.json", command("x.y", result={"$ref": "../types/Missing.json"})),
            "required lists unknown": (
                "commands/x.y.json",
                command("x.y", params={"type": "object", "properties": {}, "required": ["a"]}),
            ),
        }
        for message, (rel, data) in cases.items():
            with self.subTest(message=message):
                ws = Workspace()
                try:
                    ws.add(rel, data)
                    with self.assertRaises(gen.SchemaError) as ctx:
                        ws.parse()
                    self.assertIn(message, str(ctx.exception))
                finally:
                    ws.close()

    def test_duplicate_type_names_are_rejected(self) -> None:
        inline = {"type": "object", "title": "Same", "properties": {}}
        self.ws.add("commands/a.b.json", command("a.b", params={"type": "object", "properties": {"x": inline, "y": inline}}))
        with self.assertRaisesRegex(gen.SchemaError, "defined more than once"):
            self.ws.parse()

    def test_main_writes_outputs_only_when_changed_and_reports_errors(self) -> None:
        self.ws.add("commands/a.b.json", command("a.b"))
        out = self.ws.root / "out"
        args = ["--schema-dir", str(self.ws.root), "--cpp-out", str(out / "cpp"), "--ts-out", str(out / "ts")]
        self.assertEqual(gen.main(args), 0)
        ts = out / "ts" / "commands.ts"
        self.assertTrue((out / "cpp" / "include" / "vibe" / "schema" / "Commands.h").is_file())
        self.assertTrue((out / "cpp" / "src" / "Commands.cpp").is_file())
        header = out / "cpp" / "include" / "vibe" / "schema" / "Commands.h"
        mtimes = (ts.stat().st_mtime_ns, header.stat().st_mtime_ns)
        self.assertEqual(gen.main(args), 0)
        self.assertEqual((ts.stat().st_mtime_ns, header.stat().st_mtime_ns), mtimes)
        self.assertEqual(sorted(p.name for p in (out / "ts").iterdir()), ["commands.ts"])  # no temp files left

        self.ws.add("commands/c.d.json", command("c.d"))
        self.assertEqual(gen.main(args), 0)
        self.assertIn('"c.d"', ts.read_text(encoding="utf-8"))

        self.ws.add("commands/bad.json", {"name": 1})
        self.assertEqual(gen.main(args), 1)


def notification(name: str, params: dict | None = None, **extra: object) -> dict:
    data = {
        "name": name,
        "description": f"{name} notification",
        "params": params or {"type": "object", "properties": {"n": {"type": "integer"}}, "required": ["n"]},
    }
    data.update(extra)
    return data


class NotificationTests(unittest.TestCase):
    def setUp(self) -> None:
        self.ws = Workspace()
        self.ws.add("commands/a.b.json", command("a.b"))

    def tearDown(self) -> None:
        self.ws.close()

    def test_notification_types_are_generated(self) -> None:
        self.ws.add("types/Thing.json", {"title": "Thing", "type": "object", "properties": {"x": {"type": "string"}}})
        self.ws.add(
            "notifications/thing.changed.json",
            notification(
                "thing.changed",
                {"type": "object", "properties": {"thing": {"$ref": "../types/Thing.json"}}, "required": ["thing"]},
            ),
        )
        self.ws.add("notifications/other.ref.json", notification("other.ref", {"$ref": "../types/Thing.json"}))
        model = self.ws.parse()
        self.assertEqual([n.name for n in model.notifications], ["other.ref", "thing.changed"])
        header = gen.generate_cpp_header(model)
        self.assertIn("struct ThingChangedParams", header)
        self.assertIn('static constexpr std::string_view name = "thing.changed";', header)
        self.assertIn("using Params = ::vibe::schema::ThingChangedParams;", header)
        self.assertIn("using OtherRefParams = Thing;", header)
        ts = gen.generate_ts(model)
        self.assertIn('"thing.changed": { params: ThingChangedParams };', ts)
        self.assertIn("export type OtherRefParams = Thing;", ts)
        self.assertIn("export const notificationRegistry", ts)
        self.assertNotIn('"$ref"', ts)

    def test_notification_errors(self) -> None:
        cases = {
            "same name as a command": ("notifications/a.b.json", notification("a.b")),
            "unknown key": ("notifications/x.y.json", notification("x.y", mutates=True)),
            "file name must be": ("notifications/x.y.json", notification("x.z")),
            "'params' is required": ("notifications/x.y.json", {"name": "x.y", "description": "d"}),
            "must be an object type": ("notifications/x.y.json", notification("x.y", {"type": "string"})),
        }
        for message, (rel, data) in cases.items():
            with self.subTest(message=message):
                ws = Workspace()
                try:
                    ws.add("commands/a.b.json", command("a.b"))
                    ws.add(rel, data)
                    with self.assertRaises(gen.SchemaError) as ctx:
                        ws.parse()
                    self.assertIn(message, str(ctx.exception))
                finally:
                    ws.close()

    def test_main_reads_notifications_from_input_list(self) -> None:
        cmd = self.ws.root / "commands" / "a.b.json"
        note = self.ws.add("notifications/x.y.json", notification("x.y"))
        listing = self.ws.root / "inputs.txt"
        listing.write_text(f"{cmd}\n{note}\n", encoding="utf-8")
        out = self.ws.root / "out"
        self.assertEqual(gen.main(["--input-list", str(listing), "--ts-out", str(out)]), 0)
        self.assertIn('"x.y": { params: XYParams };', (out / "commands.ts").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
