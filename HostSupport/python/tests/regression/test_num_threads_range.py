"""Regression (#470, 4eb036c8): ofxh.set_num_threads() took a long long, so from 2**63 on nanobind raised TypeError
before the binding's own range check. Every out-of-range integer is now the range's ValueError. (The contract:
functional/test_multithread.py::test_num_threads.)"""

import pytest

ofxh = pytest.importorskip("ofxh")


@pytest.mark.parametrize("bad", [2**63, -2**63 - 1, 2**100], ids=["2**63", "-2**63-1", "2**100"])
def test_beyond_long_long(bad):
    """An integer outside long long's range is the range's ValueError, not nanobind's TypeError, and changes
    nothing."""
    saved = ofxh.num_threads()
    with pytest.raises(ValueError, match="between 1 and 4294967295"):
        ofxh.set_num_threads(bad)
    assert ofxh.num_threads() == saved
