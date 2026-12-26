"""Open the packaged Linux module in libobs, without registering a frontend dock."""

from ctypes import CDLL, POINTER, byref, c_bool, c_char_p, c_int, c_void_p
import json
import os
from pathlib import Path
import re
import sys
import tarfile
from tempfile import TemporaryDirectory


def catalog(path):
    result = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        # OBS retains escape sequences in keys and decodes them in values.
        key, value = line.split("=", 1)
        key = key.strip('"')
        if key in result:
            raise ValueError(f"Duplicate key {key!r} in {path}")
        result[key] = json.loads(value)
    return result


def verify(plugin):
    data = plugin / "data"
    english = catalog(data / "locale/en-US.ini")
    japanese = catalog(data / "locale/ja-JP.ini")
    if english.keys() != japanese.keys():
        raise ValueError(f"Different locale keys: {english.keys() ^ japanese.keys()}")
    for key, value in japanese.items():
        if sorted(re.findall(r"%[0-9]+", english[key])) != sorted(re.findall(r"%[0-9]+", value)):
            raise ValueError(f"Placeholder mismatch for {key!r}")

    obs = CDLL("libobs.so")
    obs.obs_startup.argtypes = [c_char_p, c_char_p, c_void_p]
    obs.obs_startup.restype = c_bool
    obs.obs_open_module.argtypes = [POINTER(c_void_p), c_char_p, c_char_p]
    obs.obs_open_module.restype = c_int
    obs.obs_module_get_locale_string.argtypes = [c_void_p, c_char_p, POINTER(c_char_p)]
    obs.obs_module_get_locale_string.restype = c_bool
    obs.obs_set_locale.argtypes = [c_char_p]
    obs.obs_set_locale.restype = None
    obs.obs_shutdown.restype = None
    if not obs.obs_startup(b"ja-JP", None, None):
        raise RuntimeError("libobs startup failed")
    try:
        module = c_void_p()
        binary = plugin / (plugin.name + ".so")
        code = obs.obs_open_module(byref(module), os.fsencode(binary), os.fsencode(data))
        if code:
            raise RuntimeError(f"obs_open_module failed with code {code}")
        for language, entries in (("ja-JP", japanese), ("en-US", english)):
            if language == "en-US":
                obs.obs_set_locale(b"en-US")
            for key, expected in entries.items():
                actual = c_char_p()
                if not obs.obs_module_get_locale_string(module, key.encode(), byref(actual)):
                    raise ValueError(f"{language} missing {key!r}")
                if actual.value != expected.encode():
                    raise ValueError(f"{language} {key!r} returned {actual.value!r}")
            print(f"Verified {len(entries)} {language} strings in the packaged module")
    finally:
        obs.obs_shutdown()


if __name__ == "__main__":
    with TemporaryDirectory() as root, tarfile.open(sys.argv[1]) as package:
        package.extractall(root, filter="data")
        verify(Path(root) / "obs-timestamp-memo")
