cmake_minimum_required(VERSION 3.22)
project(BatchDaddyDesktop VERSION 0.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    add_compile_options(/utf-8)
    add_compile_definitions(NOMINMAX)
endif()

option(BD_ENABLE_VULKAN "Build llama.cpp with Vulkan GPU backend" ON)
option(BD_ENABLE_CUDA "Build llama.cpp with CUDA backend (requires CUDA toolkit)" OFF)
set(LLAMA_CPP_DIR "" CACHE PATH "Path to llama.cpp source tree (v1.2.0+)")
if(NOT EXISTS "${LLAMA_CPP_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set -DLLAMA_CPP_DIR=/path/to/llama.cpp")
endif()

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Pdf Network)
find_package(Vulkan QUIET)
find_package(Threads REQUIRED)

# ---- llama.cpp (static, GPU-enabled) ----
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_COMMON ON CACHE BOOL "" FORCE)
set(LLAMA_BUILD_MTMD ON CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_APP OFF CACHE BOOL "" FORCE)
set(LLAMA_OPENSSL OFF CACHE BOOL "" FORCE)
set(LLAMA_SUBPROCESS OFF CACHE BOOL "" FORCE)
set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
set(GGML_LLAMAFILE OFF CACHE BOOL "" FORCE)
set(GGML_BACKEND_DL OFF CACHE BOOL "" FORCE)
set(GGML_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GGML_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
if(BD_ENABLE_VULKAN)
    set(GGML_VULKAN ON CACHE BOOL "" FORCE)
    set(GGML_VULKAN_SHADERS_GEN_TOOLCHAIN OFF CACHE BOOL "" FORCE)
else()
    set(GGML_VULKAN OFF CACHE BOOL "" FORCE)
endif()
if(BD_ENABLE_CUDA)
    set(GGML_CUDA ON CACHE BOOL "" FORCE)
else()
    set(GGML_CUDA OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory("${LLAMA_CPP_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/llama.cpp" EXCLUDE_FROM_ALL)

add_library(bdcore STATIC
    src/core/crypto.cpp
    src/core/config.cpp
    src/core/api_client.cpp
    src/core/device_info.cpp
    src/core/model_manager.cpp
    src/core/ocr.cpp
    src/core/qwen_engine.cpp
    src/core/chat_plan.cpp
    src/core/worker.cpp
)
target_include_directories(bdcore PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    "${LLAMA_CPP_DIR}/include"
    "${LLAMA_CPP_DIR}/common"
    "${LLAMA_CPP_DIR}/ggml/include"
    "${LLAMA_CPP_DIR}/tools/mtmd"
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)
target_compile_definitions(bdcore PUBLIC
    BD_APP_VERSION="${PROJECT_VERSION}"
    $<$<BOOL:${BD_ENABLE_VULKAN}>:BD_HAVE_VULKAN=1>
    $<$<BOOL:${BD_ENABLE_CUDA}>:BD_HAVE_CUDA=1>
)
target_link_libraries(bdcore PUBLIC
    Qt6::Core Qt6::Gui Qt6::Pdf Qt6::Network
    mtmd llama-common llama ggml
    Threads::Threads
)
if(Vulkan_FOUND AND BD_ENABLE_VULKAN)
    target_link_libraries(bdcore PUBLIC Vulkan::Vulkan)
endif()

add_executable(batchdaddy-desktop
    src/main.cpp
    src/ui/main_window.cpp
    src/ui/chat_tab.cpp
    src/ui/market_tab.cpp
)
target_link_libraries(batchdaddy-desktop PRIVATE bdcore Qt6::Widgets)

add_executable(batchdaddy-cli src/cli_main.cpp)
target_link_libraries(batchdaddy-cli PRIVATE bdcore)

install(TARGETS batchdaddy-desktop batchdaddy-cli RUNTIME DESTINATION bin)
