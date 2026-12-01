# Adds the espota (ArduinoOTA) password and fixed ports to network uploads.
#
# Acts only when the uploader is espota.py: the xiao_esp32c6_ota env, or any env given
# --upload-port <ip>. The password comes from the TERRARIUM_OTA_PASSWORD environment variable or,
# failing that, OTA_PASSWORD in include/secrets.h. It is never printed (but `pio -v` echoes the
# full upload command, password included).
#
# This has to be a post: script: the platform's espota branch replaces UPLOADERFLAGS and the
# core then prepends $UPLOAD_FLAGS, which would wipe anything a pre: script added.
import os
import pathlib
import re

Import("env")  # noqa: F821  (SCons global)

HOST_PORT = "3233"  # fixed, so one Windows firewall rule covers espota's connection back to the PC
DEVICE_PORT = "3232"


def _password():
    pw = os.environ.get("TERRARIUM_OTA_PASSWORD")
    if pw:
        return pw
    secrets = pathlib.Path(env.subst("$PROJECT_DIR")) / "include" / "secrets.h"  # noqa: F821
    if secrets.exists():
        m = re.search(r'^\s*#define\s+OTA_PASSWORD\s+"((?:[^"\\]|\\.)*)"', secrets.read_text(), re.M)
        if m:
            return m.group(1)
    return None


def _add_flags():
    pw = _password()
    if not pw or pw == "change-me":
        print("ota_upload: no OTA password (set OTA_PASSWORD in include/secrets.h or TERRARIUM_OTA_PASSWORD)")
        env.Exit(1)
    flags = env.subst("$UPLOADERFLAGS")
    extra = []
    if "--auth" not in flags and " -a " not in flags:
        extra.append("--auth=" + pw)
    if "--host_port" not in flags and " -P " not in flags:
        extra.append("--host_port=" + HOST_PORT)
    if "--port=" not in flags and " -p " not in flags:
        extra.append("--port=" + DEVICE_PORT)
    env.Append(UPLOADERFLAGS=extra)
    print("ota_upload: espota with password from %s, host port %s" %
          ("TERRARIUM_OTA_PASSWORD" if os.environ.get("TERRARIUM_OTA_PASSWORD") else "secrets.h", HOST_PORT))


if env.subst("$UPLOADER").endswith("espota.py") and "upload" in COMMAND_LINE_TARGETS:  # noqa: F821
    _add_flags()
