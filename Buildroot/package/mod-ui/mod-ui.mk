################################################################################
#
# mod-ui
#
# MOD Audio's web UI: a tornado application that draws pedalboards, renders
# per-plugin interfaces from the modgui data in a plugin's TTL, and drives
# mod-host over TCP 5555.
#
# Like mod-host, VERSION IS A COMMIT rather than a tag - upstream does not tag
# releases. Bump this sha to move forward. Chosen commit is master as of
# 2026-02-27.
#
# Two things get built:
#   utils/       a C/C++ shared library (libmod_utils.so) linking lilv, jack
#                and alsa, loaded from Python via ctypes
#   the app      Python packages mod/ and modtools/, plus html/ assets which
#                setup.py's data_files installs to share/mod/html
#
# TORNADO: this needs python-tornado4 (4.3), NOT Buildroot's python-tornado
# (6.4.2). mod-ui uses web.asynchronous, gen.engine and gen.Task, all removed
# in tornado 6.0. See package/python-tornado4.
#
################################################################################

MOD_UI_VERSION = 0467c103d6dab0da18fe4d1762de164ced57f0b6
MOD_UI_SITE = $(call github,mod-audio,mod-ui,$(MOD_UI_VERSION))
MOD_UI_LICENSE = AGPL-3.0+
MOD_UI_LICENSE_FILES = LICENSE
MOD_UI_SETUP_TYPE = setuptools

MOD_UI_DEPENDENCIES = \
	host-pkgconf \
	jack2 \
	lilv \
	alsa-lib \
	python-tornado4 \
	python-pyserial \
	python-aggdraw \
	python-pillow \
	python-pycryptodomex

# setup.py's build subclass shells out with a bare `os.system("make -C utils")`,
# so the utils Makefile picks up CC/CXX/CFLAGS/LDFLAGS from the ENVIRONMENT.
# Without these it would silently build libmod_utils.so with the *host*
# compiler - and because os.system()'s return value is never checked, a failure
# there does not fail the build either. Hence the post-build sanity check below.
MOD_UI_ENV = $(TARGET_CONFIGURE_OPTS)

# LoopPad's own images, which patch 0015 refers to. Copied into the source tree
# so that setup.py installs them with the rest of html/img.
define MOD_UI_ADD_ART
	cp $(MOD_UI_PKGDIR)/art/looppad-header.png \
		$(MOD_UI_PKGDIR)/art/looppad-watermark.png $(@D)/html/img/
	cp $(MOD_UI_PKGDIR)/art/looppad-icon-*.png $(@D)/html/img/favicon/
endef
MOD_UI_POST_PATCH_HOOKS += MOD_UI_ADD_ART

# Fail loudly if libmod_utils.so is missing or was built for the wrong
# architecture. Without this, a bad utils build only surfaces at runtime on the
# device as an obscure ctypes error.
define MOD_UI_CHECK_UTILS
	if [ ! -f $(@D)/utils/libmod_utils.so ]; then \
		echo "ERROR: mod-ui: utils/libmod_utils.so was not built."; \
		echo "       setup.py runs 'make -C utils' via os.system() and ignores"; \
		echo "       failures, so check the build log above for the real error."; \
		exit 1; \
	fi
	if ! file $(@D)/utils/libmod_utils.so | grep -q 'ARM aarch64'; then \
		echo "ERROR: mod-ui: utils/libmod_utils.so is not an aarch64 object:"; \
		file $(@D)/utils/libmod_utils.so; \
		echo "       the cross compiler was not picked up by 'make -C utils'."; \
		exit 1; \
	fi
endef
MOD_UI_POST_BUILD_HOOKS += MOD_UI_CHECK_UTILS

# setup.py declares its data_files with paths relative to the install prefix:
#
#   data_files=[ (('share/mod/html'), glob('html/*.html')), ... ]
#
# The wheel installer resolves those against / rather than /usr, so the UI
# assets and the default pedalboard end up in /share/mod/ at the filesystem
# root. mod-ui itself looks for them under sys.prefix:
#
#   HTML_DIR = os.environ.get('MOD_HTML_DIR', join(sys.prefix, 'share/mod/html/'))
#
# which on the target is /usr/share/mod/html/. Move them where mod-ui expects
# rather than pointing MOD_HTML_DIR at a non-standard top-level /share.
define MOD_UI_FIX_DATA_DIR
	if [ -d $(TARGET_DIR)/share/mod ]; then \
		mkdir -p $(TARGET_DIR)/usr/share; \
		cp -a $(TARGET_DIR)/share/mod/. $(TARGET_DIR)/usr/share/mod/; \
		rm -rf $(TARGET_DIR)/share/mod; \
		rmdir $(TARGET_DIR)/share 2>/dev/null || true; \
	fi
	if [ ! -f $(TARGET_DIR)/usr/share/mod/html/index.html ]; then \
		echo "ERROR: mod-ui: /usr/share/mod/html/index.html is missing;"; \
		echo "       the web UI has no assets to serve."; \
		exit 1; \
	fi
endef
MOD_UI_POST_INSTALL_TARGET_HOOKS += MOD_UI_FIX_DATA_DIR

$(eval $(python-package))
