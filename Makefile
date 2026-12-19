# pdk-luneos - run legacy webOS PDK/SDL apps on LuneOS
#
# Cross-compiles the ARM softfp replacement libraries, plus the x86-64 PIpc host.
# There is no ARM cross-gcc on the dev box, so this uses clang + lld against a
# Debian armel sysroot (see tools/mk-sysroot.sh).
#
#   make sysroot     one-time: build the armel sysroot under $(SYSROOT)
#   make             build everything
#   make install     stage the built libs into the sysroot
#   make clean

TOP     := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
SYSROOT ?= $(TOP)/sysroot
OUT     ?= build

# ARMv7 softfp: same ABI the PDK toolchain emitted in 2010, and the same ABI
# Debian armel uses (EABI, soft-float calling convention).
TRIPLE  := arm-linux-gnueabi
GCCDIR  := $(SYSROOT)/usr/lib/gcc/$(TRIPLE)/12

# lld and patchelf are vendored under tools/host/ because this box has no
# system lld and no passwordless sudo. A system copy takes precedence if present.
# NB: must be the ld.lld symlink, not the lld binary - lld dispatches on argv[0].
LLD     ?= $(if $(wildcard $(TOP)/tools/host/ld.lld),$(TOP)/tools/host/ld.lld,\
             $(shell command -v ld.lld 2>/dev/null || echo ld.lld))
PATCHELF ?= $(if $(wildcard $(TOP)/tools/host/patchelf),$(TOP)/tools/host/patchelf,patchelf)
QEMU_ARM ?= $(if $(wildcard $(TOP)/tools/host/qemu-arm-static),$(TOP)/tools/host/qemu-arm-static,qemu-arm-static)

ARMCC   := clang --target=$(TRIPLE) -march=armv7-a -mfloat-abi=softfp -mfpu=vfpv3 \
           --sysroot=$(SYSROOT) -fuse-ld=$(LLD) -B$(GCCDIR) -L$(GCCDIR)
ARMCFLAGS := -O2 -fPIC -Wall -Wextra -Wno-unused-parameter

HOSTCC  ?= clang
HOSTCFLAGS := -O2 -Wall -static

HWGL_STANDINS := libEGL.so.1 libGLESv1_CM.so.1 libGLESv2.so.2
HWGL_ARM     := $(OUT)/hwgl/libhwgl.so $(addprefix $(OUT)/hwgl/,$(HWGL_STANDINS))
ARM_TARGETS  := $(OUT)/libpdl.so $(OUT)/libSDL-1.2.so.0 $(OUT)/egltest $(OUT)/crashcatch.so $(OUT)/libSDL_cinema.so $(OUT)/libGLES_CM.so \
               $(OUT)/libvfpvec.so $(OUT)/libgles2frame.so $(OUT)/libtitlefix.so $(OUT)/glfwd/libGLESv2.so $(OUT)/glfwd/libGLESv1_CM.so \
               $(OUT)/glfwd/libEGL_title.so $(OUT)/libcxxarmel.so $(OUT)/libselfexe.so $(OUT)/classic $(HWGL_ARM)
HOST_TARGETS := $(OUT)/pdkhost

all: $(ARM_TARGETS) $(HOST_TARGETS)

$(OUT):
	@mkdir -p $(OUT)

# --- the PDL rewrite -------------------------------------------------------
# Mirror the original libpdl's NEEDED set. Other Palm libraries were linked
# assuming libpdl would drag in libcurl/libssl/libsqlite3, and relied on those
# symbols being available transitively - drop them and 7+ titles die at load with
# "undefined symbol: curl_easy_init". --no-as-needed keeps them recorded even
# though this libpdl does not call into them itself.
$(OUT)/libpdl.so: src/libpdl.c src/present_geom.c src/present_geom.h src/pmlog_lock.c \
                  src/pdl_js.c src/hybrid_wire.c src/hybrid_wire.h src/sysv_shm.c src/meminfo.c | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -shared -Wl,-soname,libpdl.so -o $@ src/libpdl.c src/present_geom.c src/pmlog_lock.c \
	    src/pdl_js.c src/hybrid_wire.c src/sysv_shm.c src/meminfo.c -ldl -lpthread \
	    -L$(SYSROOT)/usr/lib -Wl,--no-as-needed \
	    -l:libcurl.so.4 -l:libssl.so.0.9.8 -l:libcrypto.so.0.9.8 -l:libsqlite3.so.0

# --- SDL 1.2 shim over sdl12-compat ---------------------------------------
# The stock sdl12-compat has soname libSDL-1.2.so.0, which we want to own, so it
# is renamed to libSDL12compat.so.0 (done by mk-sysroot.sh) and chained to here.
# sdl12-compat is needed though no symbol of it is named: the shim finds its
# calls with dlsym(RTLD_NEXT), so --as-needed would drop it.
$(OUT)/libSDL-1.2.so.0: src/sdl_webos_shim.c src/present_geom.c src/present_geom.h src/palm_glattr.c src/palm_glattr.h \
                        src/accel.c src/accel.h src/swframe.c src/swframe.h src/hugepages.c src/sdl_rwops.c \
                        src/deadhosts.c src/card_fullscreen.c src/card_fullscreen.h | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -shared -Wl,-soname,libSDL-1.2.so.0 -o $@ src/sdl_webos_shim.c src/present_geom.c src/palm_glattr.c \
	    src/accel.c src/swframe.c src/hugepages.c src/sdl_rwops.c src/deadhosts.c src/card_fullscreen.c -L$(SYSROOT)/usr/lib \
	    -Wl,--no-as-needed -l:libSDL12compat.so.0 -Wl,--as-needed -ldl -pthread

# --- minimal EGL/GLES2 probe (no SDL involved) ----------------------------
$(OUT)/egltest: src/egltest.c | $(OUT)
	$(ARMCC) -O1 -Wall -o $@ $< -L$(SYSROOT)/usr/lib -l:libEGL.so.1 -l:libGLESv2.so.2

# --- GLES1 extension entry points Mesa does not export --------------------
$(OUT)/libGLES_CM.so: src/gles_oes_shim.c src/texdecode.c src/texdecode.h src/present_geom.c src/present_geom.h | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -shared -Wl,-soname,libGLES_CM.so -o $@ src/gles_oes_shim.c src/texdecode.c src/present_geom.c \
	    -L$(SYSROOT)/usr/lib -l:libGLESv1_CM.so.1 -l:libEGL.so.1 -ldl

# --- stub for Palm's media-service video library ---------------------------
$(OUT)/libSDL_cinema.so: src/sdl_cinema_stub.c | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -shared -Wl,-soname,libSDL_cinema.so -o $@ $< -pthread

# --- VFP short vectors, for titles whose CPU dropped them -----------------
# Preloaded by pdk-run. -ffp-contract=off: VMLA rounds twice, as emulated;
# -fno-math-errno: the square root must not touch errno in a signal handler.
$(OUT)/libvfpvec.so: src/vfpvec_preload.c src/vfpvec.c src/vfpvec.h | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -fvisibility=hidden -ffp-contract=off -fno-math-errno -shared -Wl,-soname,libvfpvec.so \
	    -o $@ src/vfpvec_preload.c src/vfpvec.c -lm

# --- the offscreen frame for GLES 2 titles, preloaded by pdk-run ------------
# No NEEDED on libGLESv2 or libEGL: every title gets it, and it finds both in
# the title's own process once the SDL shim starts it.
$(OUT)/libgles2frame.so: src/gles2_frame.c src/present_geom.c src/present_geom.h src/texdecode.c \
                          src/texdecode.h src/glsl_fixup.c src/glsl_fixup.h | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -fvisibility=hidden -shared -Wl,-soname,libgles2frame.so -o $@ \
	    src/gles2_frame.c src/present_geom.c src/texdecode.c src/glsl_fixup.c -ldl

