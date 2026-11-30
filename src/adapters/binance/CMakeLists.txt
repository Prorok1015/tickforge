# protocol: Binance JSON and the transport-free feed logic (FeedCore).
# live: the native TLS/WebSocket driver around FeedCore (Boost.Beast, OpenSSL).
add_subdirectory(protocol)
add_subdirectory(live)
