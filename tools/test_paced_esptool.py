"""Regression tests for short serial writes; no pyserial installation needed."""

from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import sys
from types import ModuleType
import unittest
from unittest.mock import Mock, patch


serial_stub = ModuleType("serial")


class FakeSerial:
    def write(self, _data):
        raise AssertionError("the test must replace the serial write method")


class SerialTimeoutException(TimeoutError):
    pass


serial_stub.Serial = FakeSerial
serial_stub.SerialTimeoutException = SerialTimeoutException
spec = spec_from_file_location("paced_esptool_under_test", Path(__file__).with_name("paced_esptool.py"))
paced_esptool = module_from_spec(spec)
with patch.dict(sys.modules, {"serial": serial_stub}):
    spec.loader.exec_module(paced_esptool)


class PacedWriteTest(unittest.TestCase):
    def test_retries_short_writes(self):
        payload = bytes(range(128))
        received = bytearray()
        request_sizes = []

        def write(_port, data):
            request_sizes.append(len(data))
            count = min(32, len(data))
            received.extend(data[:count])
            return count

        port = Mock(baudrate=115200)
        with patch.object(paced_esptool, "original_write", write), patch.object(
            paced_esptool.time, "sleep"
        ) as sleep:
            self.assertEqual(paced_esptool.paced_write(port, payload), 128)

        self.assertEqual(received, payload)
        self.assertEqual(request_sizes, [64, 32, 64, 32])
        self.assertEqual(port.flush.call_count, 4)
        self.assertEqual(sleep.call_count, 4)

    def test_zero_write_fails(self):
        port = Mock(baudrate=115200)
        with patch.object(paced_esptool, "original_write", return_value=0), patch.object(
            paced_esptool.time, "sleep"
        ) as sleep:
            with self.assertRaises(SerialTimeoutException):
                paced_esptool.paced_write(port, b"data")

        port.flush.assert_not_called()
        sleep.assert_not_called()


if __name__ == "__main__":
    unittest.main()
