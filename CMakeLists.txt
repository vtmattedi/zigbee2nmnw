cmake_minimum_required(VERSION 3.22)
# Offline builds (no component registry) pass their component folders here.
if(DEFINED ENV{NM_EXTRA_COMPONENTS})
    set(EXTRA_COMPONENT_DIRS $ENV{NM_EXTRA_COMPONENTS})
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(zigbee2nmnw)
