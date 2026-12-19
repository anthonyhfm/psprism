cmake_minimum_required(VERSION 3.20)
project(psprism VERSION 0.1.0 LANGUAGES CXX)

option(PSPRECOMP_BUILD_BENCHMARKS "Build deterministic CPU microbenchmarks" OFF)
option(REFRACT_USE_FFMPEG "Enable FFmpeg-backed PSMF/H.264 decoding" ON)

if(REFRACT_USE_FFMPEG)
    set(REFRACT_FFMPEG_HINTS
        /opt/homebrew/opt/ffmpeg
        /usr/local/opt/ffmpeg)
    find_path(REFRACT_FFMPEG_INCLUDE_DIR libavcodec/avcodec.h
        HINTS ${REFRACT_FFMPEG_HINTS} PATH_SUFFIXES include REQUIRED)
    foreach(REFRACT_FFMPEG_COMPONENT avcodec avformat avutil swscale)
        string(TOUPPER "${REFRACT_FFMPEG_COMPONENT}" REFRACT_FFMPEG_COMPONENT_UPPER)
        find_library(REFRACT_${REFRACT_FFMPEG_COMPONENT_UPPER}_LIBRARY
            NAMES ${REFRACT_FFMPEG_COMPONENT}
            HINTS ${REFRACT_FFMPEG_HINTS} PATH_SUFFIXES lib REQUIRED)
        list(APPEND REFRACT_FFMPEG_LIBRARIES
            ${REFRACT_${REFRACT_FFMPEG_COMPONENT_UPPER}_LIBRARY})
    endforeach()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(psprism
    src/main.cpp
    src/decrypt.cpp
    src/hash.cpp
    src/elf/loader.cpp
    src/elf/code_map.cpp
    src/elf/image.cpp
    src/emitter/relocations.cpp
    src/emitter/format.cpp
    src/emitter/analysis.cpp
    src/emitter/instruction.cpp
    src/emitter/cpp_output.cpp
    src/emitter/project_output.cpp
    src/emitter/coverage.cpp
    src/iso.cpp
    src/iso_patch.cpp
    src/nids.cpp
    src/project/input.cpp
    src/project/templates.cpp
    src/project/iso_patch_template.cpp
    src/project/export.cpp
    src/project/hydrate.cpp
)
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    add_library(refract_native STATIC refract/startup/native.cpp)
    enable_language(OBJCXX)
    target_sources(refract_native PRIVATE
        refract/src/host/macos_frontend.mm
        refract/startup/services.cpp
        refract/src/runtime.cpp
        refract/src/utility_data.cpp
        refract/src/host/audio_engine.cpp
        refract/src/host/common.cpp
        refract/src/host/macos.cpp
        refract/src/stubs/mpeg/media_engine.cpp
        refract/third_party/at3_standalone/compat.cpp
        refract/third_party/at3_standalone/atrac3plusdsp.cpp
        refract/third_party/at3_standalone/atrac.cpp
        refract/third_party/at3_standalone/atrac3plus.cpp
        refract/third_party/at3_standalone/fft.cpp
        refract/third_party/at3_standalone/atrac3.cpp
        refract/third_party/at3_standalone/mem.cpp
        refract/third_party/at3_standalone/atrac3plusdec.cpp
        refract/third_party/at3_standalone/get_bits.cpp)
    target_compile_options(refract_native PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc;-std=c++20>)
    target_include_directories(refract_native PRIVATE include refract/include refract/src refract/third_party/at3_standalone)
    target_include_directories(psprism PRIVATE refract/include)
    target_compile_options(refract_native PRIVATE -Oz -flto)
    if(REFRACT_USE_FFMPEG)
        target_compile_definitions(refract_native PRIVATE REFRACT_HAS_FFMPEG=1)
        target_include_directories(refract_native PRIVATE ${REFRACT_FFMPEG_INCLUDE_DIR})
        target_compile_definitions(psprism PRIVATE
            PSPRISM_AVCODEC="${REFRACT_AVCODEC_LIBRARY}"
            PSPRISM_AVUTIL="${REFRACT_AVUTIL_LIBRARY}"
            PSPRISM_SWSCALE="${REFRACT_SWSCALE_LIBRARY}")
    endif()
    target_sources(psprism PRIVATE
        src/allegrex/program.cpp
        src/arm64/emitter.cpp
        src/arm64/integer.cpp
        src/arm64/memory.cpp
        src/arm64/floating.cpp
        src/arm64/vfpu.cpp
        src/native/command.cpp
        src/macos/toolchain.cpp
        src/n3ds/backend.cpp
        src/n3ds/vfpu.cpp
        src/n3ds/toolchain.cpp)
    target_compile_definitions(psprism PRIVATE PSPRISM_RUNTIME="$<TARGET_FILE:refract_native>")
    add_dependencies(psprism refract_native)
