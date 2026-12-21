"""Writes steam_interfaces.inc: the method order of each version of the Steam
interfaces a game reaches through C++ objects (ISteamClient, ISteamUser,
ISteamUserStats, ISteamUtils, ISteamApps).

A C++ game calls a Steam interface through its vtable, so a stand-in object
must have every method at the slot that version of the interface has it. Only
the order and the names are taken, from the versioned headers gbe_fork keeps
(sdk/steam/isteam<name><NNN>.h); an overloaded method is named as the flat API
names it (GetStat -> GetStatInt32, GetStatFloat).

    python core/steam/gen_interfaces.py > core/steam/steam_interfaces.inc

With --signatures it writes steam_signatures.inc instead: for adapters that
hand objects to a 32-bit Windows program (MSVC's thiscall: the callee pops
its arguments, so a stand-in must know their sizes even for a method it does
not answer), every method of more families with its return and parameter
kinds, "Name:R:P" -- R: v none, i 32 bits, q 64 bits (edx:eax), f float,
d double (st0), s a class returned through a hidden pointer (CSteamID);
P, one letter per parameter: i 4 bytes, q 8, f float, d double. The slots
are MSVC's: a method's overloads together where its first is declared, in
reverse order (GetStat(float*) before GetStat(int32*)).

    python core/steam/gen_interfaces.py --signatures > core/steam/steam_signatures.inc
"""

import json
import re
import sys
import urllib.request

REPO = "Detanup01/gbe_fork"
BRANCH = "dev"
# file stem -> (interface, the version string's pattern). The numbered
# headers name no version string; Steam's follow these patterns.
FAMILIES = {
    "isteamclient": ("ISteamClient", "SteamClient%03d"),
    "isteamuser": ("ISteamUser", "SteamUser%03d"),
    "isteamuserstats": ("ISteamUserStats", "STEAMUSERSTATS_INTERFACE_VERSION%03d"),
    "isteamutils": ("ISteamUtils", "SteamUtils%03d"),
    "isteamapps": ("ISteamApps", "STEAMAPPS_INTERFACE_VERSION%03d"),
}
TYPES = [("int32", "Int32"), ("float", "Float"), ("int64", "Int64"), ("double", "Double")]
SIGNATURE_FAMILIES = dict(FAMILIES, **{
    "isteamfriends": ("ISteamFriends", "SteamFriends%03d"),
    "isteamremotestorage": ("ISteamRemoteStorage", "STEAMREMOTESTORAGE_INTERFACE_VERSION%03d"),
    "isteammatchmaking": ("ISteamMatchmaking", "SteamMatchMaking%03d"),
    "isteammatchmakingservers": ("ISteamMatchmakingServers", "SteamMatchMakingServers%03d"),
    "isteamnetworking": ("ISteamNetworking", "SteamNetworking%03d"),
    "isteamgameserver": ("ISteamGameServer", "SteamGameServer%03d"),
    "isteamscreenshots": ("ISteamScreenshots", "STEAMSCREENSHOTS_INTERFACE_VERSION%03d"),
    "isteamhttp": ("ISteamHTTP", "STEAMHTTP_INTERFACE_VERSION%03d"),
})
# 64-bit integers by any name, passed and returned as such.
EIGHT = {"uint64", "int64", "uint64_t", "int64_t", "uint64_steamid", "SteamAPICall_t", "UGCHandle_t",
         "PublishedFileId_t", "PublishedFileUpdateHandle_t", "UGCFileWriteStreamHandle_t", "UGCQueryHandle_t",
         "UGCUpdateHandle_t", "SteamLeaderboard_t", "SteamLeaderboardEntries_t", "SteamItemInstanceID_t",
         "SteamInventoryUpdateHandle_t", "ClientUnifiedMessageHandle", "JobID_t", "ManifestId_t", "PartyBeaconID_t",
         "SteamNetworkingMicroseconds", "GID_t", "TxnID_t", "RTime64"}
# Classes: passed by value as their 8 bytes, returned through a hidden pointer.
CLASSES = {"CSteamID", "CGameID", "SteamIPAddress_t"}


def fetch(url):
    with urllib.request.urlopen(url) as r:
        return r.read().decode("utf-8", "replace")


def methods(source):
    out = []
    for line in source.splitlines():
        s = line.strip()
        if s.startswith("//") or not s.startswith("virtual "):
            continue
        m = re.match(r"virtual\s+.*?\b(\w+)\s*\((.*)", s)
        if m:
            out.append((m.group(1), m.group(2)))
    counts = {}
    for name, _ in out:
        counts[name] = counts.get(name, 0) + 1
    names = []
    for name, params in out:
        if counts[name] > 1:
            suffix = next((t for k, t in TYPES if re.search(r"\b%s\b" % k, params)), None)
            name = name + (suffix or str(len(names)))
        names.append(name)
    if len(set(names)) != len(names):
        raise SystemExit("an overload could not be told apart: %s" % names)
    return names


def class_body(source, family):
    """The body of the class the header is about: ISteamX, or ISteamXNNN."""
    m = re.search(r"\bclass\s+(%s\d*)\s*(?::[^{]*)?\{" % family, source)
    if not m:
        return source
    depth, i = 1, m.end()
    while i < len(source) and depth:
        depth += {"{": 1, "}": -1}.get(source[i], 0)
        i += 1
    return source[m.end():i]


