"""Vulkan test-layer configuration and evidence from a native process."""

import os
import re


VALIDATION_LAYER = "VK_LAYER_KHRONOS_validation"
API_DUMP_LAYER = "VK_LAYER_LUNARG_api_dump"


def layer_settings(mode):
    chosen, excluded = ((VALIDATION_LAYER, API_DUMP_LAYER) if mode == "sync" else (API_DUMP_LAYER, VALIDATION_LAYER))
    settings = {"VK_LOADER_DEBUG": "layer", "VK_LOADER_LAYERS_ENABLE": chosen, "VK_LOADER_LAYERS_DISABLE": excluded}
    if mode == "sync":
        settings.update(VK_KHRONOS_VALIDATION_VALIDATE_SYNC="true",
                        VK_KHRONOS_VALIDATION_REPORT_FLAGS="info,warn,perf,error",
                        VK_KHRONOS_VALIDATION_DEBUG_ACTION="VK_DBG_LAYER_ACTION_LOG_MSG")
    else:
        settings.update(VK_APIDUMP_DETAILED="true", VK_APIDUMP_FLUSH="true", VK_APIDUMP_NO_ADDR="false",
                        VK_APIDUMP_OUTPUT_FORMAT="text", VK_APIDUMP_OUTPUT_RANGE="0-0",
                        VK_LUNARG_API_DUMP_FILE="false", VK_APIDUMP_PRE_DUMP="false")
    return settings


def layer_environment(settings):
    env = os.environ.copy()
    for key in ("VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ALLOW", "VK_APIDUMP_LOG_FILENAME"):
        env.pop(key, None)
    env.update(settings)
    return env


def check_layers(text, mode):
    text = text.replace("\r\n", "\n")
    layers = re.findall(r'Insert(?:ed)? device layer "([^"]+)"', text)
    expected, excluded = ((VALIDATION_LAYER, API_DUMP_LAYER) if mode == "sync" else (API_DUMP_LAYER, VALIDATION_LAYER))
    if expected not in layers or re.search(rf'Insert(?:ed)? (?:instance|device) layer "{excluded}"', text):
        raise ValueError(f"Expected only {expected} of the two test layers")
    if mode == "sync":
        # Earlier Khronos releases list the enabled VkValidationFeatureEnableEXT values.
        enabled = re.search(r"^ +-[ \t]+Synchronization[ \t]*$", text, re.MULTILINE)
        legacy = re.search(r"^vkCreateInstance\(\): Khronos Validation Layer Active:\n"
                           r"[ \t]+Current Enables: VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT\.$",
                           text, re.MULTILINE)
        if not enabled and not legacy:
            raise ValueError("Synchronization validation was not reported enabled")
    check_diagnostics(text)
    return list(dict.fromkeys(layers))


def check_diagnostics(text):
    diagnostic = re.search(r"^.*(?:\bVUID-|SYNC-HAZARD|Validation (?:Error|Warning)).*$",
                           text, re.MULTILINE | re.IGNORECASE)
    if diagnostic:
        raise ValueError(diagnostic[0])
