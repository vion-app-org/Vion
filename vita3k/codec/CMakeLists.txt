add_library(
    codec
    STATIC
    include/codec/state.h
    include/codec/types.h
    src/atrac9.cpp
    src/decoder.cpp
    src/aac.cpp
    src/h264.cpp
    src/mjpeg.cpp
    src/mp3.cpp
    src/pcm.cpp
    src/player.cpp
)

target_include_directories(codec PUBLIC include)
target_link_libraries(codec PRIVATE ffmpeg libatrac9 util)
if(IOS AND VION_FFMPEG_DIR)
	# aac.cpp uses FFmpeg's internal codec_internal.h, which needs a config.h the frameworks don't ship
	target_include_directories(codec PRIVATE "${CMAKE_SOURCE_DIR}/vita3k/any-apple-os/ffmpeg-shim")
endif()
