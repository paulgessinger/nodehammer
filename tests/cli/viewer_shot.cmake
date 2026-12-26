set(output "${CMAKE_CURRENT_BINARY_DIR}/viewer-shot-smoke.png")
file(REMOVE "${output}")
execute_process(COMMAND "${VIEWER}" viewer shot --event-demo
    --shot-width 320 --shot-height 240 --supersample 1 -o "${output}"
    RESULT_VARIABLE status TIMEOUT 25)
if(NOT status STREQUAL "0")
    message(FATAL_ERROR "viewer shot failed: ${status}")
endif()

# PNG signature, IHDR length and type, then big-endian width and height.
file(READ "${output}" header LIMIT 24 HEX)
if(NOT header STREQUAL "89504e470d0a1a0a0000000d4948445200000140000000f0")
    message(FATAL_ERROR "Expected a 320x240 PNG at ${output}")
endif()
