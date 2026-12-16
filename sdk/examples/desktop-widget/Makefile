# Standalone Makefile for building a Stillwater Desktop Widget plugin (.so)
# Works both inside the Stillwater_WM repo and inside an unpacked/installed Stillwater SDK.

SDK_ROOT   ?= $(abspath ../..)
REPO_ROOT  ?= $(abspath ../../..)
BUILD_DIR  ?= $(CURDIR)/build
SKIA_DIR   ?= $(HOME)/.local/opt/skia-m157
WIDGET_DIR ?= $(HOME)/.local/share/stillwater/desktop-widgets
TARGET     := $(BUILD_DIR)/weather_desktop_widget.so

ifneq ($(wildcard $(SDK_ROOT)/include/stillwater/desktop_widget.hpp),)
    INC_FLAGS := -I$(SDK_ROOT)/include
else ifneq ($(wildcard $(SDK_ROOT)/include/stillwater-sdk/stillwater/desktop_widget.hpp),)
    INC_FLAGS := -I$(SDK_ROOT)/include/stillwater-sdk
else
    INC_FLAGS := -I$(REPO_ROOT)/plugin/include -I$(REPO_ROOT)/libs/ui -I$(REPO_ROOT)/libs/services -I$(REPO_ROOT)/libs/util
endif

CXX      ?= g++
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
            -fPIC -fno-rtti -fvisibility=hidden -DMYSHELL_HAVE_SKIA \
            $(INC_FLAGS) -I$(SKIA_DIR) -DSK_GL -DSK_GANESH
LDFLAGS  := -shared -fPIC -lcurl

.PHONY: all install clean

all: $(TARGET)

$(TARGET): weather_widget.cpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ weather_widget.cpp

install: $(TARGET)
	install -d "$(WIDGET_DIR)"
	install -m755 "$(TARGET)" "$(WIDGET_DIR)/weather_desktop_widget.so"
	@echo "Installed $(WIDGET_DIR)/weather_desktop_widget.so"

clean:
	rm -rf "$(BUILD_DIR)"
