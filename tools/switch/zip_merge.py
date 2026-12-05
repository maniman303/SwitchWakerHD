#!/usr/bin/env python3
"""Append another zip's entries into a zip (package_release.sh adds a submodule's contents to a `git archive`,
which does not include submodules). Order, names, timestamps, compression and attributes are kept as they are;
an added entry whose name already exists in TARGET is not added twice.

usage: zip_merge.py TARGET.zip ADD.zip
"""
import os
import sys
import zipfile


def merge(target, add):
    with zipfile.ZipFile(add) as z:
        added = [(info, z.read(info)) for info in z.infolist()]
    with zipfile.ZipFile(target) as z:
        existing = [(info, z.read(info)) for info in z.infolist()]
    names = {info.filename for info, _ in existing}
    tmp = target + ".part"
    with zipfile.ZipFile(tmp, "w") as out:
        for info, data in existing:
            out.writestr(info, data)
        for info, data in added:
            if info.filename in names:
                continue
            out.writestr(info, data)
            names.add(info.filename)
    os.replace(tmp, target)


def main(argv):
    if len(argv) != 3:
        sys.exit(__doc__)
    merge(argv[1], argv[2])


if __name__ == "__main__":
    main(sys.argv)
