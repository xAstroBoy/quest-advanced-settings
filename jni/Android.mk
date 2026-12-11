LOCAL_PATH := $(call my-dir)
include $(CLEAR_VARS)
# libquest_as.so — the native half of Quest Advanced Settings: the OpenXR space tools
# (xrspace.cpp) and the JNI entry. Loaded into every scoped process; inert in a process that
# never loads an OpenXR loader.
LOCAL_MODULE     := quest_as
LOCAL_SRC_FILES  := xrspace.cpp qas_entry.cpp
LOCAL_C_INCLUDES := $(LOCAL_PATH)
LOCAL_CPPFLAGS   := -std=c++17 -fvisibility=hidden -fexceptions -frtti -Os -Wno-unused
# 16 KiB max page size so the .so can be mapped directly out of the apk on any kernel.
LOCAL_LDFLAGS    := -Wl,--no-gc-sections -Wl,-z,max-page-size=16384
LOCAL_LDLIBS     := -llog
include $(BUILD_SHARED_LIBRARY)
