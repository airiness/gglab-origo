from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from tools.check_module_boundaries import check_includes


class TestHeaderBoundaries(unittest.TestCase):
    def test_test_only_exports(self):
        graph = Path("src/rendergraph")
        rhi = Path("src/rhi")
        sample = Path("apps/shader-sample")
        test_device = rhi / "tests/support/include/origo/rhi/test/TestDevice.h"
        shader_abi = rhi / "tests/bindless/shaders/BindlessProbeShared.h"
        private_test = rhi / "tests/bindless/DrawProbeSupport.h"
        public = rhi / "include/origo/rhi/Device.h"
        cases = (
            (graph, "Execution.cpp", "origo/rhi/test/TestDevice.h", "test-only"),
            (graph, "include/origo/rendergraph/Execution.h",
             "origo/rhi/test/TestDevice.h", "test-only"),
            (graph, "Execution.cpp",
             "../rhi/tests/support/include/origo/rhi/test/TestDevice.h", "test-only"),
            (rhi, "Device.cpp", "tests/support/include/origo/rhi/test/TestDevice.h", "test-only"),
            (graph, "nested/tests/Execution.cpp", "origo/rhi/test/TestDevice.h", "test-only"),
            (sample, "Main.cpp", "BindlessProbeShared.h", "test-only"),
            (graph, "tests/ExecutionTests.cpp", "origo/rhi/test/TestDevice.h", None),
            (sample, "tests/GraphPasses.cpp", "BindlessProbeShared.h", None),
            (sample, "tests/GraphPasses.cpp", "DrawProbeSupport.h", "private"),
            (graph, "Execution.cpp", "origo/rhi/Device.h", None),
        )
        with TemporaryDirectory() as directory:
            root = Path(directory)
            targets = dict.fromkeys((test_device, shader_abi, private_test, public), rhi)
            for target in targets:
                (root / target).parent.mkdir(parents=True, exist_ok=True)
                (root / target).touch()
            for module, relative, include, expected in cases:
                source = module / relative
                with self.subTest(source=source, include=include):
                    (root / source).parent.mkdir(parents=True, exist_ok=True)
                    header = f"<{include}>" if include.startswith("origo/") else f'"{include}"'
                    (root / source).write_text(f"#include {header}\n", encoding="utf-8")
                    violations = list(check_includes(root, {**targets, source: module}))
                    if expected:
                        self.assertEqual(len(violations), 1)
                        self.assertIn(f"reaches {expected} file", violations[0])
                    else:
                        self.assertEqual(violations, [])
