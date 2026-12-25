// Stand-in for FFmpeg's private config.h, for builds against an app's FFmpeg frameworks (VION_FFMPEG_DIR).
//
// codec/src/aac.cpp includes FFmpeg's internal libavcodec/codec_internal.h, which includes config.h. The
// frameworks ship codec_internal.h but not config.h. FFCodec's layout in it does not depend on any
// configuration value; only the CODEC_LONG_NAME and UPDATE_THREAD_CONTEXT helpers read these two, and Vion
// does not use them. Only the codec module has this folder on its include path.
#pragma once

#define CONFIG_SMALL 0
#define HAVE_THREADS 1
