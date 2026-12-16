# Stillwater WM Application & Plugin SDK Makefile
#
# Starter targets:
#   make skia                 - Install Skia (chrome/m157) if not already installed
#   make libs                 - Build all SDK libraries (sw_util, sw_theme, sw_ui_kit, sw_services, sw_video)
#   make ui-kit               - Build the Stillwater UI Kit (sw::ui_kit, sw::theme, sw::util)
#   make settings             - Build the Settings reference app (stillwater-settings)
#   make files-neo            - Build stillwater-files-neo (with external .so plugin support)
#   make files-plugin         - Build the sample files-neo plugin (.so)
#   make install-files-plugin - Install the sample files-neo plugin to ~/.local/share/stillwater/files-plugins
#   make package              - Package a standalone, distributable SDK tarball (dist/stillwater-sdk.tar.gz)
#   make app-sdk              - Package the app SDK alone (dist/stillwater-app-sdk.tar.gz): WIT, docs/apps.md, examples; builds nothing
#   make install              - Install SDK headers, libraries, protocols, and starter app into PREFIX
#   make test                 - Run CTest suite for the SDK build
#   make clean                - Remove SDK build artifacts

ROOT       := $(abspath ..)
BUILD_DIR  ?= $(ROOT)/build/sdk
DIST_DIR   := $(BUILD_DIR)/dist/stillwater-sdk
DIST_TAR   := $(BUILD_DIR)/dist/stillwater-sdk.tar.gz
APP_DIST_TAR := $(BUILD_DIR)/dist/stillwater-app-sdk.tar.gz
PREFIX     ?= $(HOME)/.local
SKIA_DIR   ?= $(HOME)/.local/opt/skia-m157
BUILD_TYPE ?= RelWithDebInfo
JOBS       ?= $(shell nproc 2>/dev/null || echo 4)

SKIA_CMAKE := $(SKIA_DIR)/lib/cmake/Skia/SkiaConfig.cmake

.PHONY: all skia configure libs ui-kit settings files-neo files-plugin install-files-plugin bar-widget install-bar-widget desktop-widget install-desktop-widget package app-sdk install test clean help

all: libs settings files-plugin bar-widget desktop-widget

help:
	@echo "Stillwater WM SDK targets:"
	@echo "  make skia                  Install Skia m157 if needed (SKIA_DIR=$(SKIA_DIR))"
	@echo "  make libs                  Build sw_util, sw_theme, sw_ui_kit, sw_services, sw_video"
	@echo "  make ui-kit                Build sw::ui_kit, sw::theme, sw::util"
	@echo "  make settings              Build stillwater-settings (starter UI Kit app)"
	@echo "  make files-neo             Build stillwater-files-neo"
	@echo "  make files-plugin          Build sample files-neo plugin (.so)"
	@echo "  make install-files-plugin  Install sample plugin to ~/.local/share/stillwater/files-plugins"
	@echo "  make package               Build standalone SDK directory & tarball ($(DIST_TAR))"
	@echo "  make app-sdk               The app SDK alone: WIT, guide, examples ($(APP_DIST_TAR))"
	@echo "  make install               Install full SDK to PREFIX=$(PREFIX)"
	@echo "  make test                  Run CTest suite"
	@echo "  make clean                 Clean $(BUILD_DIR)"

skia:
	@chmod +x $(CURDIR)/scripts/install-skia.sh
	@MYSHELL_SKIA_DIR="$(SKIA_DIR)" $(CURDIR)/scripts/install-skia.sh

$(SKIA_CMAKE):
	@echo "Skia not found at $(SKIA_DIR). Running scripts/install-skia.sh..."
	@$(MAKE) skia

$(BUILD_DIR)/CMakeCache.txt: $(SKIA_CMAKE)
	cmake -S $(ROOT) -B $(BUILD_DIR) \
		-DCMAKE_BUILD_TYPE=$(BUILD_TYPE) \
		-DMYSHELL_SKIA_DIR="$(SKIA_DIR)" \
		-DMYSHELL_SKIA_RPATH="$(SKIA_DIR)/lib"

configure: $(BUILD_DIR)/CMakeCache.txt

ui-kit: configure
	cmake --build $(BUILD_DIR) --target sw_util sw_theme sw_ui_kit -j$(JOBS)

libs: configure
	cmake --build $(BUILD_DIR) --target sw_util sw_theme sw_ui_kit sw_services sw_video -j$(JOBS)

settings: configure
	cmake --build $(BUILD_DIR) --target stillwater-settings -j$(JOBS)

files-neo: configure
	cmake --build $(BUILD_DIR) --target stillwater-files-neo -j$(JOBS)

files-plugin:
	$(MAKE) -C $(CURDIR)/examples/files-plugin SKIA_DIR="$(SKIA_DIR)" BUILD_DIR="$(BUILD_DIR)/examples/files-plugin"

install-files-plugin: files-plugin
	$(MAKE) -C $(CURDIR)/examples/files-plugin SKIA_DIR="$(SKIA_DIR)" BUILD_DIR="$(BUILD_DIR)/examples/files-plugin" install

bar-widget:
	$(MAKE) -C $(CURDIR)/examples/bar-widget SKIA_DIR="$(SKIA_DIR)" BUILD_DIR="$(BUILD_DIR)/examples/bar-widget"

install-bar-widget: bar-widget
	$(MAKE) -C $(CURDIR)/examples/bar-widget SKIA_DIR="$(SKIA_DIR)" BUILD_DIR="$(BUILD_DIR)/examples/bar-widget" install

desktop-widget:
	$(MAKE) -C $(CURDIR)/examples/desktop-widget SKIA_DIR="$(SKIA_DIR)" BUILD_DIR="$(BUILD_DIR)/examples/desktop-widget"

install-desktop-widget: desktop-widget
	$(MAKE) -C $(CURDIR)/examples/desktop-widget SKIA_DIR="$(SKIA_DIR)" BUILD_DIR="$(BUILD_DIR)/examples/desktop-widget" install

package: libs
	@chmod +x "$(CURDIR)/scripts/stage-sdk.sh"
	@"$(CURDIR)/scripts/stage-sdk.sh" --root "$(ROOT)" --build "$(BUILD_DIR)" --dest "$(DIST_DIR)" --mode package
	tar -C "$(BUILD_DIR)/dist" -czf "$(DIST_TAR)" stillwater-sdk
	@echo "Packaged standalone SDK: $(DIST_TAR)"

app-sdk:
	@rm -rf "$(BUILD_DIR)/dist/stillwater-app-sdk"
	@"$(CURDIR)/scripts/stage-app-sdk.sh" "$(BUILD_DIR)/dist/stillwater-app-sdk"
	tar -C "$(BUILD_DIR)/dist" -czf "$(APP_DIST_TAR)" stillwater-app-sdk
	@echo "Packaged the app SDK: $(APP_DIST_TAR)"

install: libs settings files-plugin
	@chmod +x "$(CURDIR)/scripts/stage-sdk.sh"
	@"$(CURDIR)/scripts/stage-sdk.sh" --root "$(ROOT)" --build "$(BUILD_DIR)" --dest "$(PREFIX)" --mode install
	@echo "Installed Stillwater SDK to $(PREFIX)"

test: configure
	ctest --test-dir $(BUILD_DIR) --output-on-failure

clean:
	rm -rf "$(BUILD_DIR)"
	$(MAKE) -C $(CURDIR)/examples/files-plugin clean
