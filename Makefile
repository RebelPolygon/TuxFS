# TuxFS - build with "make", test with "make check", install with "make install".
VERSION   := 1.3.3
APP_ID    := org.tuxfs.TuxFS
PREFIX    ?= /usr/local
DESTDIR   ?=
BUILD     ?= build
CC        ?= cc
PKG_CONFIG ?= pkg-config

OPT       ?= -O2 -g
WARN      := -Wall -Wextra -Wshadow -Wformat=2 -Wno-unused-parameter \
             -Wno-missing-field-initializers -Wno-format-nonliteral
HARDEN    ?= -D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE
HARDEN_LD ?= -pie -Wl,-z,relro,-z,now
CORE_PKGS := gio-unix-2.0 libcrypto
GTK_PKGS  := gtk4 $(CORE_PKGS)
# GTK 4.10 has no other way for some of what newer versions call deprecated.
GTK_OLD   := -DGDK_VERSION_MIN_REQUIRED=GDK_VERSION_4_10

# core: the formats, mounting, file operations; app: what all front ends share
CORE_OBJ  := $(patsubst %.c,$(BUILD)/%.o,$(wildcard src/core/*.c))
APP_OBJ   := $(patsubst %.c,$(BUILD)/%.o,$(wildcard src/app/*.c))

ALL_CFLAGS = -std=gnu11 $(OPT) $(WARN) $(HARDEN) -Isrc -I$(BUILD) -MMD -MP \
             -DTUXFS_VERSION='"$(VERSION)"' -DTUXFS_APP_ID='"$(APP_ID)"' $(CFLAGS)

GTK_OBJ   := $(patsubst %.c,$(BUILD)/%.o,$(wildcard src/gtk/*.c)) $(BUILD)/resources.o

# "make all" builds the GTK version, "make qt" the one for Qt.
.PHONY: all qt clean tools
all: $(BUILD)/tuxfs
qt: $(BUILD)/tuxfs-qt

$(BUILD)/tuxfs: $(CORE_OBJ) $(APP_OBJ) $(GTK_OBJ)
	$(CC) $(OPT) $(CFLAGS) $(HARDEN_LD) $(LDFLAGS) $^ -o $@ \
	    $(shell $(PKG_CONFIG) --libs $(GTK_PKGS)) -lm -ldl -lpthread

$(BUILD)/src/gtk/%.o: src/gtk/%.c
	@mkdir -p $(@D)
	$(CC) $(ALL_CFLAGS) $(GTK_OLD) $(shell $(PKG_CONFIG) --cflags $(GTK_PKGS)) -c $< -o $@

# ---- the Qt front end; none of its classes has to go through Qt's "moc" ----

CXX       ?= c++
RCC       ?= $(shell $(PKG_CONFIG) --variable=libexecdir Qt6Core)/rcc
QT_PKGS   := Qt6Widgets $(CORE_PKGS)
QT_OBJ    := $(patsubst %.cpp,$(BUILD)/%.o,$(wildcard src/qt/*.cpp)) $(BUILD)/src/qt/icons.o
# Qt's libraries do not work with programs made with -fPIE instead of -fPIC. Those of Arch need
# the second flag as well, but it does not exist for every processor.
QT_PIC    = -fPIC $(shell $(CXX) -mno-direct-extern-access -fsyntax-only -x c++ /dev/null \
                    2> /dev/null && echo -mno-direct-extern-access)
QT_CXXFLAGS = -std=c++17 $(OPT) -Wall -Wextra -Wshadow -Wno-unused-parameter $(HARDEN) $(QT_PIC) \
              -Isrc -MMD -MP -DTUXFS_VERSION='"$(VERSION)"' -DTUXFS_APP_ID='"$(APP_ID)"' \
              -DQT_NO_CAST_TO_ASCII -DQT_NO_URL_CAST_FROM_STRING -DQT_NO_KEYWORDS \
              $(CFLAGS) $(shell $(PKG_CONFIG) --cflags $(QT_PKGS))

$(BUILD)/tuxfs-qt: $(CORE_OBJ) $(APP_OBJ) $(QT_OBJ)
	$(CXX) $(OPT) $(CFLAGS) $(QT_PIC) $(HARDEN_LD) $(LDFLAGS) $^ -o $@ \
	    $(shell $(PKG_CONFIG) --libs $(QT_PKGS)) -lm -ldl -lpthread

$(BUILD)/src/qt/%.o: src/qt/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(QT_CXXFLAGS) -c $< -o $@

# For desktops whose icon theme lacks some.
$(BUILD)/src/qt/icons.cpp: data/qt/make-qrc.sh $(wildcard data/icons/*/*.png) data/$(APP_ID).png
	@mkdir -p $(@D)
	data/qt/make-qrc.sh > $(BUILD)/src/qt/icons.qrc
	$(RCC) --format-version 1 --name tuxfs $(BUILD)/src/qt/icons.qrc -o $@

$(BUILD)/src/qt/icons.o: $(BUILD)/src/qt/icons.cpp
	$(CXX) $(QT_CXXFLAGS) -c $< -o $@

# ---- resources of the GTK front end ----

$(BUILD)/resources.xml: data/make-gresource.sh $(wildcard data/icons/*/*.png)
	@mkdir -p $(@D)
	data/make-gresource.sh > $@

$(BUILD)/resources.c: $(BUILD)/resources.xml data/style.css data/org.tuxfs.TuxFS.png
	glib-compile-resources --generate-source --sourcedir=data --target=$@ $<

$(BUILD)/resources.o: $(BUILD)/resources.c
	$(CC) $(ALL_CFLAGS) $(shell $(PKG_CONFIG) --cflags gio-2.0) -c $< -o $@

# The program's icon as a string in C, for the system tray.
$(BUILD)/icon-svg.h: data/org.tuxfs.TuxFS.svg
	@mkdir -p $(@D)
	(printf '%s\n' '#define ICON_SVG \'; sed -e 's/"/\\"/g' -e 's/.*/"&\\n" \\/' $<; echo '""') > $@
$(BUILD)/src/app/tray.o: $(BUILD)/icon-svg.h

$(BUILD)/src/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) $(ALL_CFLAGS) $(shell $(PKG_CONFIG) --cflags $(CORE_PKGS)) -c $< -o $@

$(BUILD)/tests/%.o: tests/%.c
	@mkdir -p $(@D)
	$(CC) $(ALL_CFLAGS) $(shell $(PKG_CONFIG) --cflags $(CORE_PKGS)) -c $< -o $@

# They contain the version.
$(BUILD)/src/app/start.o $(BUILD)/src/gtk/prefs.o $(BUILD)/src/qt/prefs.o: Makefile

$(BUILD)/vaulttool $(BUILD)/test-crypto $(BUILD)/test-rs: $(BUILD)/%: $(BUILD)/tests/%.o $(CORE_OBJ)
	$(CC) $(OPT) $(CFLAGS) $(HARDEN_LD) $(LDFLAGS) $^ -o $@ \
	    $(shell $(PKG_CONFIG) --libs $(CORE_PKGS)) -lpthread

# What front ends share, without a display.
$(BUILD)/packedtool $(BUILD)/converttool $(BUILD)/twintool: $(BUILD)/%: $(BUILD)/tests/%.o $(BUILD)/tests/nofront.o \
                                                              $(CORE_OBJ) $(APP_OBJ)
	$(CC) $(OPT) $(CFLAGS) $(HARDEN_LD) $(LDFLAGS) $^ -o $@ \
	    $(shell $(PKG_CONFIG) --libs $(CORE_PKGS)) -lm -ldl -lpthread

$(BUILD)/slowdrive.so: tests/slowdrive.c
	@mkdir -p $(@D)
	$(CC) -O2 -Wall -Wextra -shared -fPIC $< -o $@ -ldl -lpthread

tools: $(BUILD)/packedtool $(BUILD)/converttool $(BUILD)/twintool $(BUILD)/vaulttool $(BUILD)/test-crypto $(BUILD)/test-rs

clean:
	rm -rf $(BUILD)

# And with ThreadSanitizer, in build-tsan/: only what works without a display.
.PHONY: tsan
tsan:
	$(MAKE) BUILD=build-tsan OPT="-O1 -g" HARDEN= HARDEN_LD= \
	    CFLAGS="-fsanitize=thread -D_GNU_SOURCE -Wno-builtin-macro-redefined -include tests/tsan.h" build-tsan/vaulttool

# ---- installing -------------------------------------------------------------
# "make install" installs the GTK version, "make install-qt" the one for Qt. Both can be there
# at the same time, so the Qt version has names of its own for everything.

SHARE := $(DESTDIR)$(PREFIX)/share
ICONS := $(SHARE)/icons/hicolor

.PHONY: install install-data install-qt install-qt-data uninstall
install: $(BUILD)/tuxfs install-data
	install -Dm755 $(BUILD)/tuxfs $(DESTDIR)$(PREFIX)/bin/tuxfs
	$(tell_desktop)

install-qt: $(BUILD)/tuxfs-qt install-qt-data
	install -Dm755 $(BUILD)/tuxfs-qt $(DESTDIR)$(PREFIX)/bin/tuxfs-qt
	$(tell_desktop)

# Both of them, as far as they are there.
uninstall:
	rm -f $(foreach p,tuxfs tuxfs-qt,$(DESTDIR)$(PREFIX)/bin/$(p) $(SHARE)/man/man1/$(p).1) \
	    $(foreach i,$(APP_ID) $(APP_ID).Qt,$(SHARE)/mime/packages/$(i).xml \
	    $(ICONS)/scalable/apps/$(i).svg $(ICONS)/*x*/apps/$(i).png \
	    $(SHARE)/applications/$(i).desktop $(SHARE)/metainfo/$(i).metainfo.xml)
	$(tell_desktop)

# So that it opens vault files. Package managers do this by themselves.
define tell_desktop
	@[ -n "$(DESTDIR)" ] || update-mime-database $(SHARE)/mime 2> /dev/null || :
	@[ -n "$(DESTDIR)" ] || update-desktop-database -q $(SHARE)/applications 2> /dev/null || :
endef

define install_data
	install -Dm644 data/$(APP_ID).mime.xml $(SHARE)/mime/packages/$(1).xml
	install -Dm644 data/$(APP_ID).svg $(ICONS)/scalable/apps/$(1).svg
	install -Dm644 data/$(APP_ID).png $(ICONS)/256x256/apps/$(1).png
	install -Dm644 data/icons/app-48.png $(ICONS)/48x48/apps/$(1).png
	install -Dm644 data/icons/app-128.png $(ICONS)/128x128/apps/$(1).png
endef

install-data:
	$(call install_data,$(APP_ID))
	install -Dm644 data/$(APP_ID).desktop -t $(SHARE)/applications
	install -Dm644 data/$(APP_ID).metainfo.xml -t $(SHARE)/metainfo
	install -Dm644 docs/tuxfs.1 -t $(SHARE)/man/man1

install-qt-data: $(BUILD)/$(APP_ID).Qt.desktop $(BUILD)/$(APP_ID).Qt.metainfo.xml
	$(call install_data,$(APP_ID).Qt)
	install -Dm644 $(BUILD)/$(APP_ID).Qt.desktop -t $(SHARE)/applications
	install -Dm644 $(BUILD)/$(APP_ID).Qt.metainfo.xml -t $(SHARE)/metainfo
	install -Dm644 docs/tuxfs.1 $(SHARE)/man/man1/tuxfs-qt.1

$(BUILD)/$(APP_ID).Qt.desktop: data/$(APP_ID).desktop
	@mkdir -p $(@D)
	sed -e 's/^Name=TuxFS$$/Name=TuxFS Qt/' -e 's/^Exec=tuxfs /Exec=tuxfs-qt /' \
	    -e 's/^Icon=.*/&.Qt/' -e 's/;GTK;/;Qt;/' $< > $@

$(BUILD)/$(APP_ID).Qt.metainfo.xml: data/$(APP_ID).metainfo.xml
	@mkdir -p $(@D)
	sed -e 's/org\.tuxfs\.TuxFS/&.Qt/g' -e 's/<name>TuxFS</<name>TuxFS Qt</' \
	    -e 's/<binary>tuxfs</<binary>tuxfs-qt</' $< > $@

# ---- testing ----------------------------------------------------------------
# "make -j4 check" needs nothing but bash, python3 and tar. "check-interop"
# compares with the official gocryptfs and cryfs, "check-mount" needs FUSE.
# Run them as a normal user: root may do things that others may not, and would
# not notice when something goes wrong with permissions. Only "check-power",
# which cuts the power on disk images, needs root.

TYPES := gocryptfs cryfs

.PHONY: check check-interop check-mount check-power check-crypto check-crypto-O0 check-tamper
check: check-crypto check-crypto-O0 check-tamper check-twins check-tray $(foreach t,$(TYPES),check-repair-$t \
       check-pack-$t check-packed-$t check-ops-$t check-fuzz-$t check-crash-$t \
       check-stress-$t check-faults-$t check-convert-$t check-drive-$t) check-fuzz-pack

check-crypto: tools
	$(BUILD)/test-crypto && $(BUILD)/test-rs && TUXFS_PLAIN_RS=1 $(BUILD)/test-rs

# Mistakes in the code can show at one level of optimisation and not at another.
check-crypto-O0:
	$(MAKE) BUILD=$(BUILD)/O0 OPT="-O0 -g" HARDEN= HARDEN_LD= $(BUILD)/O0/test-crypto
	$(BUILD)/O0/test-crypto

check-tamper: tools
	tests/tamper.sh
check-twins: tools
	python3 tests/twins.py $(BUILD)
check-tray: tools
	python3 tests/tray.py $(BUILD)
check-fuzz-%: tools
	tests/fuzz.sh $* 4 1500
check-fuzz-pack: tools
	python3 tests/fuzz-pack.py $(BUILD)/vaulttool 1 60 && python3 tests/fuzz-pack.py $(BUILD)/vaulttool 2 60
check-crash-%: tools
	tests/crash.sh $* 15
check-stress-%: tools
	tests/stress.sh $* 1000
check-repair-%: tools
	tests/repair.sh $*
check-pack-%: tools
	tests/pack.sh $*
check-packed-%: tools
	tests/packed.sh $*
check-ops-%: tools
	tests/ops.sh $*
check-faults-%: tools
	tests/faults.sh $*
check-convert-%: tools
	tests/convert.sh $*
check-drive-%: tools $(BUILD)/slowdrive.so
	tests/drive.sh $*
check-power: tools
	tests/power.sh gocryptfs && tests/power.sh cryfs
check-interop: tools
	tests/interop-gocryptfs.sh && tests/interop-cryfs.sh
check-mount: tools
	tests/mount.sh gocryptfs && tests/mount.sh cryfs
	python3 tests/mounted.py $(BUILD)/vaulttool gocryptfs $(BUILD)
	python3 tests/mounted.py $(BUILD)/vaulttool cryfs $(BUILD)
	python3 tests/files.py $(BUILD)/vaulttool gocryptfs $(BUILD)
	python3 tests/files.py $(BUILD)/vaulttool cryfs $(BUILD)
	[ "$$(id -u)" = 0 ] || tests/perms.sh

# With AddressSanitizer and UBSan: what works without a display, and does not take too long.
ASAN_TOOL := TOOL=$(CURDIR)/build-asan/vaulttool BUILD=build-asan \
             ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1
.PHONY: check-asan
check-asan:
	$(MAKE) BUILD=build-asan OPT="-O1 -g" HARDEN= HARDEN_LD= \
	    CFLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" tools
	build-asan/test-crypto && build-asan/test-rs && $(ASAN_TOOL) tests/tamper.sh
	for t in $(TYPES); do for s in ops pack packed repair faults convert; do \
	    $(ASAN_TOOL) tests/$$s.sh $$t || exit 1; done; \
	    $(ASAN_TOOL) tests/fuzz.sh $$t 2 500 || exit 1; done

# Scripts and descriptions.
.PHONY: lint
lint: $(BUILD)/$(APP_ID).Qt.desktop $(BUILD)/$(APP_ID).Qt.metainfo.xml
	shellcheck -S warning -e SC2010,SC2011,SC2048,SC2053,SC2154 tests/*.sh packaging/*.sh \
	    packaging/portable/*.sh data/*.sh
	desktop-file-validate data/*.desktop $(BUILD)/*.desktop
	for f in data/*.metainfo.xml $(BUILD)/*.metainfo.xml; do appstreamcli validate --no-net --override=url-homepage-missing=info $$f || exit 1; done
	mandoc -T lint -W warning docs/*.1
	python3 -c 'import ast, glob; [ast.parse(open(f).read(), f) for f in glob.glob("**/*.py", recursive=True)]'

# ---- packages ---------------------------------------------------------------

.PHONY: dist
dist:
	@mkdir -p dist
	tar --exclude-vcs --exclude='./build*' --exclude=./dist --exclude=./.claude --sort=name --owner=0 --group=0 \
	    --numeric-owner --transform 's,^\.,tuxfs-$(VERSION),' \
	    -cJf dist/tuxfs-$(VERSION).tar.xz .

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)

# The same programs with AddressSanitizer and UBSan, in build-asan/.
.PHONY: asan
asan:
	$(MAKE) BUILD=build-asan OPT="-O1 -g" HARDEN= HARDEN_LD= \
	    CFLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" all tools
