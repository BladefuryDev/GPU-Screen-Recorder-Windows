"""Writes the manifest's proxy-stub block for the Game Bar SDK's private interfaces.

The interface list comes from the SDK readme, but each InterfaceId is read from
the SDK's own metadata (C++/WinRT headers generated from the private .winmd):
the 7.3.2607010 readme gives IXboxGameBarWidgetNotificationHost the GUID of
IXboxGameBarWidgetHost10, and Windows refuses to register a package that maps
one interface id twice.

    python -I make_proxystub.py <readme.txt> <generated private headers dir> <out.xml>
"""
import re
import sys
from pathlib import Path


def guids_from_headers(gen_dir: Path) -> dict:
    pat = re.compile(
        r"guid_v<winrt::Microsoft::Gaming::XboxGameBar::Private::(\w+)>\{\s*"
        r"0x([0-9A-Fa-f]+),\s*0x([0-9A-Fa-f]+),\s*0x([0-9A-Fa-f]+),\s*\{\s*((?:0x[0-9A-Fa-f]+,?\s*){8})\}")
    found = {}
    for header in gen_dir.rglob("*.h"):
        for m in pat.finditer(header.read_text(encoding="utf-8", errors="ignore")):
            name, d1, d2, d3, rest = m.groups()
            b = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]+)", rest)]
            found[name] = "%08X-%04X-%04X-%02X%02X-%s" % (
                int(d1, 16), int(d2, 16), int(d3, 16), b[0], b[1], "".join("%02X" % x for x in b[2:]))
    return found


def main(readme: Path, gen_dir: Path, out: Path) -> None:
    entries = re.findall(r'Name="Microsoft\.Gaming\.XboxGameBar\.Private\.(\w+)"\s+InterfaceId="([0-9A-Fa-f-]+)"',
                         readme.read_text(encoding="utf-8", errors="ignore"))
    guids = guids_from_headers(gen_dir)
    by_guid = {g: n for n, g in guids.items()}
    lines, seen = [], set()
    for name, readme_guid in dict.fromkeys(entries):  # keep readme order, drop repeats
        guid = guids.get(name)
        if not guid:
            # Misspelled name in the readme (e.g. IXboxGameBarActivityHost for
            # IXboxGameBarWidgetActivityHost): match it by id instead.
            real = by_guid.get(readme_guid.upper())
            if not real:
                print(f"warning: {name} is not in the private metadata, skipped")
                continue
            print(f"note: readme's {name} is {real} in the metadata")
            name, guid = real, readme_guid.upper()
        if guid in seen:
            print(f"warning: {name} repeats {guid}, skipped")
            continue
        seen.add(guid)
        lines.append(f'        <Interface Name="Microsoft.Gaming.XboxGameBar.Private.{name}" InterfaceId="{guid}" />')
    block = (
        '    <Extension Category="windows.activatableClass.proxyStub">\n'
        '      <ProxyStub ClassId="00000355-0000-0000-C000-000000000046">\n'
        '        <Path>Microsoft.Gaming.XboxGameBar.winmd</Path>\n'
        + "\n".join(lines) + "\n"
        '      </ProxyStub>\n'
        '    </Extension>')
    out.write_text(block, encoding="utf-8")
    print(f"{len(lines)} interfaces -> {out}")


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]))
