"""Regression tests of the configuration file of the sample host's command line (ofxhost.config, read by
ofxhost.cli). The contract of the file is tested in functional/test_config.py."""

import pytest

from ofxhost import config
from ofxhost.testing import require_ofxh

require_ofxh()  # (the whole module: skipped, or failed with OFXH_REQUIRE=1)
from ofxhost import cli  # noqa: E402

pytestmark = pytest.mark.usefixtures("tmp_cwd")


def test_empty_option(monkeypatch, capsys):
    """--config '' is a usage error (status 2) that says so, not the current directory read as the file (#466,
    a2e4d29b)."""
    monkeypatch.setenv(config.ENV, config.NO_FILE)  # (no user's file, whatever happens)
    with pytest.raises(SystemExit) as e:
        cli.main(["--config", "", "list"])
    err = capsys.readouterr().err
    assert e.value.code == 2 and "--config: an empty file name" in err, err


def test_symlinked_file(tmp_path):
    """A symlinked file (as dotfile managers make) has its relative plugin_path entries relative to the link's
    directory, the path given, not the target's: they were relative to the target's (#466, a2e4d29b)."""
    target = tmp_path / "dotfiles" / "c.toml"
    target.parent.mkdir()
    target.write_text('plugin_path = ["rel"]\n')
    (tmp_path / "conf" / "rel").mkdir(parents=True)
    link = tmp_path / "conf" / "c.toml"
    try:
        link.symlink_to(target)
    except OSError as e:  # (Windows without the privilege to make symlinks)
        pytest.skip(f"no symlink: {e}")
    assert config.load(link).plugin_path == (str(tmp_path / "conf" / "rel"),)
