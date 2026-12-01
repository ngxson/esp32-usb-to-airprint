"""Run esptool with paced serial writes for the board's CH343 bridge."""

import os

Import("env")  # noqa: F821

if env.subst("$UPLOAD_PROTOCOL") == "esptool":
    original = env["UPLOADER"]
    wrapper = os.path.join(env.subst("$PROJECT_DIR"), "tools", "paced_esptool.py")
    env.Replace(UPLOADER=wrapper, UPLOADERFLAGS=[original] + list(env["UPLOADERFLAGS"]))
