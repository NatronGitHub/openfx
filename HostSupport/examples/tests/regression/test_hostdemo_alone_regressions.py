"""Regression tests of hostDemo alone (no Python host, as functional/test_hostdemo_alone.py, whose conventions they
follow; the Makefile builds run them too): each names the issue or pull request of its bug. (Moved from
.github/scripts/hostdemo-checks.sh, https://github.com/NatronGitHub/openfx/issues/563.)"""

import re

import numpy as np
import pytest

from hostdemo_helpers import BASIC, CHOICES, NOISE, TESTER, hostdemo, hostdemo_fails, hostdemo_ok, read_json, read_ppm

DEPTH_CONVERTER = "uk.co.thefoundry.DepthConverterExample"
GAMMA = "net.sf.openfx.gammaexample"
COLOURSPACE = "io.aswf.openfx.example.ColourspacePlugin"
CACHE = "hostDemoPluginCache.xml"
# hostDemo with its plug-in cache (in the run's directory)
WITH_CACHE = ["--no-std-paths", "--quiet"]


@pytest.mark.parametrize("depth", ["byte", "short", "float"])
def test_depth_converter_whole_pixels(tmp_path, hosts, views, plugin_ids, depth):
    """The DepthConverter example (Examples/DepthConverter) must address whole RGBA pixels, not
    components: on the ramp (x + 0.5) / 720 it gives back the ramp, i.e. round((2x + 1) * 255 / 1440) in the 8-bit
    PPM, at every depth (hostDemo has no multiple clip depths: the output depth is the input's). In shorts, the ramp's
    right half (> 32768) caught an int overflow in 65535 * 65535 that unoptimised clang builds showed
    (https://github.com/NatronGitHub/openfx/issues/428)."""
    if DEPTH_CONVERTER not in plugin_ids:
        pytest.skip("no DepthConverter example (Examples/DepthConverter) on OFX_TEST_PLUGIN_PATH")
    hostdemo_ok(hosts, tmp_path, "-p", DEPTH_CONVERTER, "-d", depth, "-i", "Source=ramp", "--frames", "0", "-o",
                f"DepthConverter-{depth}")
    x = np.arange(720)
    expected = ((2 * x + 1) * 255 + 720) // 1440
    for s in views.sfx:
        a = read_ppm(tmp_path / f"DepthConverter-{depth}.0{s}.ppm")
        bad = np.argwhere(a != expected[None, :, None])
        assert not bad.size, (f"{s}: pixel ({bad[0][1]},{a.shape[0] - 1 - bad[0][0]}): {a[bad[0][0], bad[0][1]]}, "
                              f"expected {expected[bad[0][1]]}")


@pytest.mark.parametrize("message, args", [
    pytest.param("at most 1000000 pixels",
                 ["-p", NOISE, "-c", "general", "--frames", "0", "--window", "0,0,268435457,1"], id="huge-window"),
    pytest.param("given twice", ["-i", "Source=solid:1,0,0,1", "-i", "Source=ramp"], id="clip-twice"),
    pytest.param("given twice to 12 significant digits", ["--frames", "0.1234567890123,0.1234567890124"],
                 id="same-file-name"),
    pytest.param("is not finite", ["-d", "float", "-i", "Source=file:nan.pfm"], id="nan-pfm"),
])
def test_review_117_123_refusals(tmp_path, hosts, message, args):
    """The fixes of the review of https://github.com/NatronGitHub/openfx/pull/117 to
    https://github.com/NatronGitHub/openfx/pull/123 (cf8bbe4f): huge windows, a clip given twice, times that give the
    same file name and non-finite PFM inputs are refused."""
    (tmp_path / "nan.pfm").write_bytes(b"Pf\n1 1\n-1.0\n\x00\x00\xc0\x7f")
    hostdemo_fails(hosts, tmp_path, message, *args)


