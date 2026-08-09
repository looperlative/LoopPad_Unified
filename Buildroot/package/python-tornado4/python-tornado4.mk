################################################################################
#
# python-tornado4
#
# Tornado 4.3, pinned deliberately. mod-ui's webserver.py uses three tornado
# APIs that were all removed in tornado 6.0 (which is what Buildroot's
# python-tornado package ships):
#
#   web.asynchronous   32 uses   suppress auto-finish() so a handler can
#                                complete later
#   gen.engine         31 uses   legacy generator runner, returns nothing
#                                awaitable (hence the need for asynchronous)
#   gen.Task           45 uses   adapt a callback-style function into
#                                something yieldable
#
# Those 45 gen.Task calls resolve to ~20 callback-style functions in
# mod/session.py and mod/host.py, so moving to tornado 6 is a rewrite of
# mod-ui's async core, not a decorator swap. Upstream mod-ui is actively
# maintained (commits through 2026) and has deliberately stayed on 4.3 -
# their requirements.txt carries a note about making it Python 3.10
# compatible rather than a port. Following them keeps us on the combination
# they actually test.
#
# The single Python 3.10+ incompatibility is patched here; see
# 0001-httputil-use-collections.abc-on-Python-3.10.patch.
#
# The 4.3 sdist ships no LICENSE file; setup.py declares Apache-2.0.
#
################################################################################

PYTHON_TORNADO4_VERSION = 4.3
PYTHON_TORNADO4_SOURCE = tornado-$(PYTHON_TORNADO4_VERSION).tar.gz
PYTHON_TORNADO4_SITE = https://files.pythonhosted.org/packages/source/t/tornado
PYTHON_TORNADO4_LICENSE = Apache-2.0
PYTHON_TORNADO4_SETUP_TYPE = setuptools

# Drop the bundled test suite. tornado/test/asyncio_test.py:45 contains
#
#   x = yield asyncio.async(
#
# and `async` became a reserved word in Python 3.7, so that file is a hard
# SyntaxError on the Python 3.12 we build - not an import-time failure but a
# *parse* failure, which breaks Buildroot's byte-compile pass over the target
# during target-finalize:
#
#   SyntaxError: invalid syntax
#   make[1]: *** [Makefile:734: target-finalize] Error 1
#
# An AST parse of all 78 files in tornado 4.3 finds this as the only file that
# will not parse, and nothing outside the test suite imports it. Removing the
# tests fixes the build and drops dead weight from the image. tornado/testing.py
# (the helper module, distinct from tornado/test/) is deliberately kept.
define PYTHON_TORNADO4_REMOVE_TESTS
	rm -rf $(TARGET_DIR)/usr/lib/python*/site-packages/tornado/test
endef
PYTHON_TORNADO4_POST_INSTALL_TARGET_HOOKS += PYTHON_TORNADO4_REMOVE_TESTS

$(eval $(python-package))
