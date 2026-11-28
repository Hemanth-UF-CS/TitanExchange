add_library(titan_options INTERFACE)
target_include_directories(titan_options INTERFACE ${PROJECT_SOURCE_DIR}/include)
target_compile_options(titan_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Wnon-virtual-dtor
  -Wold-style-cast -Woverloaded-virtual
  $<$<BOOL:${TITAN_WERROR}>:-Werror>)

if(TITAN_NATIVE)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    target_compile_options(titan_options INTERFACE -mcpu=native)
  else()
    target_compile_options(titan_options INTERFACE -march=native)
  endif()
endif()

if(TITAN_SANITIZE)
  target_compile_options(titan_options INTERFACE
    -fsanitize=${TITAN_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
  target_link_options(titan_options INTERFACE -fsanitize=${TITAN_SANITIZE})
endif()

if(TITAN_LIBFUZZER)
  # The code under test needs coverage instrumentation too, not only the fuzz target.
  target_compile_options(titan_options INTERFACE -fsanitize=fuzzer-no-link)
endif()