def test_review_117_123_unsorted_frames(tmp_path, hosts, views):
    """The review of https://github.com/NatronGitHub/openfx/pull/117 to https://github.com/NatronGitHub/openfx/pull/123
    (cf8bbe4f): a non-sequential --frames list is rendered as such, each frame once."""
    hostdemo_ok(hosts, tmp_path, "-d", "float", "--frames", "2,0,1", "-o", "Unsorted", "--report", "r.json")
    assert [(x["time"], x["view"]) for x in read_json(tmp_path / "r.json")["renders"]] == \
        [(t, v) for t in (2, 0, 1) for v in range(views.count)]


def test_gamma_overflow_under_zero_mask(tmp_path, hosts):
    """Degenerate inputs must not make NaNs (the NaN audit, https://github.com/NatronGitHub/openfx/pull/152): the
    gamma example, where the mask is 0, gives the source unchanged, even if the gamma overflows (1e30^10 is infinite,
    and inf*0 was NaN). The report's NaN count must also work with -ffast-math, where std::isnan and x != x are folded
    to false."""
    hostdemo_ok(hosts, tmp_path, "-p", GAMMA, "-c", "general", "-d", "float", "--frames", "0", "-i",
                "Source=solid:1e30,1e30,1e30,1", "-i", "Mask=solid:0,0,0,0", "scale=10", "-o", "Gamma0", "--report",
                "gamma0.json")
    o = read_json(tmp_path / "gamma0.json")["renders"][0]["output"]
    assert o["nan"] == 0 and o["min"] == o["max"] and all(abs(v - 1e30) < 1e24 for v in o["min"][:3]), o


def test_percent_in_messages(tmp_path, hosts):
    """Support's sendMessage passes the text as a "%s" argument of the message suite's printf format: a '%' in a
    message (a file name, an error text) is shown as is; it was the format, and gave stack garbage
    (https://github.com/NatronGitHub/openfx/pull/133)."""
    hostdemo_ok(hosts, tmp_path, "-p", TESTER, "-s", "messageText=100% done: %d %s %x %%", "--frames", "0", "--query",
                "--report", "percent.json")
    t = "100% done: %d %s %x %%"
    assert [(m["kind"], m["text"]) for m in read_json(tmp_path / "percent.json")["messages"]] == \
        [("message", t), ("persistentMessage", t)]


def test_strchoice_log_shows_the_stored_value(tmp_path, hosts):
    """-s of a StrChoice value that isn't one of its enums: the default, with a warning, and the log (without --quiet)
    shows the value stored, not the one given (https://github.com/NatronGitHub/openfx/issues/402)."""
    log = hostdemo_ok(hosts, tmp_path, "-p", CHOICES, "-s", "blue_choice=blue_2", "--frames", "0", "--query",
                      options=["--no-std-paths", "--no-cache"])
    assert 'is not one of its enums, using its default "blue_0.0"' in log, log
    assert re.search(r"^Set parameter blue_choice = blue_0\.0$", log, re.M), log


def _plugin_block(name, text):
    """The <plugin name="name" ...>...</plugin> element of a plug-in cache file."""
    m = re.search(r'<plugin name="' + re.escape(name) + r'".*?</plugin>', text, re.S)
    assert m, f"{name} is not in the cache"
    return m


