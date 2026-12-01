"""hostDemo's host descriptor lists the depths, components and contexts it supports (openfx-misc#222: HostSupport left
them empty; fixed in #213). The lists are in one file, HostSupport/examples/tests/host_descriptor.json, that the
Python hosts' tests read too: ofxhost's in-process host must give the same three
(HostSupport/examples/python/tests/functional/test_isolate.py::test_inprocess_host_lists_hostdemos_depths), and
ofxh's own host the same with half added to the depths (HostSupport/python/tests/regression/test_host_descriptor.py),
so that a change to one host without the others fails (#449). hostDemo's lists are read from its C++ source
(hostdemo_helpers.hostdemo_host_strings(); no run of hostDemo prints them), as constant names."""

import pytest

from hostdemo_helpers import HOST_DESCRIPTOR, hostdemo_host_strings

PROPS = ["kOfxImageEffectPropSupportedPixelDepths", "kOfxImageEffectPropSupportedComponents",
         "kOfxImageEffectPropSupportedContexts"]


def test_host_descriptor_file_lists_these_props():
    """host_descriptor.json has exactly the three lists (and its comment), so that none is dropped from the check."""
    assert sorted(k for k in HOST_DESCRIPTOR if k != "comment") == sorted(PROPS)


@pytest.mark.parametrize("prop", PROPS, ids=["depths", "components", "contexts"])
def test_hostdemo_host_lists(prop):
    """hostDemo's Host constructor (HostSupport/examples/hostDemoHostDescriptor.cpp) sets the lists of
    host_descriptor.json, in that order: the depths of its image code (no half), its components and its contexts
    (openfx-misc#222, #213; moved from the Python hosts' tests, which compared with hostDemo's source, #449)."""
    assert hostdemo_host_strings(prop) == tuple(HOST_DESCRIPTOR[prop])
