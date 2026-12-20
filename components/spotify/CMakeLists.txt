# Spotify Connect (cspot) component. cspot's headers stay private to this component; ESPuino only
# sees include/SpotifyConnect.h. cspot/setup_cspot.py fetches the cspot sources and sets
# ESPUINO_SPOTIFY only for environments with -DSPOTIFY_ENABLE; everywhere else the component is
# header-only (also if an old checkout is still lying around).

# relative to this file: during IDF's early requirement scan CMAKE_SOURCE_DIR is not the project dir
get_filename_component(CSPOT_DIR "${CMAKE_CURRENT_LIST_DIR}/../../cspot/upstream/cspot" ABSOLUTE)

if(DEFINED ENV{ESPUINO_SPOTIFY} AND EXISTS ${CSPOT_DIR}/CMakeLists.txt)
    idf_component_register(
        SRCS SpotifyConnect.cpp SpotifyAudioSink.cpp SpotifyPlayer.cpp SpotifyCatalog.cpp
        INCLUDE_DIRS include
        PRIV_REQUIRES nvs_flash esp_driver_i2s esp_timer esp_system mbedtls lwip pthread espressif__mdns esp_http_client
    )

    # bundled cspot libraries emit warnings that newer GCC treats as errors
    idf_build_set_property(COMPILE_OPTIONS "-Wno-error;-Wno-error=array-bounds;-Wno-array-bounds;-Wno-error=stringop-overflow;-Wno-stringop-overflow;-Wno-sizeof-array-div" APPEND)
    idf_build_set_property(CXX_COMPILE_OPTIONS "-Wno-overloaded-virtual" APPEND)

    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)
    # bell's codec wrappers stay on (its sources are globbed and depend on each other); its decoders
    # live in namespace bell / use other C names than ESP32-audioI2S, so they do not clash.
    # Sinks and MQTT are not needed.
    foreach(codec AAC MP3 OPUS VORBIS ALAC)
        set(BELL_CODEC_${codec} ON CACHE BOOL "" FORCE)
    endforeach()
    set(BELL_DISABLE_SINKS ON CACHE BOOL "" FORCE)
    set(BELL_DISABLE_MQTT ON CACHE BOOL "" FORCE)
    add_subdirectory(${CSPOT_DIR} ${CMAKE_CURRENT_BINARY_DIR}/cspot)

    target_link_libraries(${COMPONENT_LIB} PRIVATE cspot)
    target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++20)
else()
    idf_component_register(INCLUDE_DIRS include)
endif()
