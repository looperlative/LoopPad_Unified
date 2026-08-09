################################################################################
#
# python-pyserial
#
# Serial port library. Pulled in only because mod-ui lists it in
# requirements.txt for talking to MOD HMI hardware over a serial port. We run
# with MOD_DEV_HMI=1 (no MOD hardware interface), so it is imported but not
# meaningfully exercised - it still has to be present for mod-ui to start.
#
################################################################################

PYTHON_PYSERIAL_VERSION = 3.0
PYTHON_PYSERIAL_SOURCE = pyserial-$(PYTHON_PYSERIAL_VERSION).tar.gz
PYTHON_PYSERIAL_SITE = https://files.pythonhosted.org/packages/source/p/pyserial
PYTHON_PYSERIAL_LICENSE = BSD-3-Clause
PYTHON_PYSERIAL_LICENSE_FILES = LICENSE.txt
PYTHON_PYSERIAL_SETUP_TYPE = setuptools

$(eval $(python-package))
