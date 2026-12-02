#!/usr/bin/env python3
"""Print incoming MIDI events from an ALSA port on Linux."""

import argparse
import os
import re
import shutil
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--list", action="store_true", help="list available input sources"
    )
    mode.add_argument(
        "--raw", action="store_true", help="dump the USB MIDI port's bytes in hex"
    )
    parser.add_argument(
        "port", nargs="?", help="ALSA source such as 24:0, or hw:2,0,0 with --raw"
    )
    args = parser.parse_args()

    if args.list and args.port is not None:
        parser.error("--list does not take a port")
    if args.raw and args.port is not None and not re.fullmatch(
        r"hw:[\w-]+(?:,\d+){0,2}", args.port
    ):
        parser.error("use a hardware port listed by --raw, for example hw:2,0,0")
    if not args.raw and args.port is not None and not re.fullmatch(
        r"\d+:\d+", args.port
    ):
        parser.error("use a numeric ALSA source from --list, for example 24:0")

    backend = "amidi" if args.raw else "aseqdump"
    executable = shutil.which(backend)
    if executable is None:
        parser.exit(1, f"{backend} is missing. Install your Linux distribution's alsa-utils package.\n")

    if args.port is None:
        command = [executable, "-l"]
    elif args.raw:
        command = [executable, "-p", args.port, "-d", "-a", "-c"]
    else:
        command = [executable, "-p", args.port]

    os.execv(executable, command)


if __name__ == "__main__":
    sys.exit(main())
