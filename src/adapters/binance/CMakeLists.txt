# protocol: Binance JSON and the transport-free feed logic (FeedCore). Always built:
# the browser engine drives it too.
# live: the native TLS/WebSocket driver around FeedCore (Boost.Beast, OpenSSL), opt-in.
add_subdirectory(protocol)
if(TICKFORGE_ENABLE_LIVE)
    add_subdirectory(live)
endif()