# A libGLESv2.so that is libgles2frame in front of the real one, and a
# libGLESv1_CM.so that is libGLES_CM (which needs the real one), for titles
# that dlsym GL on a handle of their own (see the source). Needed in that
# order, so --no-as-needed: none is linked against for a symbol.
$(OUT)/glfwd/libGLESv2.so: src/gl_forward.c $(OUT)/libgles2frame.so | $(OUT)
	mkdir -p $(OUT)/glfwd
	$(ARMCC) $(ARMCFLAGS) -shared -Wl,-soname,libGLESv2.so -Wl,--no-as-needed -o $@ $< \
	    $(OUT)/libgles2frame.so -L$(SYSROOT)/usr/lib -l:libGLESv2.so.2

$(OUT)/glfwd/libGLESv1_CM.so: src/gl_forward.c $(OUT)/libGLES_CM.so | $(OUT)
	mkdir -p $(OUT)/glfwd
	$(ARMCC) $(ARMCFLAGS) -shared -Wl,-soname,libGLESv1_CM.so -Wl,--no-as-needed -o $@ $< \
	    $(OUT)/libGLES_CM.so

# libEGL as SDL2 opens it for a title that wraps eglCreateContext (see the source).
$(OUT)/glfwd/libEGL_title.so: src/egl_forward.c | $(OUT)
	mkdir -p $(OUT)/glfwd
	$(ARMCC) $(ARMCFLAGS) -shared -Wl,-soname,libEGL_title.so -Wl,--no-as-needed -o $@ $< \
	    -L$(SYSROOT)/usr/lib -l:libEGL.so.1 -ldl

