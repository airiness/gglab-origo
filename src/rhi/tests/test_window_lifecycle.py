"""Independent failure samples for the RHI window acceptance checks."""

import unittest

from tools import window_lifecycle as runner


RETIREMENT = "DXGI queue tail"
SIZE = [(640, 360), (752, 448), (752, 448), (544, 336), (688, 416)]


def sample(minimized=False, triangle=False):
    log, events = [], []
    for i, (width, height) in enumerate(SIZE[:2] if minimized else SIZE, 1):
        if i == 3:
            log.append(runner.RESUMED)
        event = "open" if i == 1 else "restore" if i == 3 else "resize"
        events.append(dict(event=event, clientExtent=[width, height], generation=i, iconic=False))
        if event == "resize":
            events[-1]["requestedClientExtent"] = [width, height]
        if i > 1:
            log.append(f"Released swapchain generation {i - 1}: {RETIREMENT}")
        log.append(f"Swapchain generation {i}: {width}x{height}, RGBA8_UNORM, 2 images, FIFO")
        if triangle:
            log.append(f"DrawTriangle pipeline 1 for generation {i}, RGBA8_UNORM, {width}x{height}")
        color = "triangle" if triangle else "red" if i < 3 else "cyan"
        log.extend((f"Acquired window image: acquisition {i}, generation {i}, image 0",
                    f"Presented {color}: image 0, graphics timeline {i}, generation {i}, acquisition {i}"))
        if i == 2:
            log.append(runner.PAUSED)
            events.append(dict(event="minimize", iconic=True, pausedMilliseconds=1300))
    events.append(dict(event="close", iconic=minimized))
    log.append(runner.CLOSE_REQUEST if minimized else runner.ESCAPE_REQUEST)
    log.append(f"Released swapchain generation {i}: shutdown")
    return "\n".join(log) + "\n", events


