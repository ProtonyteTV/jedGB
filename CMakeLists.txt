cmake_minimum_required(VERSION 3.20)
project(jedGB CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(JEDGB_IOS TRUE)
    enable_language(OBJC OBJCXX)
endif()

if(WIN32)
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static")
endif()

# Desktop uses the installed SDL2. Android and iOS build SDL2 from source.
set(JEDGB_SDL_SOURCE_DIR "" CACHE PATH "SDL2 source tree to build instead of using an installed SDL2")
if(JEDGB_SDL_SOURCE_DIR)
    add_subdirectory(${JEDGB_SDL_SOURCE_DIR} ${CMAKE_BINARY_DIR}/sdl2 EXCLUDE_FROM_ALL)
elseif(JEDGB_IOS)
    include(FetchContent)
    FetchContent_Declare(SDL2 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
                         GIT_TAG release-2.30.9 GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(SDL2)
else()
    find_package(SDL2 REQUIRED)
endif()

set(SOURCES
    src/main.cpp
    src/bus.cpp
    src/cpu.cpp
    src/ppu.cpp
    src/cartridge.cpp
    src/mappers.cpp
    src/apu.cpp
    src/sgb.cpp
    src/touch_controls.cpp
    src/toolbar.cpp
    src/jedgb_api.cpp
)

if(ANDROID)
    add_library(jedGB SHARED ${SOURCES} src/mobile_android.cpp)
    set_target_properties(jedGB PROPERTIES OUTPUT_NAME main)   # SDLActivity loads libmain.so
elseif(JEDGB_IOS)
    add_executable(jedGB MACOSX_BUNDLE ${SOURCES} src/mobile_ios.mm)
    set_source_files_properties(src/mobile_ios.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    set_target_properties(jedGB PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/ios/Info.plist.in
        MACOSX_BUNDLE_GUI_IDENTIFIER com.jedplatforms.jedgb
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER com.jedplatforms.jedgb
        XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
        XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET 13.0)
else()
    add_executable(jedGB ${SOURCES} src/tinyfiledialogs.c)
endif()

# Windows: use UTF-8 file paths, so ROMs with accented or non-Latin names open
if(MSVC)
    target_sources(jedGB PRIVATE windows/jedgb.manifest)
elseif(MINGW)
    enable_language(RC)
    target_sources(jedGB PRIVATE windows/jedgb.rc)
endif()

target_link_libraries(jedGB PRIVATE ${CMAKE_DL_LIBS})

target_include_directories(jedGB PRIVATE 
    ${CMAKE_CURRENT_SOURCE_DIR}/include 
    ${SDL2_INCLUDE_DIRS}
)

if(ANDROID)
    target_link_libraries(jedGB PRIVATE SDL2::SDL2)
elseif(JEDGB_IOS)
    target_link_libraries(jedGB PRIVATE SDL2::SDL2main SDL2::SDL2-static "-framework UIKit" "-framework Foundation")
elseif(WIN32)
    if(MINGW)
        target_link_libraries(jedGB PRIVATE mingw32)
    endif()
    if(TARGET SDL2::SDL2main)
        target_link_libraries(jedGB PRIVATE SDL2::SDL2main)
    endif()
    if(TARGET SDL2::SDL2-static)
        target_link_libraries(jedGB PRIVATE SDL2::SDL2-static)
    elseif(TARGET SDL2::SDL2)
        target_link_libraries(jedGB PRIVATE SDL2::SDL2)
    else()
        target_link_libraries(jedGB PRIVATE ${SDL2_LIBRARIES})
    endif()
    target_link_libraries(jedGB PRIVATE comdlg32)
else()
    if(TARGET SDL2::SDL2)
        target_link_libraries(jedGB PRIVATE SDL2::SDL2)
    else()
        target_link_libraries(jedGB PRIVATE ${SDL2_LIBRARIES})
    endif()
endif()
