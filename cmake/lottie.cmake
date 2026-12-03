enable_language(CXX)

FetchContent_Declare(thorvg
  URL https://github.com/thorvg/thorvg/archive/refs/tags/v1.1.4.tar.gz
  URL_HASH
    SHA256=efd8162187992d2ab33851a6da1668f05e2b5e725b307b344d2c1bdff44d7b0d
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(thorvg)

# thorvg as its meson build makes it with the cpu engine, the lottie loader
# and the c api alone. its threads stay off, civue's workers draw.
set(thorvg ${thorvg_SOURCE_DIR}/src)
set(thorvg_dirs
  ${thorvg}/common
  ${thorvg}/renderer
  ${thorvg}/renderer/cpu_engine
  ${thorvg}/modules
  ${thorvg}/modules/raw
  ${thorvg}/modules/lottie
  ${thorvg}/bindings/capi)
set(thorvg_sources "")
foreach(dir ${thorvg_dirs})
  file(GLOB sources CONFIGURE_DEPENDS ${dir}/*.cpp)
  list(APPEND thorvg_sources ${sources})
endforeach()

set(thorvg_config "#define THORVG_VERSION_STRING \"1.1.4\"
#define THORVG_THREAD_SUPPORT 1
#define THORVG_CPU_ENGINE_SUPPORT 1
#define THORVG_LOTTIE_LOADER_SUPPORT 1
#define THORVG_CAPI_BINDING_SUPPORT 1
")
# avx2 is not on every x86 processor, neon is on every arm64 one.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)")
  string(APPEND thorvg_config "#define THORVG_NEON_SUPPORT 1\n")
endif()
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/thorvg/config.h
  CONTENT "${thorvg_config}")

add_library(quarrel_thorvg STATIC ${thorvg_sources})
target_include_directories(quarrel_thorvg
  PUBLIC ${thorvg}/bindings/capi
  PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/thorvg ${thorvg_SOURCE_DIR}/inc
    ${thorvg_dirs})
target_compile_definitions(quarrel_thorvg PUBLIC TVG_STATIC)
target_compile_options(quarrel_thorvg PRIVATE
  -fno-exceptions -fno-rtti -fno-math-errno -w)
set_target_properties(quarrel_thorvg PROPERTIES CXX_VISIBILITY_PRESET hidden)
