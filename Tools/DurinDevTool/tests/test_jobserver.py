import os
from concurrent.futures import ThreadPoolExecutor
from threading import Event
from uuid import uuid4

import pytest

from durin_dev_tool.build import jobserver
from durin_dev_tool.build.errors import BuildToolError, BuildToolInterruptedError


pytestmark = pytest.mark.skipif(os.name != "nt", reason="Windows named semaphore")


@pytest.fixture(autouse=True)
def isolated_pool(monkeypatch):
    monkeypatch.setattr(jobserver, "_NAME", f"Durin.Test.{uuid4().hex}")
    monkeypatch.setattr(jobserver, "_WAIT_LIMIT", 5)


def test_slot_usage_observes_existing_pool_without_changing_it():
    assert jobserver.slot_usage(6) == (6, 6)
    with jobserver.shared_environment({}, 2, print):
        assert jobserver.slot_usage(6) == (1, 2)
        with jobserver.shared_environment({}, 2, print):
            assert jobserver.slot_usage(6) == (0, 2)
            assert jobserver.slot_usage(6) == (0, 2)
        assert jobserver.slot_usage(6) == (1, 2)
    assert jobserver.slot_usage(6) == (6, 6)


def test_one_slot_queues_then_releases_on_failure(monkeypatch):
    monkeypatch.setattr(jobserver, "_HINT_AFTER", 0)
    messages = []
    waiting = Event()
    entered = Event()

    def report(message):
        messages.append(message)
        if "elapsed" in message:
            waiting.set()

    def join():
        with jobserver.shared_environment({}, 1, report):
            entered.set()

    with ThreadPoolExecutor(max_workers=1) as pool:
        with pytest.raises(RuntimeError, match="failed command"):
            with jobserver.shared_environment({}, 1, print):
                other = pool.submit(join)
                assert waiting.wait(4)
                assert not entered.is_set()
                raise RuntimeError("failed command")
        other.result(timeout=5)
        assert entered.is_set()
    assert sum(jobserver.SLOT_HINT in message for message in messages) == 1


def test_interrupted_build_keeps_original_recovery_instructions():
    with pytest.raises(BuildToolInterruptedError) as error:
        with jobserver.shared_environment({}, 2, print):
            raise BuildToolInterruptedError("interrupted", recovery="Run status.")
    assert error.value.recovery == "Run status. " + jobserver.SLOT_HINT


def test_timeout_never_returns_an_unowned_slot(monkeypatch):
    monkeypatch.setattr(jobserver, "_WAIT_LIMIT", 0)
    with jobserver.shared_environment({}, 1, print):
        for _ in range(2):
            with pytest.raises(BuildToolError, match="Timed out") as error:
                with jobserver.shared_environment({}, 1, print):
                    pytest.fail("admitted above capacity")
            assert jobserver.SLOT_HINT in error.value.recovery


def test_only_build_child_gets_jobserver_flags():
    original = {"MakeFlags": "old", "cmake_build_parallel_level": "9", "Path": "tools"}
    with jobserver.shared_environment(original, 2, print) as child:
        assert child == {"Path": "tools", "MAKEFLAGS": f"--jobserver-auth={jobserver._NAME}"}
    assert original == {"MakeFlags": "old", "cmake_build_parallel_level": "9", "Path": "tools"}
