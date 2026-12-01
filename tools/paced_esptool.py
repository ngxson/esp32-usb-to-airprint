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
    for offset in range(0, len(data), 64):
        part = data[offset:offset + 64]
        written += original_write(port, part)
        port.flush()
        time.sleep(len(part) * 10 / port.baudrate)
    return written


if __name__ == "__main__":
    esptool_path = sys.argv[1]
    sys.argv = sys.argv[1:]
    sys.path.insert(0, os.path.dirname(esptool_path))
    serial.Serial.write = paced_write
    runpy.run_path(esptool_path, run_name="__main__")
