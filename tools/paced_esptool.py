#!/usr/bin/env python3
"""Pace esptool's serial writes for USB bridges that drop large packets.

Inspired by Meta's Apache-2.0 paced_esptool.py in muse-gadget-sdk.
The first argument is the original esptool.py path; the rest are its options.
"""

import os
import runpy
import sys
import time

import serial


original_write = serial.Serial.write


def paced_write(port, data):
    written = 0
    while written < len(data):
        end = min(written + 64, len(data))
        while written < end:
            count = original_write(port, data[written:end])
            if count <= 0:
                raise serial.SerialTimeoutException("serial write made no progress")
            written += count
            port.flush()
            time.sleep(count * 10 / port.baudrate)
    return written


if __name__ == "__main__":
    esptool_path = sys.argv[1]
    sys.argv = sys.argv[1:]
    sys.path.insert(0, os.path.dirname(esptool_path))
    serial.Serial.write = paced_write
    runpy.run_path(esptool_path, run_name="__main__")
