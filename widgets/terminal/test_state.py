#!/usr/bin/env python3
"""Small, display-free checks for the job-state parser and demo fixtures."""

import json
import os
import subprocess
import tempfile
import time
import unittest

import terminal_widget as widget


class DurationTests(unittest.TestCase):
    def test_format(self):
        self.assertEqual(widget.format_duration(None), "--:--")
        self.assertEqual(widget.format_duration(0), "00:00")
        self.assertEqual(widget.format_duration(65), "01:05")
        self.assertEqual(widget.format_duration(3599), "59:59")
        self.assertEqual(widget.format_duration(3661), "1:01:01")
        self.assertEqual(widget.format_duration(-4), "00:00")


class ParseTests(unittest.TestCase):
    def test_running(self):
        state = widget.parse_state_text(
            json.dumps(
                {
                    "id": "build",
                    "command": "/usr/bin/cargo build",
                    "pid": 12,
                    "state": "running",
                    "started": 1000.5,
                    "finished": None,
                    "exit_code": None,
                    "duration": None,
                    "cwd": "/tmp/build",
                }
            )
        )
        self.assertIsNotNone(state)
        self.assertEqual(state["state"], "running")
        self.assertEqual(state["command"], "/usr/bin/cargo build")
        self.assertEqual(state["cwd"], "/tmp/build")

    def test_exited_computes_duration(self):
        state = widget.parse_state_text(
            json.dumps(
                {
                    "id": "x",
                    "command": "false",
                    "pid": 1,
                    "state": "exited",
                    "started": 10.0,
                    "finished": 12.5,
                    "exit_code": 1,
                    "duration": None,
                }
            )
        )
        self.assertEqual(state["duration"], 2.5)

    def test_partial_and_malformed(self):
        for text in (
            "",
            '{"id": "x"',
            "[]",
            "null",
            '{"state": "running"}',
            '{"state": "weird", "started": 1}',
            '{"state": "exited", "started": 1, "exit_code": 0}',
        ):
            self.assertIsNone(widget.parse_state_text(text), text)

    def test_string_numbers_are_accepted(self):
        state = widget.parse_state_text(
            '{"state":"exited","started":"100","finished":"103.5",'
            '"exit_code":"0","duration":"3.5","command":"true"}'
        )
        self.assertEqual(state["exit_code"], 0)
        self.assertEqual(state["duration"], 3.5)


class WrapperTests(unittest.TestCase):
    def test_control_characters_in_cwd_produce_valid_json(self):
        with tempfile.TemporaryDirectory() as root:
            cwd = os.path.join(root, 'a\x1b"b\\c\nd')
            os.mkdir(cwd)
            state = os.path.join(root, "job.json")
            env = dict(os.environ, ULTRABOLIC_JOB_STATE=state)
            wrapper = os.path.join(os.path.dirname(__file__), "job-wrapper.sh")
            subprocess.run(
                [wrapper, "esc", "true"],
                cwd=cwd,
                env=env,
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            with open(state, encoding="utf-8") as handle:
                data = json.load(handle)
            self.assertEqual(data["cwd"], cwd)


class DisplayTests(unittest.TestCase):
    def test_program_name(self):
        self.assertEqual(widget.program_name("/usr/bin/cargo build --release"), "cargo")
        self.assertEqual(widget.program_name('python3 -c "print(1)"'), "python3")
        self.assertEqual(widget.program_name("FOO=1 /opt/tool/run"), "run")
        self.assertEqual(widget.program_name(""), "")

    def test_running_elapsed(self):
        state = widget.demo_state("running", now=1000.0)
        display = widget.derive_display(state, now=1005.0)
        self.assertEqual(display["status"], "running")
        self.assertEqual(display["elapsed_text"], "01:28")
        self.assertEqual(display["title"], "cargo")

    def test_ok_and_fail(self):
        ok = widget.derive_display(widget.demo_state("ok", now=1000.0), now=2000.0)
        fail = widget.derive_display(widget.demo_state("fail", now=1000.0), now=2000.0)
        self.assertEqual(ok["status"], "ok")
        self.assertEqual(ok["result_text"], "exit 0")
        self.assertEqual(ok["elapsed_text"], "04:07")
        self.assertEqual(fail["status"], "fail")
        self.assertEqual(fail["result_text"], "exit 101")

    def test_unknown(self):
        display = widget.derive_display(None)
        self.assertEqual(display["status"], "unknown")
        self.assertEqual(display["elapsed_text"], "--:--")


class FileTests(unittest.TestCase):
    def test_missing_and_partial_files(self):
        with tempfile.TemporaryDirectory() as directory:
            missing = os.path.join(directory, "missing.json")
            self.assertEqual(widget.load_state(missing), (None, "missing"))

            partial = os.path.join(directory, "partial.json")
            with open(partial, "w", encoding="utf-8") as handle:
                handle.write('{"state":')
            self.assertEqual(widget.load_state(partial), (None, "malformed"))

    def test_dump_payload_shape(self):
        state = widget.demo_state("ok", now=time.time())
        payload = widget.dump_payload(state, None, "/tmp/state.json")
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["state"], "exited")
        self.assertEqual(payload["display"]["status"], "ok")
        self.assertIn("cwd", payload)


class ProcessTests(unittest.TestCase):
    def test_self_is_running(self):
        state, error = widget.load_process_state(os.getpid())
        self.assertIsNone(error)
        self.assertIsNotNone(state)
        self.assertEqual(state["state"], "running")
        self.assertGreater(state["pid"], 0)
        self.assertTrue(state["command"])
        self.assertGreater(state["started"], 0)
        self.assertLessEqual(state["started"], time.time() + 1)

    def test_missing_pid(self):
        self.assertEqual(widget.load_process_state(999999999), (None, "missing"))

    def test_no_pid(self):
        self.assertEqual(widget.load_process_state(None), (None, "no process"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