# --- hwgl: a title's GL on the device's GPU (src/hwgl) -----------------------
# libhwgl.so encodes every EGL and GL call and sends it to pdk-hwgl, a helper
# of the device's own architecture that makes it through the system EGL. The
# stand-ins give it the names titles load; pdk-run puts usr/lib/hwgl first
# when PDK_HWGL=1. The encoders and decoder are generated (make hwgl-regen).
HWGL_DIR  := src/hwgl
HWGL_GEN  := $(HWGL_DIR)/gen
HWGL_INC  := -I$(HWGL_DIR) -I$(HWGL_GEN) -I$(HWGL_DIR)/include
HWGL_HDRS := $(wildcard $(HWGL_DIR)/*.h $(HWGL_GEN)/*.h)
HWGL_GUEST_SRC := $(HWGL_DIR)/guest.c $(HWGL_DIR)/compsize.c $(HWGL_GEN)/hwgl_gen_guest.c \
                  $(HWGL_GEN)/wayland-android-protocol.c
HWGL_HOST_SRC  := $(HWGL_DIR)/host.c $(HWGL_GEN)/hwgl_gen_host.c

$(OUT)/hwgl/libhwgl.so: $(HWGL_GUEST_SRC) $(HWGL_HDRS) | $(OUT)
	mkdir -p $(OUT)/hwgl
	$(ARMCC) $(ARMCFLAGS) -fvisibility=hidden $(HWGL_INC) -shared -Wl,-soname,libhwgl.so \
	    -Wl,-z,defs -Wl,-Bsymbolic-functions -o $@ $(HWGL_GUEST_SRC) \
	    $(SYSROOT)/usr/lib/$(TRIPLE)/libwayland-client.so.0 -ldl -lpthread

$(addprefix $(OUT)/hwgl/,$(HWGL_STANDINS)): $(OUT)/hwgl/%: $(HWGL_DIR)/standin.c $(OUT)/hwgl/libhwgl.so
	$(ARMCC) $(ARMCFLAGS) -shared -Wl,-soname,$* -Wl,--no-as-needed -o $@ $< \
	    -L$(OUT)/hwgl -l:libhwgl.so

# The helper, for the device: HWGL_CC is a compiler for the device's own
# architecture (aarch64 on the BraX3), not the titles'. It needs libEGL and libGLES loaded at startup, as
# libhybris cannot be dlopen'ed (static TLS), but takes every symbol with
# dlsym: so it links against empty libraries of those names, and builds
# without the device's.
HWGL_CC     ?= cc
HWGL_CFLAGS ?= -O2 -g
HWGL_WARN   := -Wall -Wextra -Wno-unused-parameter
HWGL_STUBS  := $(addprefix $(OUT)/hwgl-stubs/,$(HWGL_STANDINS))

$(HWGL_STUBS): $(OUT)/hwgl-stubs/%: $(HWGL_DIR)/standin.c
	mkdir -p $(OUT)/hwgl-stubs
	$(HWGL_CC) -shared -nostdlib -Wl,-soname,$* -o $@ $<

$(OUT)/pdk-hwgl: $(HWGL_HOST_SRC) $(HWGL_HDRS) $(HWGL_STUBS) | $(OUT)
	$(HWGL_CC) $(HWGL_CFLAGS) $(HWGL_WARN) $(HWGL_INC) $(LDFLAGS) -o $@ $(HWGL_HOST_SRC) -ldl \
	    -Wl,--no-as-needed $(HWGL_STUBS) -Wl,--as-needed

pdk-hwgl: $(OUT)/pdk-hwgl

# Regenerate src/hwgl/gen from the Khronos registry (gl.xml, not kept here)
# and the android_wlegl protocol.
REGISTRY ?= gl.xml
hwgl-regen:
	python3 tools/hwgl-gen.py $(REGISTRY) --extra tools/hwgl-extra.txt --out $(HWGL_GEN)
	wayland-scanner client-header $(HWGL_DIR)/protocol/wayland-android.xml \
	    $(HWGL_GEN)/wayland-android-client-protocol.h
	wayland-scanner private-code $(HWGL_DIR)/protocol/wayland-android.xml \
	    $(HWGL_GEN)/wayland-android-protocol.c

# --- one-word fixes to single titles' own code, preloaded by pdk-run --------
# libstdc++'s symbols at Debian armel's versions, for a title's own libstdc++
# under the PDK's Mesa (src/cxxarmel.c)
$(OUT)/libcxxarmel.so: src/cxxarmel.c src/cxxarmel.map | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -shared -Wl,-soname,libcxxarmel.so -Wl,--version-script=src/cxxarmel.map -o $@ \
	    src/cxxarmel.c -L$(SYSROOT)/usr/lib -l:libstdc++.so.6 -ldl

$(OUT)/libtitlefix.so: src/titlefix.c src/titlefix.h | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -fvisibility=hidden -shared -Wl,-soname,libtitlefix.so -o $@ src/titlefix.c

# /proc/self/exe as the title for one started through the loader (src/selfexe.c)
$(OUT)/libselfexe.so: src/selfexe.c src/selfexe.h | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -fvisibility=hidden -shared -Wl,-soname,libselfexe.so -o $@ src/selfexe.c -ldl

# --- Palm OS: the card MotionApps' Classic engine runs in (src/classic) ------
# The engine itself is not in this repository (docs/classic.md); the RPATH (not
# RUNPATH, which would not reach the libraries it loads in turn) finds it
# beside the executable. -rdynamic: the engine's calls into the C library go
# to the executable's own functions first. SDL2's headers are the host's, as
# the sysroot has none; -idirafter brings the part Debian keeps per machine.
SDL2_INC    ?= /usr/include/SDL2
SDL2_INC_MD ?= /usr/include/$(shell uname -m)-linux-gnu
# text.xml is webOS's text-input protocol, from webos-wayland-extensions.
CLASSIC_GEN := $(OUT)/classic-gen
CLASSIC_SRC := src/classic/host.c src/classic/engine.c src/classic/osk.c src/classic/classic_util.c
CLASSIC_HDR := src/classic/engine.h src/classic/osk.h src/classic/classic_util.h
$(CLASSIC_GEN)/text-protocol.c: src/classic/text.xml | $(OUT)
	mkdir -p $(CLASSIC_GEN)
	wayland-scanner client-header $< $(CLASSIC_GEN)/text-client-protocol.h
	wayland-scanner private-code $< $@
$(OUT)/classic: $(CLASSIC_SRC) $(CLASSIC_HDR) $(CLASSIC_GEN)/text-protocol.c | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -fvisibility=hidden -isystem $(SDL2_INC) -idirafter $(SDL2_INC_MD) \
	    -idirafter /usr/include -I$(CLASSIC_GEN) -rdynamic -o $@ \
	    $(CLASSIC_SRC) $(CLASSIC_GEN)/text-protocol.c -Wl,--disable-new-dtags -Wl,-rpath,'$$ORIGIN/engine/lib' \
	    -L$(SYSROOT)/usr/lib/$(TRIPLE) -l:libSDL2-2.0.so.0 -l:libwayland-client.so.0 -Wl,--allow-shlib-undefined -ldl -pthread

# The app, as a package appinstalld takes.
CLASSIC_ID  := org.webosports.app.classic
CLASSIC_VER := $(shell sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' apps/classic/appinfo.json)
CLASSIC_IPK := $(OUT)/$(CLASSIC_ID)_$(CLASSIC_VER)_all.ipk
.PHONY: classic-ipk
classic-ipk: $(CLASSIC_IPK)
# CLASSIC_ENGINE: MotionApps' files, which this repository does not hold:
# lib/libMA_*.so, palmos/rom0/ROM.bin and icon.png.
CLASSIC_ENGINE ?= apps/classic/engine
$(CLASSIC_IPK): $(OUT)/classic apps/classic/appinfo.json $(wildcard $(CLASSIC_ENGINE)/icon.png $(CLASSIC_ENGINE)/lib/* $(CLASSIC_ENGINE)/palmos/rom0/*)
	@for f in lib/libMA_PalmosLinuxDal.so palmos/rom0/ROM.bin icon.png; do \
	    test -f $(CLASSIC_ENGINE)/$$f || { echo "classic-ipk: $(CLASSIC_ENGINE)/$$f is missing, see docs/classic.md" >&2; exit 1; }; done
	rm -rf $(OUT)/classic-ipk $@
	mkdir -p $(OUT)/classic-ipk/data/usr/palm/applications/$(CLASSIC_ID)/engine $(OUT)/classic-ipk/control
	cp apps/classic/appinfo.json $(CLASSIC_ENGINE)/icon.png $(OUT)/classic-ipk/data/usr/palm/applications/$(CLASSIC_ID)/
	cp -r $(CLASSIC_ENGINE)/lib $(CLASSIC_ENGINE)/palmos $(OUT)/classic-ipk/data/usr/palm/applications/$(CLASSIC_ID)/engine/
	install -m 0755 $(OUT)/classic $(OUT)/classic-ipk/data/usr/palm/applications/$(CLASSIC_ID)/classic
	printf 'Package: %s\nVersion: %s\nArchitecture: all\nMaintainer: WebOS Ports\nDescription: Palm OS applications\nSection: misc\nPriority: optional\n' \
	    $(CLASSIC_ID) $(CLASSIC_VER) > $(OUT)/classic-ipk/control/control
	echo 2.0 > $(OUT)/classic-ipk/debian-binary
	tar --owner=0 --group=0 -czf $(OUT)/classic-ipk/control.tar.gz -C $(OUT)/classic-ipk/control ./control
	tar --owner=0 --group=0 -czf $(OUT)/classic-ipk/data.tar.gz -C $(OUT)/classic-ipk/data ./usr
	cd $(OUT)/classic-ipk && ar rc $(abspath $@) debian-binary control.tar.gz data.tar.gz

# --- LD_PRELOAD fault reporter (debugging aid) -----------------------------
$(OUT)/crashcatch.so: src/crashcatch.c | $(OUT)
	$(ARMCC) $(ARMCFLAGS) -funwind-tables -shared -o $@ $< -ldl

# --- PIpc host: runs natively on the target, not under emulation ----------
$(OUT)/pdkhost: src/pdkhost.c src/msgnames.h | $(OUT)
	$(HOSTCC) $(HOSTCFLAGS) -Isrc -o $@ $<

sysroot:
	PATH="$(TOP)/tools/host:$$PATH" tools/mk-sysroot.sh $(SYSROOT)

# Run the bundled PDK sample against the built stack (x86 dev box, via qemu-arm).
run: install
	cd testapp && $(QEMU_ARM) -L $(SYSROOT) -E LD_LIBRARY_PATH=/lib:/usr/lib \
	    -E SDL_VIDEODRIVER=$(or $(VIDEO),dummy) -E SDL_AUDIODRIVER=dummy \
	    -E PDL_DEBUG=1 -E PDK_SHIM_DEBUG=1 ./simple

# Reproduce the outstanding EGL failure in isolation.
egl: $(OUT)/egltest
	$(QEMU_ARM) -L $(SYSROOT) -E LD_LIBRARY_PATH=/lib:/usr/lib \
	    -E LIBGL_ALWAYS_SOFTWARE=1 -E GALLIUM_DRIVER=llvmpipe $(OUT)/egltest

install: $(ARM_TARGETS)
	install -d $(SYSROOT)/usr/lib
	install -m 0644 $(OUT)/libpdl.so $(SYSROOT)/usr/lib/
	install -m 0644 $(OUT)/libSDL-1.2.so.0 $(SYSROOT)/usr/lib/
	install -m 0644 $(OUT)/libSDL_cinema.so $(SYSROOT)/usr/lib/
	install -m 0644 $(OUT)/libGLES_CM.so $(SYSROOT)/usr/lib/
	install -m 0644 $(OUT)/libvfpvec.so $(SYSROOT)/usr/lib/
	install -m 0644 $(OUT)/libgles2frame.so $(SYSROOT)/usr/lib/
	install -m 0644 $(OUT)/libtitlefix.so $(SYSROOT)/usr/lib/
	install -m 0644 $(OUT)/libselfexe.so $(SYSROOT)/usr/lib/
	install -m 0644 $(OUT)/libcxxarmel.so $(SYSROOT)/usr/lib/
	install -d $(SYSROOT)/usr/lib/glfwd
	install -m 0644 $(OUT)/glfwd/libGLESv2.so $(OUT)/glfwd/libGLESv1_CM.so \
	    $(OUT)/glfwd/libEGL_title.so $(SYSROOT)/usr/lib/glfwd/
	install -d $(SYSROOT)/usr/lib/hwgl
	install -m 0644 $(HWGL_ARM) $(SYSROOT)/usr/lib/hwgl/
	ln -sf libEGL.so.1 $(SYSROOT)/usr/lib/hwgl/libEGL.so
	ln -sf libGLESv2.so.2 $(SYSROOT)/usr/lib/hwgl/libGLESv2.so
	ln -sf libSDL-1.2.so.0 $(SYSROOT)/usr/lib/libSDL.so
	@echo "staged into $(SYSROOT)/usr/lib"

# The tarball the device installer (tools/pdk-sysroot-assemble) downloads:
# pdk-run beside sysroot/usr/lib with the shims, laid out as /opt/pdk is.
# Entries are sorted, owned by root and dated at the commit, so one commit and
# toolchain give one checksum; publish it with the tarball for the recipe.
VERSION ?= $(shell git -C $(TOP) describe --always --dirty 2>/dev/null || echo unknown)
EPOCH   ?= $(shell git -C $(TOP) log -1 --format=%ct 2>/dev/null || echo 0)
DIST    := $(OUT)/pdk-luneos-armel-$(VERSION).tar.xz
DIST_LIBS := libpdl.so libSDL-1.2.so.0 libGLES_CM.so libSDL_cinema.so crashcatch.so libvfpvec.so \
             libgles2frame.so libtitlefix.so glfwd/libGLESv2.so glfwd/libGLESv1_CM.so \
             glfwd/libEGL_title.so libcxxarmel.so libselfexe.so \
             hwgl/libhwgl.so $(addprefix hwgl/,$(HWGL_STANDINS))

dist: $(DIST)

$(DIST): $(addprefix $(OUT)/,$(DIST_LIBS)) tools/pdk-run
	rm -rf $(OUT)/dist && mkdir -p $(OUT)/dist/sysroot/usr/lib
	install -m 0755 tools/pdk-run $(OUT)/dist/pdk-run
	for l in $(DIST_LIBS); do install -D -m 0644 $(OUT)/$$l $(OUT)/dist/sysroot/usr/lib/$$l; done
	ln -s libSDL-1.2.so.0 $(OUT)/dist/sysroot/usr/lib/libSDL.so
	ln -s libSDL-1.2.so.0 $(OUT)/dist/sysroot/usr/lib/libSDL-1.2.so
	ln -s libpdl.so $(OUT)/dist/sysroot/usr/lib/libPDL.so
	ln -s libEGL.so.1 $(OUT)/dist/sysroot/usr/lib/hwgl/libEGL.so
	ln -s libGLESv2.so.2 $(OUT)/dist/sysroot/usr/lib/hwgl/libGLESv2.so
	cd $(OUT)/dist && find . -mindepth 1 | LC_ALL=C sort | \
	    tar --no-recursion --owner=0 --group=0 --numeric-owner --mode=go-w --mtime=@$(EPOCH) \
	        -cf - -T - | xz -9 -T1 > $(abspath $@).tmp
	mv $@.tmp $@
	cd $(OUT) && sha256sum $(notdir $@) > $(notdir $@).sha256 && cat $(notdir $@).sha256

# Host unit tests for the parts that do not need an ARM sysroot.
HOSTCC ?= cc
test: $(OUT)/test_classic_util $(OUT)/test_cinema_stub $(OUT)/test_texdecode $(OUT)/test_present_geom \
      $(OUT)/test_card_fullscreen $(OUT)/test_palm_glattr \
      $(OUT)/test_sdl_shim $(OUT)/test_pmlog_lock $(OUT)/test_vfpvec $(OUT)/test_libpdl \
      $(OUT)/test_titlefix $(OUT)/test_accel $(OUT)/test_swframe $(OUT)/test_hugepages \
      $(OUT)/test_sdl_rwops $(OUT)/test_deadhosts $(OUT)/test_sdl_shim_local \
      $(OUT)/test_cxxarmel $(OUT)/test_cxxarmel_deb $(OUT)/test_glsl_fixup $(OUT)/test_pdl_js \
      $(OUT)/hybridtest/pdk-hybridd $(OUT)/hybridtest/fake_plugin $(OUT)/test_sysv_shm \
      $(OUT)/sysvtest/libPmLogLib.so $(OUT)/test_meminfo \
      $(OUT)/test_selfexe $(OUT)/selfexetest/libselfexe.so $(OUT)/selfexetest/selfexe_probe \
      $(OUT)/selfexetest/selfexe_probe_lost
	$(OUT)/test_cinema_stub
	$(OUT)/test_texdecode
	$(OUT)/test_glsl_fixup
	$(OUT)/test_present_geom
	$(OUT)/test_card_fullscreen
	$(OUT)/test_classic_util
	$(OUT)/test_palm_glattr
	$(OUT)/test_sdl_shim
	$(OUT)/test_sdl_shim_local
	$(OUT)/test_cxxarmel
	$(OUT)/test_cxxarmel_deb
	$(OUT)/test_pmlog_lock
	$(OUT)/test_vfpvec
	$(OUT)/test_libpdl
	$(OUT)/test_pdl_js
	python3 tests/test_hybridd.py $(OUT)/hybridtest/pdk-hybridd $(OUT)/hybridtest/fake_plugin
	$(OUT)/test_sysv_shm $(OUT)/sysvtest/libPmLogLib.so
	$(OUT)/test_meminfo
	$(OUT)/test_selfexe $(OUT)/selfexetest/libselfexe.so $(OUT)/selfexetest/selfexe_probe \
	    $(OUT)/selfexetest/selfexe_probe_lost
	$(OUT)/test_titlefix
	cd $(OUT) && ./test_accel
	$(OUT)/test_swframe
	$(OUT)/test_hugepages
	$(OUT)/test_sdl_rwops
	$(OUT)/test_deadhosts
	@if [ -n "$(YOCTO_X86)" ]; then $(MAKE) --no-print-directory test-gles-present; \
	 else echo "SKIP test_gles_present: needs a GLES 1 Mesa, give YOCTO_X86=<tmp>/sysroots-components/corei7-64"; fi
	@if pkg-config --exists glesv2 egl; then $(MAKE) --no-print-directory test-gles2-frame; \
	 else echo "SKIP test_gles2_frame: needs the host's GLES 2 and EGL (pkg-config glesv2 egl)"; fi
	@if pkg-config --exists glesv2 glesv1_cm egl; then $(MAKE) --no-print-directory test-gl-forward; \
	 else echo "SKIP test_gl_forward: needs the host's GLES 2, GLES 1 and EGL (pkg-config)"; fi
	@if pkg-config --exists egl wayland-client; then $(MAKE) --no-print-directory test-hwgl; \
	 else echo "SKIP test_hwgl: needs the host's EGL and libwayland-client (pkg-config egl wayland-client)"; fi
	python3 -I tests/test_assemble.py
	python3 -I tests/test_pdk_install.py
	python3 -I tests/test_classic_install.py
	@if pkg-config --exists sdl2 wayland-client; then $(MAKE) --no-print-directory test-classic-host; \
	 else echo "SKIP test_classic_host: needs the host's SDL2 and libwayland-client (pkg-config sdl2 wayland-client)"; fi
	python3 -I tests/test_pdk_run.py

# The GLES 2 frame on the host's Mesa, linked before libGLESv2 as pdk-run preloads it.
$(OUT)/gles2test/libgles2frame.so: src/gles2_frame.c src/present_geom.c src/present_geom.h \
                                    src/texdecode.c src/texdecode.h src/glsl_fixup.c \
                                    src/glsl_fixup.h | $(OUT)
	mkdir -p $(OUT)/gles2test
	$(HOSTCC) -O1 -g -fPIC -fvisibility=hidden -shared -Wall -Wextra -Wno-unused-parameter -o $@ \
	    src/gles2_frame.c src/present_geom.c src/texdecode.c src/glsl_fixup.c -ldl

$(OUT)/test_gles2_frame: tests/test_gles2_frame.c $(OUT)/gles2test/libgles2frame.so
	$(HOSTCC) -O1 -g -Wall -Wextra -rdynamic -o $@ tests/test_gles2_frame.c \
	    -Wl,--no-as-needed $(OUT)/gles2test/libgles2frame.so $$(pkg-config --libs glesv2 egl) \
	    -Wl,-rpath,$(abspath $(OUT)/gles2test)

# The same library in a title that never links libGLESv2: SDL2 opens it locally.
$(OUT)/test_gles2_local: tests/test_gles2_local.c $(OUT)/gles2test/libgles2frame.so
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_gles2_local.c \
	    -Wl,--no-as-needed $(OUT)/gles2test/libgles2frame.so $$(pkg-config --libs egl) -ldl \
	    -Wl,-rpath,$(abspath $(OUT)/gles2test)

# And behind another library's wrappers of GL entry points (our libGLES_CM's).
$(OUT)/gles2test/libglshadow.so: tests/gl_shadow_stub.c | $(OUT)
	mkdir -p $(OUT)/gles2test
	$(HOSTCC) -O1 -g -fPIC -shared -Wall -Wextra -o $@ $< -ldl

$(OUT)/test_gles2_shadowed: tests/test_gles2_shadowed.c $(OUT)/gles2test/libgles2frame.so \
                            $(OUT)/gles2test/libglshadow.so
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_gles2_shadowed.c \
	    -Wl,--no-as-needed $(OUT)/gles2test/libgles2frame.so $(OUT)/gles2test/libglshadow.so \
	    $$(pkg-config --libs glesv2 egl) -Wl,-rpath,$(abspath $(OUT)/gles2test)

# glfwd/'s libraries built for the host, against host builds of the frame
# and the GLES 1 shim, with a process that has an eglCreateContext of its own
# (as apkenv has) and one that has none.
FWD := $(OUT)/fwdtest
$(FWD)/libGLES_CM.so: src/gles_oes_shim.c src/texdecode.c src/texdecode.h \
                      src/present_geom.c src/present_geom.h | $(OUT)
	mkdir -p $(FWD)
	$(HOSTCC) -O1 -g -fPIC -shared -Wall -Wextra -Wl,-soname,libGLES_CM.so -o $@ \
	    src/gles_oes_shim.c src/texdecode.c src/present_geom.c \
	    -Wl,--no-as-needed $$(pkg-config --libs glesv1_cm egl) -ldl

$(FWD)/glfwd/libGLESv2.so: src/gl_forward.c $(OUT)/gles2test/libgles2frame.so | $(OUT)
	mkdir -p $(FWD)/glfwd
	$(HOSTCC) -O1 -g -fPIC -shared -Wall -Wextra -Wl,-soname,libGLESv2.so -Wl,--no-as-needed \
	    -o $@ $< $(OUT)/gles2test/libgles2frame.so $$(pkg-config --libs glesv2)

$(FWD)/glfwd/libGLESv1_CM.so: src/gl_forward.c $(FWD)/libGLES_CM.so | $(OUT)
	mkdir -p $(FWD)/glfwd
	$(HOSTCC) -O1 -g -fPIC -shared -Wall -Wextra -Wl,-soname,libGLESv1_CM.so -Wl,--no-as-needed \
	    -o $@ $< $(FWD)/libGLES_CM.so -Wl,-rpath,$(abspath $(FWD))

$(FWD)/glfwd/libEGL_title.so: src/egl_forward.c | $(OUT)
	mkdir -p $(FWD)/glfwd
	$(HOSTCC) -O1 -g -fPIC -shared -Wall -Wextra -Wl,-soname,libEGL_title.so -Wl,--no-as-needed \
	    -o $@ $< $$(pkg-config --libs egl) -ldl

FWD_LIBS := $(FWD)/glfwd/libEGL_title.so $(FWD)/glfwd/libGLESv2.so $(FWD)/glfwd/libGLESv1_CM.so
FWD_RPATH := -Wl,-rpath,$(abspath $(FWD)):$(abspath $(OUT)/gles2test)

$(FWD)/test_gl_forward_hook: tests/test_gl_forward.c $(FWD_LIBS)
	$(HOSTCC) -O1 -g -Wall -Wextra -DOWN_HOOK -rdynamic -o $@ $< \
	    -Wl,--no-as-needed $(OUT)/gles2test/libgles2frame.so $$(pkg-config --libs egl) -ldl $(FWD_RPATH)

$(FWD)/test_gl_forward_plain: tests/test_gl_forward.c $(FWD_LIBS)
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ $< \
	    -Wl,--no-as-needed $(OUT)/gles2test/libgles2frame.so -ldl $(FWD_RPATH)

test-gl-forward: $(FWD)/test_gl_forward_hook $(FWD)/test_gl_forward_plain
	$(FWD)/test_gl_forward_hook $(FWD_LIBS)
	$(FWD)/test_gl_forward_plain $(FWD_LIBS)

test-gles2-frame: $(OUT)/test_gles2_frame $(OUT)/test_gles2_local $(OUT)/test_gles2_shadowed
	$(OUT)/test_gles2_frame
	$(OUT)/test_gles2_local
	$(OUT)/test_gles2_shadowed

$(OUT)/test_vfpvec: tests/test_vfpvec.c src/vfpvec.c src/vfpvec.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -ffp-contract=off -fno-math-errno -o $@ tests/test_vfpvec.c src/vfpvec.c -lm

# ARM tests of libvfpvec under qemu-arm: against QEMU's own short vectors
# (cortex-a8), and the whole SIGILL path on its Cortex-A15, which traps a
# vector instruction (an ARMv7 kernel would emulate it; qemu-user does not).
# No QEMU model drops short vectors silently as ARMv8 cores do: run
# "vfpvec_qemu matmul" on such a device, with and without the preload.
$(OUT)/vfpvec_qemu: tests/vfpvec_qemu.c src/vfpvec.c src/vfpvec.h | $(OUT)
	$(ARMCC) -O2 -Wall -Wextra -ffp-contract=off -fno-math-errno -o $@ tests/vfpvec_qemu.c src/vfpvec.c -lm

QEMU_RUN = $(QEMU_ARM) -L $(SYSROOT) -E LD_LIBRARY_PATH=/lib/$(TRIPLE):/usr/lib/$(TRIPLE):/lib:/usr/lib

qemu-test: $(OUT)/vfpvec_qemu $(OUT)/libvfpvec.so
	$(QEMU_RUN) -cpu cortex-a8 $(OUT)/vfpvec_qemu diff
	$(QEMU_RUN) -cpu cortex-a8 $(OUT)/vfpvec_qemu matmul
	$(QEMU_RUN) -cpu cortex-a8 -E LD_PRELOAD=$(abspath $(OUT))/libvfpvec.so $(OUT)/vfpvec_qemu matmul
	! $(QEMU_RUN) -cpu cortex-a15 $(OUT)/vfpvec_qemu matmul 2>/dev/null
	$(QEMU_RUN) -cpu cortex-a15 -E LD_PRELOAD=$(abspath $(OUT))/libvfpvec.so -E PDK_VFPVEC=1 \
	    -E PDK_VFPVEC_DEBUG=1 $(OUT)/vfpvec_qemu matmul

$(OUT)/test_swframe: tests/test_swframe.c src/swframe.c src/swframe.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_swframe.c src/swframe.c

$(OUT)/test_card_fullscreen: tests/test_card_fullscreen.c src/card_fullscreen.c src/card_fullscreen.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -rdynamic -o $@ tests/test_card_fullscreen.c src/card_fullscreen.c -ldl

$(OUT)/test_classic_util: tests/test_classic_util.c src/classic/classic_util.c src/classic/classic_util.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_classic_util.c src/classic/classic_util.c

# The Palm OS host on this machine, with a stand-in for the engine and a
# thread that plays the owner; needs the host's SDL2 and libwayland-client.
# CLASSIC_SAN adds flags (-fsanitize=address,undefined; -fsanitize=thread),
# CLASSIC_WRAP goes before the host (valgrind --error-exitcode=9 ...).
CLASSIC_SAN  ?=
CLASSIC_WRAP ?=
CHOST        ?= $(OUT)/classic-host
.PHONY: test-classic-host
test-classic-host: $(CLASSIC_GEN)/text-protocol.c
	rm -rf $(CHOST) && mkdir -p $(CHOST)/engine/lib
	$(HOSTCC) -O1 -g -Wall -Wextra $(CLASSIC_SAN) $$(pkg-config --cflags sdl2 wayland-client) -I$(CLASSIC_GEN) -Isrc/classic \
	    -DCLASSIC_LUNA_SEND='"$(abspath $(CHOST))/luna-send"' -rdynamic -o $(CHOST)/test_classic_host $(CLASSIC_SRC) $(CLASSIC_GEN)/text-protocol.c tests/classic_poke.c \
	    -Wl,--disable-new-dtags -Wl,-rpath,'$$ORIGIN/engine/lib' $$(pkg-config --libs sdl2 wayland-client) -ldl -pthread
	$(HOSTCC) -O1 -g -Wall -Wextra $(CLASSIC_SAN) -shared -fPIC -o $(CHOST)/engine/lib/libMA_PalmosLinuxDal.so tests/classic_fake_engine.c
	for l in PartsLib PmRomTokenLib System Emul68kStub Ui PmSystem; do \
	    echo | $(HOSTCC) -shared -fPIC -x c - -o $(CHOST)/engine/lib/libMA_$$l.so || exit 1; done
	install -m 0755 tests/classic_fake_luna_send.sh $(CHOST)/luna-send
	tests/test_classic_host.sh $(CHOST) $(CLASSIC_WRAP)

$(OUT)/test_present_geom: tests/test_present_geom.c src/present_geom.c src/present_geom.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_present_geom.c src/present_geom.c

$(OUT)/test_palm_glattr: tests/test_palm_glattr.c src/palm_glattr.c src/palm_glattr.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_palm_glattr.c src/palm_glattr.c

$(OUT)/test_selfexe: tests/test_selfexe.c src/selfexe.c src/selfexe.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_selfexe.c

$(OUT)/selfexetest/libselfexe.so: src/selfexe.c src/selfexe.h | $(OUT)
	mkdir -p $(OUT)/selfexetest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -fvisibility=hidden -shared -o $@ src/selfexe.c -ldl

$(OUT)/selfexetest/selfexe_probe: tests/selfexe_probe.c | $(OUT)
	mkdir -p $(OUT)/selfexetest
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/selfexe_probe.c

# The probe naming an interpreter of the loader's name that is not there.
$(OUT)/selfexetest/selfexe_probe_lost: $(OUT)/selfexetest/selfexe_probe
	cp $< $@
	$(PATCHELF) --set-interpreter /nonexistent/$$(basename $$($(PATCHELF) --print-interpreter $<)) $@

$(OUT)/test_titlefix: tests/test_titlefix.c src/titlefix.c src/titlefix.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -DTITLEFIX_NO_MALLOC -o $@ tests/test_titlefix.c src/titlefix.c

$(OUT)/test_glsl_fixup: tests/test_glsl_fixup.c src/glsl_fixup.c src/glsl_fixup.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_glsl_fixup.c src/glsl_fixup.c

$(OUT)/test_texdecode: tests/test_texdecode.c src/texdecode.c src/texdecode.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_texdecode.c src/texdecode.c

$(OUT)/test_cinema_stub: tests/test_cinema_stub.c src/sdl_cinema_stub.c | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -rdynamic -o $@ $^ -ldl -pthread

# The shim as a library in front of a stub that stands in for sdl12-compat and
# SDL2, in its own directory so the stub's name cannot be mistaken for SDL2.
$(OUT)/shimtest/libSDL2-2.0.so.0: tests/sdl2_stub.c | $(OUT)
	mkdir -p $(OUT)/shimtest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -pthread -Wl,-soname,libSDL2-2.0.so.0 -o $@ $<

$(OUT)/shimtest/libsdlshim.so: src/sdl_webos_shim.c src/present_geom.c src/palm_glattr.c src/accel.c src/swframe.c \
                               src/present_geom.h src/palm_glattr.h src/accel.h src/swframe.h \
                               src/card_fullscreen.c src/card_fullscreen.h | $(OUT)
	mkdir -p $(OUT)/shimtest
	$(HOSTCC) -O1 -g -Wall -Wextra -Wno-unused-parameter -fPIC -shared -Wl,-soname,libsdlshim.so -o $@ \
	    -DACCEL_DBUS_LIB='"$(abspath $(OUT))/acceltest/libdbus-1.so.3"' \
	    src/sdl_webos_shim.c src/present_geom.c src/palm_glattr.c src/accel.c src/swframe.c \
	    src/card_fullscreen.c -ldl -pthread

# src/accel.c in front of a stub libdbus, by its path so no real one is taken.
$(OUT)/acceltest/libdbus-1.so.3: tests/dbus_stub.c | $(OUT)
	mkdir -p $(OUT)/acceltest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libdbus-1.so.3 -o $@ $<

$(OUT)/test_accel: tests/test_accel.c src/accel.c src/accel.h $(OUT)/acceltest/libdbus-1.so.3
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ -DACCEL_DBUS_LIB='"$(abspath $(OUT))/acceltest/libdbus-1.so.3"' \
	    tests/test_accel.c src/accel.c $(abspath $(OUT))/acceltest/libdbus-1.so.3 -ldl -pthread -lm \
	    -Wl,-rpath,'$$ORIGIN/acceltest'

$(OUT)/shimtest/libsdl12stub.so: tests/sdl12_stub.c $(OUT)/shimtest/libSDL2-2.0.so.0
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libsdl12stub.so -o $@ $< \
	    $(OUT)/shimtest/libSDL2-2.0.so.0

$(OUT)/shimtest/libgl1stub.so: tests/gl1_stub.c | $(OUT)
	mkdir -p $(OUT)/shimtest
	$(HOSTCC) -O1 -g -fPIC -shared -Wall -Wextra -o $@ $<

$(OUT)/shimtest/gl1local/libGLES_CM.so: tests/gl1_local_stub.c | $(OUT)
	mkdir -p $(OUT)/shimtest/gl1local
	$(HOSTCC) -O1 -g -fPIC -shared -Wall -Wextra -Wl,-soname,libGLES_CM.so -o $@ $<

# The shim as KOReader's luajit loads it: dlopen()ed RTLD_LOCAL, with the
# sdl12-compat stub its own dependency, by a program that links SDL2.
$(OUT)/shimtest/local/libsdlshim.so: src/sdl_webos_shim.c src/present_geom.c src/palm_glattr.c src/accel.c \
                                     src/swframe.c src/present_geom.h src/palm_glattr.h src/accel.h src/swframe.h \
                                     src/card_fullscreen.c src/card_fullscreen.h $(OUT)/shimtest/libsdl12stub.so
	mkdir -p $(OUT)/shimtest/local
	$(HOSTCC) -O1 -g -Wall -Wextra -Wno-unused-parameter -fPIC -shared -Wl,-soname,libsdlshim.so -o $@ \
	    -DACCEL_DBUS_LIB='"$(abspath $(OUT))/acceltest/libdbus-1.so.3"' \
	    src/sdl_webos_shim.c src/present_geom.c src/palm_glattr.c src/accel.c src/swframe.c src/card_fullscreen.c \
	    -Wl,--no-as-needed $(OUT)/shimtest/libsdl12stub.so -Wl,--as-needed -ldl -pthread -Wl,-rpath,'$$ORIGIN/..'

$(OUT)/test_sdl_shim_local: tests/test_sdl_shim_local.c $(OUT)/shimtest/local/libsdlshim.so \
                            $(OUT)/shimtest/libSDL2-2.0.so.0
	$(HOSTCC) -O1 -g -Wall -Wextra -rdynamic -o $@ tests/test_sdl_shim_local.c \
	    $(OUT)/shimtest/libSDL2-2.0.so.0 -ldl -Wl,-rpath,'$$ORIGIN/shimtest'

$(OUT)/test_sdl_shim: tests/test_sdl_shim.c $(OUT)/shimtest/libsdlshim.so $(OUT)/shimtest/libsdl12stub.so \
                      $(OUT)/shimtest/libSDL2-2.0.so.0 $(OUT)/shimtest/libgl1stub.so \
                      $(OUT)/shimtest/gl1local/libGLES_CM.so $(OUT)/acceltest/libdbus-1.so.3
	$(HOSTCC) -O1 -g -Wall -Wextra -rdynamic -pthread -o $@ tests/test_sdl_shim.c \
	    $(OUT)/shimtest/libsdlshim.so $(OUT)/shimtest/libsdl12stub.so $(OUT)/shimtest/libSDL2-2.0.so.0 \
	    -ldl -Wl,-rpath,'$$ORIGIN/shimtest'

# pmlog_lock.c as a library in front of a stub libPmLogLib.so, which it needs,
# as libpdl needs the real one (through Palm's libcurl and libWebOsProxy).
$(OUT)/pmlogtest/libPmLogLib.so: tests/pmlog_stub.c | $(OUT)
	mkdir -p $(OUT)/pmlogtest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -fsemantic-interposition -shared -Wl,-soname,libPmLogLib.so -o $@ $<

$(OUT)/pmlogtest/libpmloglock.so: src/pmlog_lock.c $(OUT)/pmlogtest/libPmLogLib.so
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libpmloglock.so -o $@ src/pmlog_lock.c \
	    -Wl,--no-as-needed $(OUT)/pmlogtest/libPmLogLib.so -ldl

$(OUT)/test_pmlog_lock: tests/test_pmlog_lock.c $(OUT)/pmlogtest/libpmloglock.so $(OUT)/pmlogtest/libPmLogLib.so
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_pmlog_lock.c \
	    $(OUT)/pmlogtest/libpmloglock.so $(OUT)/pmlogtest/libPmLogLib.so -Wl,-rpath,'$$ORIGIN/pmlogtest'

# libpdl for the host, in front of the same libPmLogLib stub
$(OUT)/pdltest/libpdl.so: src/libpdl.c src/present_geom.c src/present_geom.h src/pmlog_lock.c \
                          src/pdl_js.c src/hybrid_wire.c src/hybrid_wire.h src/sysv_shm.c src/meminfo.c \
                          $(OUT)/pmlogtest/libPmLogLib.so
	mkdir -p $(OUT)/pdltest/app
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libpdl.so -o $@ \
	    src/libpdl.c src/present_geom.c src/pmlog_lock.c src/pdl_js.c src/hybrid_wire.c src/sysv_shm.c \
	    src/meminfo.c $(OUT)/pmlogtest/libPmLogLib.so -ldl -lpthread \
	    -Wl,-rpath,'$$ORIGIN/../pmlogtest'

$(OUT)/pdltest/libifaddrsstub.so: tests/ifaddrs_stub.c
	mkdir -p $(OUT)/pdltest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -o $@ tests/ifaddrs_stub.c

# The huge page fallback of the SDL shim, alone, with a kernel that has none.
$(OUT)/hugetest/libhugepages.so: src/hugepages.c
	mkdir -p $(OUT)/hugetest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libhugepages.so -o $@ src/hugepages.c -ldl

$(OUT)/hugetest/libmmapstub.so: tests/mmap_stub.c
	mkdir -p $(OUT)/hugetest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libmmapstub.so -o $@ tests/mmap_stub.c -ldl

$(OUT)/test_hugepages: tests/test_hugepages.c $(OUT)/hugetest/libhugepages.so $(OUT)/hugetest/libmmapstub.so
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_hugepages.c $(OUT)/hugetest/libhugepages.so \
	    $(OUT)/hugetest/libmmapstub.so -ldl -Wl,-rpath,'$$ORIGIN/hugetest'

# The dead hosts of the SDL shim, alone, in front of stub resolvers.
$(OUT)/deadtest/libdeadhosts.so: src/deadhosts.c
	mkdir -p $(OUT)/deadtest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libdeadhosts.so -o $@ src/deadhosts.c -ldl

$(OUT)/deadtest/libresolverstub.so: tests/resolver_stub.c
	mkdir -p $(OUT)/deadtest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libresolverstub.so -o $@ tests/resolver_stub.c

# src/cxxarmel.c on the host, ahead of its libstdc++ (an armv7 one's versions)
# and, for _deb, ahead of a stub with Debian armel's
HOSTCXX ?= c++
$(OUT)/cxxtest/libcxxarmel.so: src/cxxarmel.c src/cxxarmel.map | $(OUT)
	mkdir -p $(OUT)/cxxtest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libcxxarmel.so -Wl,--version-script=src/cxxarmel.map \
	    -o $@ src/cxxarmel.c -lstdc++ -ldl

$(OUT)/cxxtest/libdebcxx.so: tests/cxxarmel_stub.c tests/cxxarmel_stub.map | $(OUT)
	mkdir -p $(OUT)/cxxtest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libdebcxx.so -Wl,--version-script=tests/cxxarmel_stub.map \
	    -o $@ tests/cxxarmel_stub.c -ldl

$(OUT)/test_cxxarmel: tests/test_cxxarmel.cc $(OUT)/cxxtest/libcxxarmel.so
	$(HOSTCXX) -O1 -g -Wall -Wextra -o $@ tests/test_cxxarmel.cc -Wl,--no-as-needed \
	    $(OUT)/cxxtest/libcxxarmel.so -lstdc++ -ldl -Wl,-rpath,'$$ORIGIN/cxxtest'

$(OUT)/test_cxxarmel_deb: tests/test_cxxarmel.cc $(OUT)/cxxtest/libcxxarmel.so $(OUT)/cxxtest/libdebcxx.so
	$(HOSTCXX) -O1 -g -Wall -Wextra -DDEBIAN -o $@ tests/test_cxxarmel.cc -Wl,--no-as-needed \
	    $(OUT)/cxxtest/libcxxarmel.so $(OUT)/cxxtest/libdebcxx.so -lstdc++ -ldl -Wl,-rpath,'$$ORIGIN/cxxtest'

$(OUT)/test_deadhosts: tests/test_deadhosts.c $(OUT)/deadtest/libdeadhosts.so $(OUT)/deadtest/libresolverstub.so
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_deadhosts.c $(OUT)/deadtest/libdeadhosts.so \
	    $(OUT)/deadtest/libresolverstub.so -ldl -Wl,-rpath,'$$ORIGIN/deadtest'

# The SDL 1.2 stdio fields of the SDL shim, in front of a stub sdl12-compat
# built on SDL2's header; the test reads them through SDL 1.2's (the host's
# SDL2 and SDL 1.2 headers: libsdl2-dev and libsdl1.2-dev).
$(OUT)/rwopstest/libsdlrwops.so: src/sdl_rwops.c
	mkdir -p $(OUT)/rwopstest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libsdlrwops.so -o $@ src/sdl_rwops.c -ldl

$(OUT)/rwopstest/librwops12stub.so: tests/rwops12_stub.c
	mkdir -p $(OUT)/rwopstest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,librwops12stub.so -o $@ tests/rwops12_stub.c

$(OUT)/test_sdl_rwops: tests/test_sdl_rwops.c $(OUT)/rwopstest/libsdlrwops.so $(OUT)/rwopstest/librwops12stub.so
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_sdl_rwops.c $(OUT)/rwopstest/libsdlrwops.so \
	    $(OUT)/rwopstest/librwops12stub.so -ldl -Wl,-rpath,'$$ORIGIN/rwopstest'

# libpdl's JavaScript bridge and its wire format; the test is pdk-hybridd and
# SDL (SDL_PushEvent, found by dlsym in the executable: -rdynamic).
$(OUT)/test_pdl_js: tests/test_pdl_js.c src/pdl_js.c src/hybrid_wire.c src/hybrid_wire.h | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -rdynamic -pthread -o $@ tests/test_pdl_js.c src/pdl_js.c \
	    src/hybrid_wire.c -ldl

# pdk-hybridd, run on the host with a plugin built on the real bridge
$(OUT)/hybridtest/pdk-hybridd: src/hybridd.c src/hybrid_wire.c src/hybrid_wire.h | $(OUT)
	mkdir -p $(dir $@)
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ src/hybridd.c src/hybrid_wire.c

$(OUT)/hybridtest/fake_plugin: tests/hybrid_fake_plugin.c src/pdl_js.c src/hybrid_wire.c src/hybrid_wire.h | $(OUT)
	mkdir -p $(dir $@)
	$(HOSTCC) -O1 -g -Wall -Wextra -rdynamic -pthread -o $@ tests/hybrid_fake_plugin.c src/pdl_js.c \
	    src/hybrid_wire.c -ldl

# System V shared memory where the kernel has none (seccomp gives the test one
# without), and a libPmLogLib.so of its own whose calls are left alone
$(OUT)/test_sysv_shm: tests/test_sysv_shm.c src/sysv_shm.c | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -rdynamic -pthread -o $@ tests/test_sysv_shm.c src/sysv_shm.c -ldl

$(OUT)/test_meminfo: tests/test_meminfo.c src/meminfo.c | $(OUT)
	$(HOSTCC) -O1 -g -Wall -Wextra -o $@ tests/test_meminfo.c -ldl

$(OUT)/sysvtest/libPmLogLib.so: tests/sysv_pmlog_standin.c | $(OUT)
	mkdir -p $(dir $@)
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -o $@ tests/sysv_pmlog_standin.c

# web/hybrid.js in a real browser (needs Chromium; not part of "test")
test-hybrid-page: $(OUT)/hybridtest/pdk-hybridd $(OUT)/hybridtest/fake_plugin
	node tests/test_hybrid_page.js $(OUT)/hybridtest/pdk-hybridd $(OUT)/hybridtest/fake_plugin $(CHROMIUM)

$(OUT)/test_libpdl: tests/test_libpdl.c $(OUT)/pdltest/libpdl.so $(OUT)/pdltest/libifaddrsstub.so
	$(HOSTCC) -O1 -g -Wall -Wextra -rdynamic -o $@ tests/test_libpdl.c $(OUT)/pdltest/libpdl.so \
	    $(OUT)/pdltest/libifaddrsstub.so -ldl \
	    -Wl,-rpath,'$$ORIGIN/pdltest' -Wl,-rpath-link,$(OUT)/pmlogtest

# The present step on a real GLES 1.1. Debian and Ubuntu build Mesa without
# GLES 1, so this uses the Yocto x86-64 build's Mesa (llvmpipe) and runs through
# that sysroot's loader.
YOCTO_X86 ?=
YOCTO_X86_LIBS = $(shell ls -d $(YOCTO_X86)/*/usr/lib $(YOCTO_X86)/*/lib 2>/dev/null | tr '\n' ':')

$(OUT)/glestest/libglesshim.so: src/gles_oes_shim.c src/texdecode.c src/texdecode.h \
                                src/present_geom.c src/present_geom.h | $(OUT)
	mkdir -p $(OUT)/glestest
	$(HOSTCC) -O1 -g -Wall -Wextra -fPIC -shared -Wl,-soname,libglesshim.so -o $@ \
	    src/gles_oes_shim.c src/texdecode.c src/present_geom.c \
	    -L$(YOCTO_X86)/mesa/usr/lib -lEGL -ldl -Wl,--allow-shlib-undefined

$(OUT)/test_gles_present: tests/test_gles_present.c $(OUT)/glestest/libglesshim.so
	$(HOSTCC) -O1 -g -Wall -Wextra -rdynamic -I$(YOCTO_X86)/mesa/usr/include -o $@ tests/test_gles_present.c \
	    $(OUT)/glestest/libglesshim.so -L$(YOCTO_X86)/mesa/usr/lib -lGLESv1_CM -lEGL \
	    -Wl,--allow-shlib-undefined

test-gles-present: $(OUT)/test_gles_present
	$(YOCTO_X86)/glibc/usr/lib/ld-linux-x86-64.so.2 \
	    --library-path "$(OUT)/glestest:$(YOCTO_X86_LIBS)" $(OUT)/test_gles_present

# hwgl end to end on the host: libhwgl (built for the host here) in the test,
# pdk-hwgl on the host's EGL with no display. The host's Mesa often has no
# GLES 1; YOCTO_X86's has, and is used for the helper when given.
HWGL_TEST_FLAGS ?= -O1 -g
HWGL_ZDEFS      ?= -Wl,-z,defs     # empty for sanitizers: their runtime is the test's
$(OUT)/hwgltest/libhwgl.so: $(HWGL_GUEST_SRC) $(HWGL_HDRS)
	mkdir -p $(OUT)/hwgltest
	$(HOSTCC) $(HWGL_TEST_FLAGS) $(HWGL_WARN) -fPIC -fvisibility=hidden $(HWGL_INC) -shared \
	    -Wl,-soname,libhwgl.so $(HWGL_ZDEFS) -Wl,-Bsymbolic-functions -o $@ $(HWGL_GUEST_SRC) \
	    -lwayland-client -ldl -lpthread

$(OUT)/hwgltest/test_hwgl: tests/test_hwgl.c $(OUT)/hwgltest/libhwgl.so
	$(HOSTCC) $(HWGL_TEST_FLAGS) -Wall -Wextra -I$(HWGL_DIR)/include -o $@ $< \
	    -L$(OUT)/hwgltest -l:libhwgl.so -Wl,-rpath,'$$ORIGIN' -lpthread

$(OUT)/hwgltest/pdk-hwgl: $(HWGL_HOST_SRC) $(HWGL_HDRS) $(HWGL_STUBS)
	mkdir -p $(OUT)/hwgltest
	$(HOSTCC) $(HWGL_TEST_FLAGS) $(HWGL_WARN) $(HWGL_INC) -o $@ $(HWGL_HOST_SRC) -ldl \
	    -Wl,--no-as-needed $(HWGL_STUBS) -Wl,--as-needed

$(OUT)/hwgltest/test_hwgl_wire: tests/test_hwgl_wire.c $(HWGL_HDRS)
	mkdir -p $(OUT)/hwgltest
	$(HOSTCC) $(HWGL_TEST_FLAGS) -Wall -Wextra -I$(HWGL_DIR) -I$(HWGL_GEN) -o $@ $<

# The helper through YOCTO_X86's loader and Mesa: libhwgl starts it by path.
$(OUT)/hwgltest/pdk-hwgl-yocto: $(OUT)/hwgltest/pdk-hwgl
	printf '#!/bin/sh\nexec %s --library-path "%s" %s "$$@"\n' \
	    "$(YOCTO_X86)/glibc/usr/lib/ld-linux-x86-64.so.2" "$(YOCTO_X86_LIBS)" \
	    "$(abspath $<)" > $@
	chmod +x $@

# (Sanitized: HOSTCC=... HWGL_CC=... HWGL_ZDEFS= HWGL_TEST_FLAGS="-O1 -g -fsanitize=...")
test-hwgl: export LSAN_OPTIONS = suppressions=$(abspath tests/hwgl-lsan.supp)
test-hwgl: $(OUT)/hwgltest/test_hwgl $(OUT)/hwgltest/pdk-hwgl $(OUT)/hwgltest/test_hwgl_wire
	EGL_PLATFORM=surfaceless $(OUT)/hwgltest/test_hwgl_wire $(OUT)/hwgltest/pdk-hwgl
	@if [ -n "$(YOCTO_X86)" ]; then \
	    $(MAKE) --no-print-directory $(OUT)/hwgltest/pdk-hwgl-yocto && \
	    PDK_HWGL_HELPER=$(abspath $(OUT))/hwgltest/pdk-hwgl-yocto PDK_HWGL_EGL_PLATFORM=surfaceless \
	        $(OUT)/hwgltest/test_hwgl; \
	 else \
	    PDK_HWGL_HELPER=$(abspath $(OUT))/hwgltest/pdk-hwgl PDK_HWGL_EGL_PLATFORM=surfaceless \
	        $(OUT)/hwgltest/test_hwgl --no-gles1; \
	 fi

clean:
	rm -rf $(OUT)

.PHONY: all sysroot install clean run egl test dist pdk-hwgl hwgl-regen test-hwgl test-gles-present test-gl-forward test-hybrid-page
