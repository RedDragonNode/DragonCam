cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Use Qt functionality" ON)

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

find_package(obs-frontend-api REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)

find_package(Qt6 REQUIRED COMPONENTS Widgets Core)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
set_target_properties(
  ${CMAKE_PROJECT_NAME}
  PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
)

# FFmpeg ships with OBS (bin/64bit/avcodec-*.dll ...); headers and import
# libraries come with obs-deps.
find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h REQUIRED)
foreach(_lib IN ITEMS avcodec avutil swscale)
  find_library(FFMPEG_${_lib}_LIBRARY ${_lib} REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE ${FFMPEG_${_lib}_LIBRARY})
endforeach()
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE ${FFMPEG_INCLUDE_DIR})

# nlohmann/json is header-only and part of obs-deps
find_path(NLOHMANN_INCLUDE_DIR nlohmann/json.hpp REQUIRED)
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE ${NLOHMANN_INCLUDE_DIR})

if(WIN32)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE ws2_32 iphlpapi)
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/plugin-main.cpp
    src/phone-source.cpp
    src/phone-source.hpp
    src/decoder.cpp
    src/decoder.hpp
    src/placeholder.cpp
    src/placeholder.hpp
    src/qrcode.cpp
    src/qrcode.hpp
    src/service.cpp
    src/service.hpp
    src/ui.cpp
    src/ui.hpp
)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})
