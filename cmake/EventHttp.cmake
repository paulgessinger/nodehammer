# Keep cpp-httplib's inline send() definition identical in the client, the
# server and their tests. A disconnect must not raise SIGPIPE in a framework
# job. Use a per-send flag without changing the host's signal handlers.
add_library(nodehammer_event_http INTERFACE IMPORTED)
target_link_libraries(nodehammer_event_http INTERFACE httplib::httplib)
target_compile_definitions(nodehammer_event_http INTERFACE
    "$<$<PLATFORM_ID:Darwin,Linux,FreeBSD>:CPPHTTPLIB_SEND_FLAGS=MSG_NOSIGNAL>")