class LifecycleChecks(unittest.TestCase):
    def test_restore_requires_new_generation_and_exact_close(self):
        text, events = sample()
        check = lambda log: runner.check_lifecycle(log, events, False, RETIREMENT, escape=True)
        self.assertEqual(len(check(text)["generationReleases"]), 5)
        for old, new, reason in (
            ("generation 3: 752x448", "generation 3: 640x360", "matching swapchain"),
            ("generation 3, image 0", "generation 3, image 1", "matching cleanup"),
            ("timeline 4", "timeline 3", "timeline"),
            (runner.RESUMED, "Acquire out of date: generation 2\n" + runner.RESUMED, "while paused"),
            (runner.RESUMED, "Acquire deferred: generation 2\n" + runner.RESUMED, "while paused"),
            (runner.ESCAPE_REQUEST, runner.ESCAPE_REQUEST + "\nAcquire deferred: generation 5", "after close"),
            (runner.ESCAPE_REQUEST, runner.CLOSE_REQUEST, "Escape acknowledgement"),
            ("Released swapchain generation 5: shutdown", "", "released exactly once"),
        ):
            with self.subTest(old=old), self.assertRaisesRegex(ValueError, reason):
                check(text.replace(old, new))
        with self.assertRaisesRegex(ValueError, "outside the current"):
            check(text.replace("image 0", "image 2"))

    def test_default_window_keeps_fifo_after_resize(self):
        text, events = sample(True)
        for retirement, reason in ((RETIREMENT, RETIREMENT), ("VK_KHR_swapchain_maintenance1 present fences",
                                                            "present fences")):
            log = text.replace(RETIREMENT, reason)
            runner.check_lifecycle(log, events, True, retirement)
            with self.subTest(retirement=retirement), self.assertRaisesRegex(ValueError, "FIFO"):
                runner.check_lifecycle(log.replace("FIFO", "IMMEDIATE"), events, True, retirement)

    def test_minimized_close_requires_ordered_release(self):
        text, events = sample(True)
        runner.check_lifecycle(text, events, True, RETIREMENT)
        release = "Released swapchain generation 1: DXGI queue tail\n"
        late = text.replace(release, "").replace(runner.PAUSED, release + runner.PAUSED)
        with self.assertRaisesRegex(ValueError, "after publishing"):
            runner.check_lifecycle(late, events, True, RETIREMENT)
        with self.assertRaisesRegex(ValueError, "while paused"):
            runner.check_lifecycle(text.replace(runner.PAUSED, runner.PAUSED +
                "\nAcquired window image: acquisition 3, generation 2, image 0"), events, True, RETIREMENT)

    def test_triangle_reuse_and_extent(self):
        text, events = sample(triangle=True)
        result = runner.check_lifecycle(text, events, False, RETIREMENT, triangle=True, escape=True)
        generations = {frame["generation"] for frame in result["frames"]}
        self.assertEqual(len(runner.check_triangle_pipelines(text, generations)), 5)
        pipeline = "DrawTriangle pipeline 1 for generation 3, RGBA8_UNORM, 752x448"
        for replacement, reason in (("", "missing"), (pipeline.replace("752", "640"), "raster extent"),
                                    (pipeline.replace("pipeline 1", "pipeline 2"), "recreated")):
            with self.subTest(reason=reason), self.assertRaisesRegex(ValueError, reason):
                runner.check_triangle_pipelines(text.replace(pipeline, replacement), generations)

    def test_minimized_window_rejects_even_an_unsuccessful_native_acquire(self):
        text, _ = sample(True)
        work = "vkAcquireNextImageKHR(...) returns VkResult VK_TIMEOUT (2):\n"
        with self.assertRaisesRegex(ValueError, "vkAcquireNextImageKHR was called while minimized"):
            runner.check_lifecycle_api_dump(text.replace(runner.CLOSE_REQUEST, work + runner.CLOSE_REQUEST),
                                            close_minimized=True)

    def test_pool_lifetime_requires_matching_destruction(self):
        create = ("vkCreateCommandPool(...) returns VkResult VK_SUCCESS (0):\n"
                  "    pCommandPool: VkCommandPool* = A\n")
        destroy = "vkDestroyCommandPool(...) returns void:\n    commandPool: VkCommandPool = A\n"
        runner.check_command_pools((create + destroy) * 2)
        for text in ("", create, create * 2, destroy + create, create + destroy * 2):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "command pool"):
                runner.check_command_pools(text)

    def test_native_draw_order_and_bounds(self):
        def call(name, result="void", **fields):
            return f"{name}(...) returns {result}:\n" + "".join(
                f"    {key}: type = {value}\n" for key, value in fields.items())

        create = call("vkCreateGraphicsPipelines", "VkResult VK_SUCCESS (0)", createInfoCount=1,
                      **{"pPipelines[0]": "P"})
        bind = call("vkCmdBindPipeline", commandBuffer="C", pipeline="P",
                    pipelineBindPoint="VK_PIPELINE_BIND_POINT_GRAPHICS")
        viewport = call("vkCmdSetViewport", commandBuffer="C", firstViewport=0, viewportCount=1,
                        x=0, y=448, width=752, height=-448)
        scissor = call("vkCmdSetScissor", commandBuffer="C", firstScissor=0, scissorCount=1,
                       x=0, y=0, width=752, height=448)
        draw = call("vkCmdDraw", commandBuffer="C", vertexCount=3, instanceCount=1, firstVertex=0,
                    firstInstance=0)
        submit = call("vkQueueSubmit2", commandBuffer="C")
        destroy = call("vkDestroyPipeline", pipeline="P")
        text = create + bind + viewport + scissor + draw + submit + destroy
        check = lambda log: runner.check_triangle_api_dump(
            log, [{"generation": 2}], [{"generation": 2, "creation": 1, "extent": [752, 448]}])
        self.assertEqual(check(text)["drawCalls"], 1)
        for old, new, reason in (
            (bind + viewport, viewport + bind, "recording order"),
            (scissor, scissor.replace("752", "753"), "scissor"),
            (viewport, viewport.replace("-448", "448"), "viewport"),
            (viewport, viewport.replace("viewportCount: type = 1", "viewportCount: type = 0"), "viewport"),
            (draw, draw.replace("= 3", "= 4"), "parameters"),
            (destroy, "", "creations"),
            (draw, "", "one bind"),
        ):
            with self.subTest(reason=reason), self.assertRaisesRegex(ValueError, reason):
                check(text.replace(old, new))
        pool = call("vkCreateCommandPool", "VkResult VK_SUCCESS (0)", device="D")
        with self.assertRaisesRegex(ValueError, "command pools"):
            runner.check_api_dump(pool * 4, [], max_command_pools=runner.MAX_COMMAND_POOLS)
