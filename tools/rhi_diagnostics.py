"""Diagnostics the shared RHI layer prints for every backend."""

import re


# A device or swapchain destructor prints this when it cannot confirm that its GPU work completed.
TEARDOWN_UNCONFIRMED = r"^.*\bcompletion unconfirmed\b.*$"


def check_teardown(text):
    unconfirmed = re.search(TEARDOWN_UNCONFIRMED, text, re.MULTILINE | re.IGNORECASE)
    if unconfirmed:
        raise ValueError(unconfirmed[0])
