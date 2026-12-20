cmake_minimum_required(VERSION 3.16.0)
# cspot/bell (Spotify Connect) still declare CMake < 3.5, which CMake 4 refuses otherwise
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ESPuino)
