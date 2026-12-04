cmake_minimum_required(VERSION 3.16)
project(usb_amp_control_tests LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(ENABLE_SANITIZERS "Enable ASan and UBSan on supported POSIX compilers" OFF)

if(MSVC)
  add_compile_options(/W4 /WX)
else()
  add_compile_options(-Wall -Wextra -Werror -Wshadow -Wconversion -Wno-sign-conversion)
  if(ENABLE_SANITIZERS AND NOT WIN32)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
  endif()
endif()

add_library(amp_pure_logic STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/hypex_codec.c
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/utf8_sanitize.c
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/web_security.c
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/webhook_http.c
)
target_include_directories(amp_pure_logic PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/../main
)

find_library(MATH_LIBRARY m)
if(MATH_LIBRARY)
  target_link_libraries(amp_pure_logic PUBLIC ${MATH_LIBRARY})
endif()

enable_testing()

function(add_amp_unit_test target_name source_file)
  add_executable(${target_name} ${source_file})
  target_link_libraries(${target_name} PRIVATE amp_pure_logic)
  add_test(NAME ${target_name} COMMAND ${target_name})
endfunction()

add_amp_unit_test(test_hypex_codec test_hypex_codec.c)
add_amp_unit_test(test_blind_test_math test_blind_test_math.c)
add_amp_unit_test(test_utf8_and_security test_utf8_and_security.c)
add_amp_unit_test(test_power_logic test_power_logic.c)
add_amp_unit_test(test_webhook_http test_webhook_http.c)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(Threads REQUIRED)
  add_executable(test_webhook_client test_webhook_client.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../main/webhook_client.c)
  target_link_libraries(test_webhook_client PRIVATE amp_pure_logic Threads::Threads)
  add_test(NAME test_webhook_client COMMAND test_webhook_client)
endif()
