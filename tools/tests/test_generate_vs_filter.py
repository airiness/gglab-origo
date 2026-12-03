import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


GENERATOR = Path(__file__).resolve().parents[1] / "generate_vs_filter.py"
CPP_PROJECT = "{8BC9CEB8-8B4A-11D0-8D11-00A0C91BC942}"
SOLUTION_FOLDER = "{2150E333-8FDC-42A3-9474-1A3956D46DE8}"
RHI_PROJECT_ID = "{00000000-0000-0000-0000-000000000001}"
PREPARE_PROJECT_ID = "{00000000-0000-0000-0000-000000000002}"
VALIDATE_PROJECT_ID = "{00000000-0000-0000-0000-000000000003}"
BOOTSTRAP_PROJECT_ID = "{00000000-0000-0000-0000-000000000004}"
BASIC_TEST_ID = "{00000000-0000-0000-0000-000000000005}"
BINDLESS_TEST_ID = "{00000000-0000-0000-0000-000000000006}"
UNRELATED_TEST_ID = "{00000000-0000-0000-0000-000000000007}"
TESTS_FOLDER_ID = "{00000000-0000-0000-0000-000000000008}"
RHI_FOLDER_ID = "{00000000-0000-0000-0000-000000000009}"
BINDLESS_FOLDER_ID = "{00000000-0000-0000-0000-000000000010}"
UNRELATED_FOLDER_ID = "{00000000-0000-0000-0000-000000000011}"
MISSING_PROJECT_ID = "{00000000-0000-0000-0000-000000000012}"
DUPLICATE_RHI_PROJECT_ID = "{00000000-0000-0000-0000-000000000013}"

# CMake records full folder paths in both formats and emits GUIDs for .sln edges.
SLN = rf'''Microsoft Visual Studio Solution File, Format Version 12.00
Project("{CPP_PROJECT}") = "origo_rhi", "src\rhi\origo_rhi.vcxproj", "{RHI_PROJECT_ID}"
	ProjectSection(ProjectDependencies) = postProject
		{PREPARE_PROJECT_ID} = {PREPARE_PROJECT_ID}
		{VALIDATE_PROJECT_ID} = {VALIDATE_PROJECT_ID}
	EndProjectSection
EndProject
Project("{CPP_PROJECT}") = "prepare", "build\prepare.vcxproj", "{PREPARE_PROJECT_ID}"
	ProjectSection(ProjectDependencies) = postProject
		{BOOTSTRAP_PROJECT_ID} = {BOOTSTRAP_PROJECT_ID}
	EndProjectSection
EndProject
Project("{CPP_PROJECT}") = "validate", "build\validate.vcxproj", "{VALIDATE_PROJECT_ID}"
	ProjectSection(ProjectDependencies) = postProject
		{BOOTSTRAP_PROJECT_ID} = {BOOTSTRAP_PROJECT_ID}
	EndProjectSection
EndProject
Project("{CPP_PROJECT}") = "bootstrap", "build\bootstrap.vcxproj", "{BOOTSTRAP_PROJECT_ID}"
EndProject
Project("{CPP_PROJECT}") = "basic", "tests\rhi\basic.vcxproj", "{BASIC_TEST_ID}"
EndProject
Project("{CPP_PROJECT}") = "bindless", "tests\rhi\bindless\bindless.vcxproj", "{BINDLESS_TEST_ID}"
EndProject
Project("{CPP_PROJECT}") = "unrelated", "tests\other\unrelated.vcxproj", "{UNRELATED_TEST_ID}"
EndProject
Project("{SOLUTION_FOLDER}") = "Tests", "Tests", "{TESTS_FOLDER_ID}"
EndProject
Project("{SOLUTION_FOLDER}") = "RHI", "Tests\RHI", "{RHI_FOLDER_ID}"
EndProject
Project("{SOLUTION_FOLDER}") = "Bindless", "Tests\RHI\Bindless", "{BINDLESS_FOLDER_ID}"
EndProject
Project("{SOLUTION_FOLDER}") = "RHIOther", "Tests\RHIOther", "{UNRELATED_FOLDER_ID}"
EndProject
Global
	GlobalSection(NestedProjects) = preSolution
		{BASIC_TEST_ID} = {RHI_FOLDER_ID}
		{BINDLESS_TEST_ID} = {BINDLESS_FOLDER_ID}
		{UNRELATED_TEST_ID} = {UNRELATED_FOLDER_ID}
		{RHI_FOLDER_ID} = {TESTS_FOLDER_ID}
		{BINDLESS_FOLDER_ID} = {RHI_FOLDER_ID}
		{UNRELATED_FOLDER_ID} = {TESTS_FOLDER_ID}
	EndGlobalSection
EndGlobal
'''