def test_stale_cache_describes_what_the_plugin_says(tmp_path, hosts):
    """A plug-in cache that is still valid for its binary (same modification time and size) may hold a label, grouping
    or contexts that the plug-in no longer describes (openfx-gmic's plug-ins come from user data): --describe and
    --report give what the describe action set, not the cache (https://github.com/NatronGitHub/openfx/issues/319)."""
    hostdemo_ok(hosts, tmp_path, "-p", BASIC, "--describe", "stale.json", options=WITH_CACHE)  # (writes the cache)
    cache = tmp_path / CACHE
    text = cache.read_text()
    m = _plugin_block(BASIC, text)
    block = re.sub(r'(name="OfxPropLabel"[^\n]*\n\s*<value index="0" value=)"Gain"', r'\1"Stale"', m.group(0))
    block = re.sub(r'(name="OfxImageEffectPluginPropGrouping"[^\n]*\n\s*<value index="0" value=)"OFX"', r'\1"Stale"',
                   block)
    block = re.sub(r'\n\s*<value index="2" value="OfxImageEffectContextPaint" />', "", block)
    assert block.count('value="Stale"') == 2 and "ContextPaint" not in block, "the cache wasn't edited"
    cache.write_text(text[:m.start()] + block + text[m.end():])
    hostdemo_ok(hosts, tmp_path, "-p", BASIC, "--describe", "stale.json", options=WITH_CACHE)
    hostdemo_ok(hosts, tmp_path, "-p", BASIC, "-c", "general", "-i", "Mask=none", "--frames", "0", "--report",
                "stale-report.json", options=WITH_CACHE)
    r = read_json(tmp_path / "stale.json")
    assert (r["plugin"]["label"], r["plugin"]["grouping"]) == ("Gain", "OFX"), r["plugin"]
    assert sorted(r["contexts"]) == ["OfxImageEffectContextFilter", "OfxImageEffectContextGeneral",
                                     "OfxImageEffectContextPaint"], list(r["contexts"])
    r = read_json(tmp_path / "stale-report.json")
    assert (r["plugin"]["label"], r["plugin"]["grouping"]) == ("Gain", "OFX"), r["plugin"]


def test_stale_cache_finds_plugins_by_identifier(tmp_path, hosts, plugin_ids):
    """The plug-in cache stays valid while a binary's mtime and size don't change, but the binary's list of plug-ins
    may change (e.g. openfx-gmic's depends on a user file): a cached plug-in must be the one with its identifier and
    version, at another index if it moved, or none. The cache of the ColourSpace example (Basic, Core, Full; CMake
    builds only) is edited as if Basic had been at index 7 (out of range: the bounds check, then the scan), and Core had
    been another plug-in, Gone (https://github.com/NatronGitHub/openfx/issues/317,
    https://github.com/NatronGitHub/openfx/pull/318). (The describe output can't tell these plug-ins apart: it has
    the cached label.)"""
    if f"{COLOURSPACE}Core" not in plugin_ids:
        pytest.skip("no ColourSpace example (Examples/ColourSpace) on OFX_TEST_PLUGIN_PATH")
    hostdemo_ok(hosts, tmp_path, "-p", f"{COLOURSPACE}Basic", "--describe", "scan.json", options=WITH_CACHE)
    cache = tmp_path / CACHE
    text = cache.read_text()
    edited = text.replace(f'name="{COLOURSPACE}Basic" index="0"', f'name="{COLOURSPACE}Basic" index="7"')
    edited = edited.replace(f'name="{COLOURSPACE}Core"', f'name="{COLOURSPACE}Gone"')
    assert f'name="{COLOURSPACE}Basic" index="7"' in edited and f'name="{COLOURSPACE}Gone"' in edited, \
        "the cache wasn't edited"
    cache.write_text(edited)
    log = hostdemo_ok(hosts, tmp_path, "-p", f"{COLOURSPACE}Basic", "--describe", "moved.json", options=WITH_CACHE)
    assert re.search(f"stale plug-in cache: .* has {re.escape(COLOURSPACE)}Basic 1.0 at another index; clear the "
                     "OpenFX plug-in cache", log), log
    p = hostdemo(hosts, tmp_path, "-p", f"{COLOURSPACE}Gone", "--describe", "gone.json", options=WITH_CACHE)
    assert p.returncode != 0, f"another plug-in was used for one the binary no longer has\n{p.stdout}"
    assert re.search(f"stale plug-in cache: .* no longer has {re.escape(COLOURSPACE)}Gone 1.0; clear the OpenFX "
                     "plug-in cache", p.stdout), p.stdout