def kind(decl, returning):
    decl = re.sub(r"\bSTEAM_\w+\s*\([^()]*\)|\bSTEAM_\w+\b", " ", decl)
    decl = re.sub(r"=.*", "", decl).strip()
    if "*" in decl or "&" in decl:
        return "i"
    words = re.findall(r"\w+", decl)
    words = [w for w in words if w not in ("const", "unsigned", "signed", "struct", "enum", "virtual")]
    if not words or words == ["void"]:
        return "v" if returning else ""
    names = set(words if returning else words[:-1] or words)
    if "float" in names:
        return "f"
    if "double" in names:
        return "d"
    if names & CLASSES:
        return "s" if returning else "q"
    if names & EIGHT or len(re.findall(r"\blong\b", decl)) >= 2:
        return "q"
    return "i"


def signatures(source, family):
    body = class_body(source, family)
    out = []
    for m in re.finditer(r"virtual\s+([^;{]*?)\b(\w+)\s*\(", body):
        start = m.end()
        depth, i = 1, start
        while i < len(body) and depth:
            depth += {"(": 1, ")": -1}.get(body[i], 0)
            i += 1
        params = body[start:i - 1]
        params = re.sub(r"//[^\n]*|/\*.*?\*/", " ", params, flags=re.S)
        parts = [p.strip() for p in params.split(",")] if params.strip() else []
        letters = "".join(kind(p, False) for p in parts)
        out.append((m.group(2), params, kind(m.group(1), True) or "v", letters))
    names = methods("\n".join("virtual %s %s(%s" % ("x", n, p.replace("\n", " ")) for n, p, _, _ in out))
    # MSVC's vtable: each name's overloads where the first is, last declared first.
    slots, start = [], {}
    for k, (base, _, r, p) in enumerate(out):
        entry = (names[k], r, p)
        if base in start:
            slots.insert(start[base], entry)
            for b in start:
                if start[b] > start[base]:
                    start[b] += 1
        else:
            start[base] = len(slots)
            slots.append(entry)
    return slots


def version_string(source):
    for line in source.splitlines():
        m = re.match(r'\s*#define\s+\w*INTERFACE_VERSION\w*\s+"([^"]+)"', line)
        if m:
            return m.group(1)
    return None


def main():
    sigs = "--signatures" in sys.argv[1:]
    families = SIGNATURE_FAMILIES if sigs else FAMILIES
    tree = json.loads(fetch("https://api.github.com/repos/%s/git/trees/%s?recursive=1" % (REPO, BRANCH)))
    paths = sorted(t["path"] for t in tree["tree"])
    rows = {}
    for path in paths:
        m = re.fullmatch(r"sdk/steam/(isteam[a-z]+?)(\d{3})?\.h", path)
        if not m or m.group(1) not in families:
            continue
        family, pattern = families[m.group(1)]
        source = fetch("https://raw.githubusercontent.com/%s/%s/%s" % (REPO, BRANCH, path))
        # The current version is the unnumbered header, which names its string.
        version = pattern % int(m.group(2)) if m.group(2) else version_string(source)
        if not version:
            print("no version string in %s" % path, file=sys.stderr)
            continue
        rows[version] = (family, version, signatures(source, family) if sigs else methods(source))
    rows = [rows[k] for k in sorted(rows)]
    if sigs:
        write_signatures(rows)
        return

    w = sys.stdout.write
    w("// Generated by gen_interfaces.py from the versioned interface headers in\n")
    w("// %s (sdk/steam). Method names only, in vtable order. Do not edit.\n\n" % REPO)
    for family, version, names in rows:
        w("static const char* const k_%s[] = {\n" % re.sub(r"\W", "_", version))
        for i in range(0, len(names), 4):
            w("    " + " ".join('"%s",' % n for n in names[i:i + 4]) + "\n")
        w("};\n")
    w("\nstatic const SteamInterfaceVersion k_steam_interfaces[] = {\n")
    for family, version, names in rows:
        ident = "k_" + re.sub(r"\W", "_", version)
        w('    {"%s", "%s", %s, sizeof %s / sizeof %s[0]},\n' % (version, family, ident, ident, ident))
    w("};\n")


def write_signatures(rows):
    w = sys.stdout.write
    w("// Generated by gen_interfaces.py --signatures from the versioned interface\n")
    w("// headers in %s (sdk/steam): each method in vtable order as Name:R:P\n" % REPO)
    w("// (see the script). Do not edit.\n\n")
    for family, version, sig in rows:
        w("static const char* const k_sig_%s[] = {\n" % re.sub(r"\W", "_", version))
        for i in range(0, len(sig), 3):
            w("    " + " ".join('"%s:%s:%s",' % s for s in sig[i:i + 3]) + "\n")
        w("};\n")
    w("\nstatic const SteamInterfaceSignatures k_steam_signatures[] = {\n")
    for family, version, sig in rows:
        ident = "k_sig_" + re.sub(r"\W", "_", version)
        w('    {"%s", "%s", %s, sizeof %s / sizeof %s[0]},\n' % (version, family, ident, ident, ident))
    w("};\n")


main()
