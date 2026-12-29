# Tell Buildroot to use the local kernel tree instead of downloading.
# Buildroot rsyncs this directory into output/build/linux-custom/ on each build.
# setup.sh clones raspberrypi/linux (rpi-6.12.y) into build/linux; PREEMPT_RT is
# in-tree in 6.12, so there is no separate RT patch to apply.
LINUX_OVERRIDE_SRCDIR = $(BR2_EXTERNAL_LOOPPAD_JACK_PATH)/build/linux

# The kernel records who built it and where, and shows it in /proc/version. Use
# fixed names instead of the user and computer that happened to build the image.
export KBUILD_BUILD_USER = looppad
export KBUILD_BUILD_HOST = looppad-build