SLNX = '''<Solution>
  <Folder Name="/Engine/RHI/">
    <Project Path="src/rhi/origo_rhi.vcxproj">
      <BuildDependency Project="build/prepare.vcxproj" />
      <BuildDependency Project="build/validate.vcxproj" />
    </Project>
  </Folder>
  <Project Path="build/prepare.vcxproj">
    <BuildDependency Project="build/bootstrap.vcxproj" />
  </Project>
  <Project Path="build/validate.vcxproj">
    <BuildDependency Project="build/bootstrap.vcxproj" />
  </Project>
  <Project Path="build/bootstrap.vcxproj" />
  <Folder Name="/Tests/RHI/">
    <Project Path="tests/rhi/basic.vcxproj" />
  </Folder>
  <Folder Name="/Tests/RHI/Bindless/">
    <Project Path="tests/rhi/bindless/bindless.vcxproj" />
  </Folder>
  <Folder Name="/Tests/RHIOther/">
    <Project Path="tests/other/unrelated.vcxproj" />
  </Folder>
</Solution>
'''

SOLUTIONS = {".sln": SLN, ".slnx": SLNX}
EXPECTED_PROJECTS = [
    r"build\bootstrap.vcxproj",
    r"build\prepare.vcxproj",
    r"build\validate.vcxproj",
    r"src\rhi\origo_rhi.vcxproj",
    r"tests\rhi\basic.vcxproj",
    r"tests\rhi\bindless\bindless.vcxproj",
]


class TestGenerateVsFilter(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = Path(directory.name)

    def write_solution(self, suffix, contents):
        solution = self.directory / suffix[1:] / f"Origo{suffix}"
        solution.parent.mkdir(exist_ok=True)
        if suffix == ".sln":
            solution.write_bytes(contents.replace("\n", "\r\n").encode("utf-8-sig"))
        else:
            solution.write_text(contents, encoding="utf-8")
        return solution

    def run_generator(self, solution):
        return subprocess.run(
            [sys.executable, str(GENERATOR), str(solution), "rhi"],
            cwd=solution.parent,
            capture_output=True,
            text=True,
            timeout=10,
        )

    def test_solution_formats_select_the_same_projects(self):
        for suffix, contents in SOLUTIONS.items():
            with self.subTest(suffix=suffix):
                solution = self.write_solution(suffix, contents)
                result = self.run_generator(solution)
                self.assertEqual(result.returncode, 0, result.stderr)
                output = solution.with_suffix(".RHI.slnf")
                filter_data = json.loads(output.read_text(encoding="utf-8"))
                self.assertEqual(filter_data["solution"]["path"], solution.name)
                self.assertEqual(filter_data["solution"]["projects"], EXPECTED_PROJECTS)

    def test_failures_preserve_existing_filter(self):
        duplicate_root = {
            ".sln": SLN.replace(
                "Global\n",
                f'Project("{CPP_PROJECT}") = "duplicate", "other\\origo_rhi.vcxproj", '
                f'"{DUPLICATE_RHI_PROJECT_ID}"\n'
                "EndProject\nGlobal\n",
                1,
            ),
            ".slnx": SLNX.replace(
                "</Solution>", '  <Project Path="other/origo_rhi.vcxproj" />\n</Solution>'
            ),
        }
        missing_dependency = {
            ".sln": SLN.replace(
                f"{BOOTSTRAP_PROJECT_ID} = {BOOTSTRAP_PROJECT_ID}",
                f"{MISSING_PROJECT_ID} = {MISSING_PROJECT_ID}",
                1,
            ),
            ".slnx": SLNX.replace(
                '<BuildDependency Project="build/bootstrap.vcxproj" />',
                '<BuildDependency Project="build/missing.vcxproj" />',
                1,
            ),
        }
        for suffix, contents in SOLUTIONS.items():
            missing_root = contents.replace("origo_rhi.vcxproj", "unused.vcxproj")
            cases = (
                ("missing root", missing_root, "expected one origo_rhi.vcxproj, found 0"),
                ("duplicate root", duplicate_root[suffix], "expected one origo_rhi.vcxproj, found 2"),
                ("missing dependency", missing_dependency[suffix], "depends on"),
            )
            for name, broken_solution, diagnostic in cases:
                with self.subTest(suffix=suffix, failure=name):
                    solution = self.write_solution(suffix, broken_solution)
                    output = solution.with_suffix(".RHI.slnf")
                    previous_filter = json.dumps({
                        "solution": {"path": solution.name, "projects": ["previous.vcxproj"]},
                    }).encode("utf-8")
                    output.write_bytes(previous_filter)

                    result = self.run_generator(solution)

                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(diagnostic, result.stderr)
                    self.assertEqual(output.read_bytes(), previous_filter)

    def test_unchanged_filter_is_not_rewritten(self):
        for suffix, contents in SOLUTIONS.items():
            with self.subTest(suffix=suffix):
                solution = self.write_solution(suffix, contents)
                result = self.run_generator(solution)
                self.assertEqual(result.returncode, 0, result.stderr)
                output = solution.with_suffix(".RHI.slnf")
                previous_filter = output.read_bytes()
                old_time = 1_000_000_000_000_000_000
                os.utime(output, ns=(old_time, old_time))
                previous_mtime = output.stat().st_mtime_ns

                result = self.run_generator(solution)

                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(output.read_bytes(), previous_filter)
                self.assertEqual(output.stat().st_mtime_ns, previous_mtime)
