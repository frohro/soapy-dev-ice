// AudioImpl.hpp — miniaudio context + device wrapper.
//
// This header must be included ONLY in Streaming.cpp (which also defines
// MINIAUDIO_IMPLEMENTATION before including miniaudio.h) and Settings.cpp
// (for sample-rate audio device restart).

#pragma once
#include "miniaudio.h"

struct AudioImpl {
    ma_context context;
    ma_device  device;
    bool       contextOk = false;
    bool       deviceOk  = false;
};
