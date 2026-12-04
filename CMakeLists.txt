# /****************************************************************************
# Copyright (c) 2013-2014 cocos2d-x.org
# Copyright (c) 2019-present Axmol Engine contributors (see AUTHORS.md).
#
# https://axmol.dev/
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:

# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.

# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.
# ****************************************************************************/

cmake_minimum_required(VERSION 3.22...4.1)

set(APP_NAME AxmolFighter-Client)

project(${APP_NAME})

if(XCODE)
  set(CMAKE_XCODE_GENERATE_TOP_LEVEL_PROJECT_ONLY TRUE)
endif()

set(_is_axmol_embed FALSE)
set(_AX_USE_PREBUILT FALSE)

set(CMAKE_MODULE_PATH
  ${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules
)

# NOTE: The order of the cmake module "include(AXGame...)" statements matters
include(AXGameEngineOptions)
include(AXGameEngineSetup)

# The common cross-platforms source files and header files
file(GLOB_RECURSE GAME_HEADER CONFIGURE_DEPENDS
  Source/*.h Source/*.hpp
)

file(GLOB_RECURSE GAME_SOURCE CONFIGURE_DEPENDS
  Source/*.cpp Source/*.c Source/*.cc
)

# 排除 protobuf（由 add_subdirectory 单独编译）。vfs 运行时随本目标编译。
list(FILTER GAME_HEADER EXCLUDE REGEX "Source/3rd/protobuf/")
list(FILTER GAME_SOURCE EXCLUDE REGEX "Source/3rd/protobuf/")
list(FILTER GAME_SOURCE EXCLUDE REGEX "Source/mugen/core/Object\\.cpp$")
list(FILTER GAME_SOURCE EXCLUDE REGEX "Source/mugen/core/math/Vec2\\.cpp$")
list(FILTER GAME_SOURCE EXCLUDE REGEX "Source/mugen/core/math/Vec3\\.cpp$")

option(MG_SPINE_USE_3_4 "mugen/avatar uses bundled Spine 3.4" ON)
if(NOT MG_SPINE_USE_3_4)
  list(FILTER GAME_HEADER EXCLUDE REGEX "Source/3rd/spine_3_4/")
  list(FILTER GAME_SOURCE EXCLUDE REGEX "Source/3rd/spine_3_4/")
else()
  # Spine 3.4 runtime is C; keep MSVC from compiling those files as C++.
  file(GLOB SPINE34_C_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/3rd/spine_3_4/*.c")
  set_source_files_properties(${SPINE34_C_SOURCES} PROPERTIES LANGUAGE C)
  # Spine 3.4 用普通 char 承载有符号字节（readSByte → IK bendDirection = -1）。
  # ARM Android 上 char 默认无符号，-1 会变成 255，导致双骨骼 IK（大腿/小腿）角度乘 255 后乱转。
  # 不改 3rd 源码，统一按有符号 char 编译这些 C 文件，与 x86 / Apple arm64 行为一致。
  if(NOT MSVC)
    set_source_files_properties(${SPINE34_C_SOURCES} PROPERTIES COMPILE_OPTIONS "-fsigned-char")
  endif()
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/VfsSources.cmake")

set(GAME_INC_DIRS
  "${CMAKE_CURRENT_SOURCE_DIR}/Source"
  "${CMAKE_CURRENT_SOURCE_DIR}/Source/3rd" # <spine_3_4/...> <vfs/...>
  "${CMAKE_CURRENT_SOURCE_DIR}/Source/3rd/protobuf/src"
)

# 编译 protobuf-lite 静态库
set(protobuf_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_PROTOC_BINARIES OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(protobuf_WITH_ZLIB OFF CACHE BOOL "" FORCE)
set(protobuf_MSVC_STATIC_RUNTIME OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_LIBPROTOC OFF CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/Source/3rd/protobuf/cmake" protobuf EXCLUDE_FROM_ALL)
if(WIN32)
  set_property(TARGET libprotobuf-lite PROPERTY INTERFACE_LINK_LIBRARIES "")
  if(TARGET libprotobuf)
    set_property(TARGET libprotobuf PROPERTY INTERFACE_LINK_LIBRARIES "")
  endif()
endif()

set(content_folder
  "${CMAKE_CURRENT_SOURCE_DIR}/Content"
)

if(APPLE)
  ax_mark_multi_resources(common_content_files RES_TO "Resources" FOLDERS ${content_folder})
  # ax_mark_multi_resources globs Content at configure time. Xcode Copy Files then
  # snapshots those paths; ZERO_CHECK can regenerate the pbx in the same build
  # while Copy Files still lists deleted files (lstat, exit 65).
  # Keep font files out of that list; POST_BUILD syncs the live directory.
  list(FILTER common_content_files EXCLUDE REGEX "/mugen/font/")
  file(GLOB _mg_hurt_font_files LIST_DIRECTORIES false
    "${content_folder}/mugen/font/*")
  if(NOT _mg_hurt_font_files)
    message(FATAL_ERROR "Content/mugen/font is empty; hurt BMFont faces cannot pack")
  endif()
elseif(WINDOWS)
  ax_mark_multi_resources(common_content_files RES_TO "Content" FOLDERS ${content_folder})
endif()

include(AXGameSourceSetup)

# mark app complie info and libs info
set(APP_SOURCES
  ${GAME_HEADER}
  ${GAME_SOURCE}
)

if(LINUX OR MACOSX OR WINDOWS)
  option(_AX_TESTS "Enable doctest" OFF)
endif()

if(_AX_TESTS)
  set(TEST_TARGET_NAME "${APP_NAME}_test")

  file(GLOB_RECURSE TEST_HEADER CONFIGURE_DEPENDS
    Tests/*.h Tests/*.hpp
  )
  list(APPEND TEST_HEADER ${GAME_HEADER})

  file(GLOB_RECURSE TEST_SOURCE CONFIGURE_DEPENDS
    Tests/*.cpp Tests/*.c
  )
  list(APPEND TEST_SOURCE ${GAME_SOURCE})

  set(TEST_TARGET_SOURCES
    ${APP_SOURCES}
    ${TEST_HEADER}
    ${TEST_SOURCE}
  )

 set(TEST_INC_DIRS
   "${CMAKE_CURRENT_SOURCE_DIR}/Tests"
   "${CMAKE_CURRENT_SOURCE_DIR}/Source"
   "${CMAKE_CURRENT_SOURCE_DIR}/Source/3rd"
   "${CMAKE_CURRENT_SOURCE_DIR}/Source/3rd/protobuf/src"
 )
endif()

include(AXGameTargetSetup)

if(MSVC)
  target_compile_options(${APP_NAME} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/Zc:preprocessor>)
  if(_AX_TESTS)
    target_compile_options(${TEST_TARGET_NAME} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/Zc:preprocessor>)
  endif()
endif()

# <spine_3_4/xxx.h> 以 Source/3rd 为根目录
target_include_directories(${APP_NAME} BEFORE PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/Source/3rd")

if(MG_SPINE_USE_3_4)
  target_compile_definitions(${APP_NAME} PRIVATE MG_SPINE_USE_3_4=1)
else()
  target_compile_definitions(${APP_NAME} PRIVATE MG_SPINE_USE_3_4=0)
endif()
if(_AX_TESTS)
  target_include_directories(${TEST_TARGET_NAME} BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/3rd")
  if(MG_SPINE_USE_3_4)
    target_compile_definitions(${TEST_TARGET_NAME} PRIVATE MG_SPINE_USE_3_4=1)
  else()
    target_compile_definitions(${TEST_TARGET_NAME} PRIVATE MG_SPINE_USE_3_4=0)
  endif()
endif()

# 链接 protobuf-lite
target_link_libraries(${APP_NAME} libprotobuf-lite)
if(_AX_TESTS)
  target_link_libraries(${TEST_TARGET_NAME} libprotobuf-lite)
endif()

function(mg_sync_bundle_fonts target_name)
  if(APPLE)
    # Last app phase, before implicit codesign. Xcode emits alwaysOutOfDate=1 so
    # this runs on every xcodebuild of the target, including an up-to-date binary.
    # Do not attach this as a separate ALL target: that would run after iOS
    # codesign. macOS: Contents/Resources/mugen/font; iOS: mugen/font.
    if(MACOSX)
      set(_mg_font_bundle_rel "Resources/mugen/font")
    else()
      set(_mg_font_bundle_rel "mugen/font")
    endif()
    add_custom_command(TARGET ${target_name} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E rm -rf
        "$<TARGET_BUNDLE_CONTENT_DIR:${target_name}>/${_mg_font_bundle_rel}"
      COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${content_folder}/mugen/font"
        "$<TARGET_BUNDLE_CONTENT_DIR:${target_name}>/${_mg_font_bundle_rel}")
  endif()
endfunction()

# mark app resources, resource will be copy auto after mark
ax_setup_app_config(${APP_NAME})
mg_sync_bundle_fonts(${APP_NAME})

if(_AX_TESTS)
  ax_setup_app_config(${TEST_TARGET_NAME} CONSOLE)
  mg_sync_bundle_fonts(${TEST_TARGET_NAME})
  # Both targets use the same generated shaders; Xcode needs an explicit order.
  add_dependencies(${TEST_TARGET_NAME} ${APP_NAME})
endif()

# Add any libraries you need to link to the project after this point
# vfs 编进本目标：IFileStream 与引擎共用。
target_compile_definitions(${APP_NAME} PRIVATE VFS_WITH_AXMOL=1)
if(_AX_TESTS)
  target_compile_definitions(${TEST_TARGET_NAME} PRIVATE VFS_WITH_AXMOL=1)
endif()
if(ANDROID)
  target_link_libraries(${APP_NAME} android)
endif()

# Default Platform-specific setup
include(AXGamePlatformSetup)

# Make sure the AXGameFinalSetup is included at the end of this file
include(AXGameFinalSetup)
