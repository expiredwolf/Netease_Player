cmake_minimum_required(VERSION 3.22)
# ESP-IDF v6.1-beta1 + GCC 15 emits false-positive strict-aliasing warnings in
# the sdmmc driver. Do not turn those warnings into build failures.
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wno-error=strict-aliasing")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-error=strict-aliasing")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(netease_player)
