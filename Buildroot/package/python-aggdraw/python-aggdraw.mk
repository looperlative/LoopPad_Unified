################################################################################
#
# python-aggdraw
#
# Anti-Grain Geometry drawing bindings. mod-ui uses it to render pedalboard
# thumbnails and screenshots.
#
# 1.4.1, NOT the 1.3.11 that mod-ui's requirements.txt pins. 1.3.11 uses
# PyUnicode_AS_UNICODE and PyUnicode_GET_SIZE, legacy CPython APIs deprecated
# since 3.3 and gone from Python 3.11's headers (verified: no match under
# staging/usr/include/python3.11), so it simply cannot compile here:
#
#   aggdraw.cxx:336: error: 'PyUnicode_AS_UNICODE' was not declared in this scope
#
# The pin is a requirements.txt version, not an ABI constraint - mod-ui only
# uses the stable Draw/Pen/Brush API. 1.4.1 is free of those calls and still
# honours AGGDRAW_FREETYPE_ROOT.
#
# C++ extension. It bundles the AGG sources it needs (agg2/) so there is no
# external AGG dependency, but it links freetype for text rendering.
#
# setup.py normally hunts for freetype three ways, all of which inspect the
# BUILD machine and would be wrong here:
#
#   freetype-config --prefix        the host's freetype
#   ctypes find_library('freetype') the host's freetype
#   pkgconfig.variables('freetype2') a host python module we do not have
#
# It checks $AGGDRAW_FREETYPE_ROOT first and skips all of that when set, so
# pointing it at the staging sysroot is enough - no patch needed. FREETYPE_ROOT
# is consumed as <root>/include{,/freetype,/freetype2} and <root>/lib, which is
# exactly the staging layout.
#
# Without freetype it still builds, but HAVE_FREETYPE2 is undefined and text
# rendering is dropped from the extension, which would silently degrade
# pedalboard screenshots. So freetype is a hard dependency here rather than
# optional.
#
################################################################################

PYTHON_AGGDRAW_VERSION = 1.4.1
PYTHON_AGGDRAW_SOURCE = aggdraw-$(PYTHON_AGGDRAW_VERSION).tar.gz
PYTHON_AGGDRAW_SITE = https://files.pythonhosted.org/packages/source/a/aggdraw
PYTHON_AGGDRAW_LICENSE = MIT
PYTHON_AGGDRAW_LICENSE_FILES = LICENSE.txt
PYTHON_AGGDRAW_SETUP_TYPE = setuptools
PYTHON_AGGDRAW_DEPENDENCIES = freetype

# -fpermissive is required against modern freetype. The AGG sources bundled in
# aggdraw date from ~2011 and declare the glyph outline tag pointer as char*:
#
#   agg2/font_freetype/agg_font_freetype.cpp:174:
#     tags = outline.tags + first;
#     error: invalid conversion from 'unsigned char*' to 'char*' [-fpermissive]
#
# FT_Outline.tags was char* in the freetype of that era and is unsigned char*
# in freetype 2.13, which Buildroot ships. GCC classifies this as a
# -fpermissive diagnostic, so downgrading it to a warning is enough - the two
# types have identical representation and AGG only reads the tag bits.
# Patching the vendored AGG copy instead would mean carrying a patch against
# third-party sources aggdraw only embeds.
#
# The flag goes in CFLAGS as well as CXXFLAGS because distutils compiles .cpp
# sources with the CC command line; gcc emits a harmless "valid for C++ but not
# for C" warning for the C files.
PYTHON_AGGDRAW_ENV = \
	AGGDRAW_FREETYPE_ROOT=$(STAGING_DIR)/usr \
	CFLAGS="$(TARGET_CFLAGS) -fpermissive" \
	CXXFLAGS="$(TARGET_CXXFLAGS) -fpermissive"

$(eval $(python-package))