endif()
execute_process(
    COMMAND git rev-parse --short=12 HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE PSPRISM_REVISION
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
if(NOT PSPRISM_REVISION)
    set(PSPRISM_REVISION unknown)
endif()
target_compile_definitions(psprism PRIVATE
    PSPRECOMP_SOURCE_INCLUDE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/include"
    REFRACT_REFRACT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/refract"
    PSPRECOMP_BUILD_REVISION="${PSPRISM_REVISION}")
target_include_directories(psprism PRIVATE src include)
target_compile_options(psprism PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(psprism PRIVATE ${CMAKE_DL_LIBS})

if(PSPRECOMP_BUILD_BENCHMARKS)
    add_executable(cpu_benchmarks tests/cpu_benchmarks.cpp)
    target_include_directories(cpu_benchmarks PRIVATE include)
    target_compile_options(cpu_benchmarks PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

include(CTest)
if(BUILD_TESTING)
    set(REFRACT_ATRAC_TEST_SOURCES
        refract/third_party/at3_standalone/atrac.cpp
        refract/third_party/at3_standalone/atrac3.cpp
        refract/third_party/at3_standalone/atrac3plus.cpp
        refract/third_party/at3_standalone/atrac3plusdec.cpp
        refract/third_party/at3_standalone/atrac3plusdsp.cpp
        refract/third_party/at3_standalone/get_bits.cpp
        refract/third_party/at3_standalone/compat.cpp
        refract/third_party/at3_standalone/fft.cpp
        refract/third_party/at3_standalone/mem.cpp)
    add_library(refract_atrac_test STATIC ${REFRACT_ATRAC_TEST_SOURCES})
    target_include_directories(refract_atrac_test PUBLIC
        refract/third_party/at3_standalone)

    add_executable(runtime_tests tests/runtime_tests.cpp)
    target_include_directories(runtime_tests PRIVATE include)
    target_compile_definitions(runtime_tests PRIVATE PSPRECOMP_PROFILE_CPU)
    target_compile_options(runtime_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME runtime_tests COMMAND runtime_tests)

    add_executable(iso_tests tests/iso_tests.cpp src/iso.cpp src/decrypt.cpp)
    target_include_directories(iso_tests PRIVATE src)
    target_compile_options(iso_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_link_libraries(iso_tests PRIVATE ${CMAKE_DL_LIBS})
    add_test(NAME iso_tests COMMAND iso_tests)

    add_executable(elf_tests
        tests/elf_tests.cpp
        src/elf/loader.cpp
        src/elf/code_map.cpp
        src/elf/image.cpp)
    target_include_directories(elf_tests PRIVATE src)
    target_compile_options(elf_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME elf_tests COMMAND elf_tests)

    add_executable(emitter_tests
        tests/emitter_tests.cpp
        src/emitter/relocations.cpp
        src/emitter/format.cpp
        src/emitter/analysis.cpp
        src/emitter/instruction.cpp
        src/emitter/cpp_output.cpp
        src/emitter/project_output.cpp
        src/emitter/coverage.cpp
        src/elf/loader.cpp
        src/elf/code_map.cpp
        src/elf/image.cpp
        src/nids.cpp)
    target_include_directories(emitter_tests PRIVATE src include)
    target_compile_options(emitter_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME emitter_tests COMMAND emitter_tests)

    add_executable(refract_utility_tests
        tests/refract_utility_tests.cpp
        refract/src/utility_data.cpp)
    target_include_directories(refract_utility_tests PRIVATE
        include
        refract/src)
    target_compile_options(refract_utility_tests PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME refract_utility_tests COMMAND refract_utility_tests)

    add_executable(refract_audio_tests
        tests/refract_audio_tests.cpp
        refract/src/host/audio_engine.cpp)
    target_include_directories(refract_audio_tests PRIVATE
        include
        refract/src)
    target_compile_options(refract_audio_tests PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME refract_audio_tests COMMAND refract_audio_tests)

    add_executable(refract_touch_tests
        tests/refract_touch_tests.cpp
        refract/src/host/n3ds/touch_dialog.cpp
        refract/src/host/n3ds/artwork.cpp)
    target_include_directories(refract_touch_tests PRIVATE include refract/src)
    target_compile_options(refract_touch_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME refract_touch_tests COMMAND refract_touch_tests)

    add_executable(refract_atrac_tests tests/refract_atrac_tests.cpp)
    target_include_directories(refract_atrac_tests PRIVATE
        include
        refract/src)
    target_compile_options(refract_atrac_tests PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    target_link_libraries(refract_atrac_tests PRIVATE refract_atrac_test)
    add_test(NAME refract_atrac_tests COMMAND refract_atrac_tests)

    add_executable(refract_ge_tests
        tests/refract_ge_tests.cpp
        refract/src/runtime.cpp
        refract/src/utility_data.cpp
        refract/src/stubs/mpeg/media_engine.cpp)
    target_include_directories(refract_ge_tests PRIVATE
        include
        refract/include
        refract/include/pspsdk
        refract/src)
    target_compile_options(refract_ge_tests PRIVATE
        -Wall -Wextra -Wpedantic)
    target_link_libraries(refract_ge_tests PRIVATE refract_atrac_test)
    if(REFRACT_USE_FFMPEG)
        target_include_directories(refract_ge_tests PRIVATE
            ${REFRACT_FFMPEG_INCLUDE_DIR})
        target_compile_definitions(refract_ge_tests PRIVATE
            REFRACT_HAS_FFMPEG=1)
        target_link_libraries(refract_ge_tests PRIVATE
            ${REFRACT_FFMPEG_LIBRARIES})
    endif()
    add_test(NAME refract_ge_tests COMMAND refract_ge_tests)

    add_executable(refract_mpeg_tests
        tests/refract_mpeg_tests.cpp
        refract/src/stubs/mpeg/media_engine.cpp)
    target_include_directories(refract_mpeg_tests PRIVATE
        include
        refract/src)
    target_compile_options(refract_mpeg_tests PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    target_link_libraries(refract_mpeg_tests PRIVATE refract_atrac_test)
    if(REFRACT_USE_FFMPEG)
        target_include_directories(refract_mpeg_tests PRIVATE
            ${REFRACT_FFMPEG_INCLUDE_DIR})
        target_compile_definitions(refract_mpeg_tests PRIVATE
            REFRACT_HAS_FFMPEG=1)
        target_link_libraries(refract_mpeg_tests PRIVATE
            ${REFRACT_FFMPEG_LIBRARIES})
    endif()
    add_test(NAME refract_mpeg_tests COMMAND refract_mpeg_tests)

    if(APPLE)
        enable_language(OBJCXX)
        add_executable(refract_frontend_tests tests/refract_frontend_tests.mm)
        target_include_directories(refract_frontend_tests PRIVATE
            include
            refract/include
            refract/include/pspsdk
            refract/src)
        target_compile_features(refract_frontend_tests PRIVATE cxx_std_20)
        target_compile_options(refract_frontend_tests PRIVATE
            -Wall -Wextra -Wpedantic -fobjc-arc)
        target_link_libraries(refract_frontend_tests PRIVATE
            "-framework AppKit"
            "-framework GameController"
            "-framework Metal"
            "-framework MetalKit")
        add_test(NAME refract_frontend_tests COMMAND refract_frontend_tests)
    endif()

    option(REFRACT_DESKTOP_DIALOGS "Build Qt system dialogs for desktop targets" ON)
    if(REFRACT_DESKTOP_DIALOGS)
        find_package(Qt6 6.5 COMPONENTS Widgets HINTS "/opt/homebrew/opt/qtbase")
        if(Qt6_FOUND)
            add_executable(refract_dialog_tests
                tests/refract_dialog_tests.cpp
                refract/src/host/desktop_dialogs.cpp)
            target_include_directories(refract_dialog_tests PRIVATE
                include
                refract/src)
            target_compile_features(refract_dialog_tests PRIVATE cxx_std_20)
            target_compile_options(refract_dialog_tests PRIVATE
                -Wall -Wextra -Wpedantic -Werror)
            get_filename_component(REFRACT_QT_PREFIX "${Qt6_DIR}/../../.." ABSOLUTE)
            target_compile_definitions(refract_dialog_tests PRIVATE
                "REFRACT_QT_PLATFORM_PLUGIN_PATH=\"${REFRACT_QT_PREFIX}/share/qt/plugins/platforms\"")
            target_link_libraries(refract_dialog_tests PRIVATE Qt6::Widgets)
            add_test(NAME refract_dialog_tests COMMAND refract_dialog_tests)
        endif()
    endif()

    find_package(Python3 3.8 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME n3ds_tools COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/n3ds_tools.py)
    endif()

    find_program(PSP_GCC psp-gcc HINTS "$ENV{PSPDEV}/bin")
    find_program(PSP_LD psp-ld HINTS "$ENV{PSPDEV}/bin")
    find_program(PSP_GXX psp-g++ HINTS "$ENV{PSPDEV}/bin")
    if(PSP_GCC AND PSP_LD AND PSP_GXX)
        if(TARGET refract_native)
            add_test(NAME native_arm64 COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/native.sh
                $<TARGET_FILE:psprism> ${PSP_GCC} ${PSP_LD} ${CMAKE_CURRENT_SOURCE_DIR})
            add_test(NAME native_vector COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/native_vector.sh
                $<TARGET_FILE:psprism> ${PSP_GCC} ${PSP_LD} ${CMAKE_CURRENT_SOURCE_DIR})
            set_tests_properties(native_arm64 native_vector PROPERTIES TIMEOUT 60)
            if(EXISTS "$ENV{DEVKITARM}/bin/arm-none-eabi-g++" AND
               EXISTS "$ENV{DEVKITPRO}/tools/bin/3dsxtool" AND
               EXISTS "$ENV{DEVKITPRO}/libctru/lib/libcitro3d.a")
                add_test(NAME native_n3ds COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/n3ds.sh
                    $<TARGET_FILE:psprism> ${PSP_GCC} ${PSP_LD} ${CMAKE_CURRENT_SOURCE_DIR})
                set_tests_properties(native_n3ds PROPERTIES TIMEOUT 90)
            endif()
        endif()
        add_test(
            NAME psp_cpp_psp_roundtrip
            COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/roundtrip.sh
                    $<TARGET_FILE:psprism>
                    ${PSP_GCC}
                    ${PSP_LD}
                    ${PSP_GXX}
                    ${CMAKE_CXX_COMPILER}
                    ${CMAKE_CURRENT_SOURCE_DIR}
        )
        if(TARGET refract_native)
            set_tests_properties(native_vector psp_cpp_psp_roundtrip PROPERTIES RESOURCE_LOCK ppsspp)
        endif()
    endif()

    add_executable(hash_tests tests/hash_tests.cpp src/hash.cpp)
    target_include_directories(hash_tests PRIVATE src)
    target_compile_options(hash_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME hash_tests COMMAND hash_tests)
endif()
