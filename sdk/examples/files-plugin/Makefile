# Standalone Makefile for building an external stillwater-files-neo plugin (.so)
# Works both inside the Stillwater_WM repo and inside an unpacked/installed Stillwater SDK.

SDK_ROOT   ?= $(abspath ../..)
REPO_ROOT  ?= $(abspath ../../..)
BUILD_DIR  ?= $(CURDIR)/build
SKIA_DIR   ?= $(HOME)/.local/opt/skia-m157
PLUGIN_DIR ?= $(HOME)/.local/share/stillwater/files-plugins
TARGET     := $(BUILD_DIR)/sample_files_plugin.so

ifneq ($(wildcard $(SDK_ROOT)/include/files-neo/plugin.hpp),)
    INC_FLAGS := -I$(SDK_ROOT)/include/files-neo -I$(SDK_ROOT)/include -I$(SDK_ROOT)/include/util
else ifneq ($(wildcard $(SDK_ROOT)/include/stillwater-sdk/files-neo/plugin.hpp),)
    INC_FLAGS := -I$(SDK_ROOT)/include/stillwater-sdk/files-neo -I$(SDK_ROOT)/include/stillwater-sdk -I$(SDK_ROOT)/include/stillwater-sdk/util
else
    INC_FLAGS := -I$(REPO_ROOT)/tools/files-neo -I$(REPO_ROOT)/libs/ui -I$(REPO_ROOT)/libs/util
endif

CXX        ?= g++
CXXFLAGS   := -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
              -fPIC -fno-rtti -fvisibility=hidden -DMYSHELL_HAVE_SKIA \
              $(INC_FLAGS) -I$(SKIA_DIR) -DSK_GL -DSK_GANESH
LDFLAGS    := -shared -fPIC

.PHONY: all install clean

all: $(TARGET)

$(TARGET): sample_plugin.cpp sample_plugin.hpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ sample_plugin.cpp

install: $(TARGET)
	install -d "$(PLUGIN_DIR)"
	install -m755 "$(TARGET)" "$(PLUGIN_DIR)/sample_files_plugin.so"
	@echo "Installed $(PLUGIN_DIR)/sample_files_plugin.so"

clean:
	rm -rf "$(BUILD_DIR)"
