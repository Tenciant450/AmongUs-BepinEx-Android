LOCAL_PATH := $(call my-dir)
include $(CLEAR_VARS)
LOCAL_MODULE := main
LOCAL_SRC_FILES := main_stub.cpp
LOCAL_CPPFLAGS := -std=c++17 -fexceptions
LOCAL_LDLIBS := -ldl -llog -lz -landroid
include $(BUILD_SHARED_LIBRARY)

