"""
SPDX-FileCopyrightText: 2026 DESY and the Constellation authors
SPDX-License-Identifier: EUPL-1.2
"""

import os

from constellation.core.util import yield_thread


def test_yield_thread():
    """Test that yielding to other threads works on the current platform."""
    yield_thread()


def test_yield_thread_without_sched_yield(monkeypatch):
    """Test that yielding works on platforms without os.sched_yield, e.g. Windows."""
    monkeypatch.delattr(os, "sched_yield", raising=False)
    assert not hasattr(os, "sched_yield")
    yield_thread()
