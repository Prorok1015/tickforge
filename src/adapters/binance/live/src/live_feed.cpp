#include <tickforge/adapters/binance/capture.hpp>
#include <tickforge/adapters/binance/live_feed.hpp>
#include <tickforge/adapters/binance/feed_core.hpp>
#include <tickforge/console/console.hpp>
#include <tickforge/core/recorder.hpp>
#include <tickforge/core/version.hpp>

#include <utility>
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#endif
#include <chrono>
#include <cstdlib>
#include <algorithm>
#include <csignal>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace tickforge::adapters::binance {
namespace {
namespace net = boost::asio;
namespace ssl = net::ssl;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = net::ip::tcp;
using Error = boost::system::error_code;
using Clock = std::chrono::steady_clock;
// Null-terminated for OpenSSL SNI and host verification.
const char* const rest_name = rest_host.data();
const char* const stream_name = stream_host.data();

void configure_tls(ssl::stream<beast::tcp_stream>& stream, const char* host)
{
    if (!SSL_set_tlsext_host_name(stream.native_handle(), host))
        throw std::runtime_error("TLS SNI configuration failed");
    stream.set_verify_mode(ssl::verify_peer);
    stream.set_verify_callback(ssl::host_name_verification(host));
}

class HttpsGet : public std::enable_shared_from_this<HttpsGet> {
public:
    using Done = std::function<void(Error, unsigned, std::string, std::string)>;
    HttpsGet(net::io_context& io, ssl::context& tls, std::string target, Done done)
        : resolver_(io), stream_(io, tls), done_(std::move(done))
    {
        configure_tls(stream_, rest_name);
        request_ = {http::verb::get, std::move(target), 11};
        request_.set(http::field::host, rest_name);
        request_.set(http::field::user_agent, std::format("tickforge/{}", version()));
        response_.body_limit(4 * 1024 * 1024);
    }
    void start()
    {
        resolver_.async_resolve(rest_name, "443", [self = shared_from_this()](Error ec, tcp::resolver::results_type endpoints) {
            if (ec) return self->finish(ec);
            beast::get_lowest_layer(self->stream_).expires_after(std::chrono::seconds(10));
            beast::get_lowest_layer(self->stream_).async_connect(endpoints,
                [self](Error error, const tcp::endpoint&) {
                    if (error) return self->finish(error);
                    self->stream_.async_handshake(ssl::stream_base::client, [self](Error error) {
                        if (error) return self->finish(error);
                        http::async_write(self->stream_, self->request_, [self](Error error, std::size_t) {
                            if (error) return self->finish(error);
                            http::async_read(self->stream_, self->buffer_, self->response_,
                                [self](Error error, std::size_t) { self->finish(error); });
                        });
                    });
                });
        });
    }
    void stop()
    {
        resolver_.cancel();
        Error ignored;
        beast::get_lowest_layer(stream_).socket().close(ignored);
    }
private:
    void finish(Error ec)
    {
        auto done = std::move(done_);
        stop();
        if (done) {
            auto& response = response_.get();
            done(ec, response.result_int(), std::move(response.body()),
                std::string(response[http::field::retry_after]));
        }
    }
    tcp::resolver resolver_;
    ssl::stream<beast::tcp_stream> stream_;
    beast::flat_buffer buffer_;
    http::request<http::empty_body> request_;
    http::response_parser<http::string_body> response_;
    Done done_;
};

class StreamSocket : public std::enable_shared_from_this<StreamSocket> {
public:
    using Message = std::function<void(std::string)>;
    StreamSocket(net::io_context& io, ssl::context& tls, std::string target, Message message,
                 std::function<void(Error)> done)
        : resolver_(io), stream_(io, tls), target_(std::move(target)), message_(std::move(message)),
          done_(std::move(done))
    {
        configure_tls(stream_.next_layer(), stream_name);
        stream_.read_message_max(2 * 1024 * 1024);
    }
    void start()
    {
        resolver_.async_resolve(stream_name, "443", [self = shared_from_this()](Error ec, tcp::resolver::results_type endpoints) {
            if (ec) return self->finish(ec);
            beast::get_lowest_layer(self->stream_).expires_after(std::chrono::seconds(10));
            beast::get_lowest_layer(self->stream_).async_connect(endpoints, [self](Error error, const tcp::endpoint&) {
                if (error) return self->finish(error);
                self->stream_.next_layer().async_handshake(ssl::stream_base::client, [self](Error error) {
                    if (error) return self->finish(error);
                    beast::get_lowest_layer(self->stream_).expires_never();
                    self->stream_.set_option(websocket::stream_base::timeout{
                        std::chrono::seconds(10), std::chrono::seconds(10), true});
                    self->stream_.async_handshake(stream_name, self->target_, [self](Error error) {
                        if (error) return self->finish(error);
                        self->read();
                    });
                });
            });
        });
    }
    void stop()
    {
        resolver_.cancel();
        Error ignored;
        beast::get_lowest_layer(stream_).socket().close(ignored);
    }
private:
    void read()
    {
        stream_.async_read(buffer_, [self = shared_from_this()](Error ec, std::size_t) {
            if (ec) return self->finish(ec);
            auto message = beast::buffers_to_string(self->buffer_.data());
            self->buffer_.consume(self->buffer_.size());
            if (self->message_) self->message_(std::move(message));
            if (self->stream_.is_open()) self->read();
        });
    }
    void finish(Error ec)
    {
        auto done = std::move(done_);
        message_ = {};
        stop();
        if (done) done(ec);
    }
    tcp::resolver resolver_;
    websocket::stream<ssl::stream<beast::tcp_stream>> stream_;
    beast::flat_buffer buffer_;
    std::string target_;
    Message message_;
    std::function<void(Error)> done_;
};

std::vector<std::string> requested_symbols(const FeedOptions& options)
{
    return options.symbols.empty() ? std::vector<std::string>{options.symbol} : options.symbols;
}

std::string join_symbols(const std::vector<std::string>& symbols)
{
    std::string out;
    for (std::size_t i = 0; i < symbols.size(); ++i) {
        if (i != 0) out += ", ";
        out += symbols[i];
    }
    return out;
}

// The native driver around FeedCore: TLS requests and the WebSocket, the clocks, the
// watchdog, retry and deadline timers, signals, the recording file, and the book display.
// Every feed decision (event numbering, books, snapshots, staleness, retry budgets) is
// FeedCore's, shared with the browser driver.
class Feed : public std::enable_shared_from_this<Feed> {
public:
    using Handler = std::function<void(const MarketEvent&)>;
    using Note = std::function<void(std::string_view)>;
    using OnInstruments = std::function<void(const std::vector<InstrumentSpec>&)>;
    Feed(net::io_context& io, const FeedOptions& options, Handler handler, Note note, OnInstruments on_instruments)
        : io_(io), tls_(ssl::context::tls_client), record_path_(options.record_path),
          deadline_(io), watchdog_(io), retry_(io), signals_(io, SIGINT, SIGTERM), seconds_(options.seconds),
          show_book_(options.show_book), handler_(std::move(handler)), note_(std::move(note)),
          on_instruments_(std::move(on_instruments)),
          core_(requested_symbols(options), FeedCore::Output{
              [this](const std::vector<InstrumentSpec>& specs) { instruments(specs); },
              [this](const MarketEvent& event) { event_out(event); },
              [this](const MarketEvent& event, BookResult result, const OrderBook& book) { show(event, result, book); },
              [this](std::string_view text) { note_(text); }})
    {
        if (record_path_ && std::filesystem::exists(*record_path_))
            throw std::runtime_error(std::format("cannot create new recording '{}': File exists", *record_path_));
        tls_.set_default_verify_paths();
#ifdef _WIN32
        if (HCERTSTORE sys_store = CertOpenSystemStoreW(0, L"ROOT")) {
            if (X509_STORE* x509_store = SSL_CTX_get_cert_store(tls_.native_handle())) {
                PCCERT_CONTEXT ctx = nullptr;
                while ((ctx = CertEnumCertificatesInStore(sys_store, ctx)) != nullptr) {
                    const unsigned char* bytes = ctx->pbCertEncoded;
                    if (X509* x509 = d2i_X509(nullptr, &bytes, static_cast<long>(ctx->cbCertEncoded))) {
                        X509_STORE_add_cert(x509_store, x509);
                        X509_free(x509);
                    }
                }
            }
            CertCloseStore(sys_store, 0);
        }
#elif defined(__APPLE__)
        if (!std::getenv("SSL_CERT_FILE") && std::filesystem::exists("/etc/ssl/cert.pem")) {
            Error cert_ec;
            tls_.load_verify_file("/etc/ssl/cert.pem", cert_ec);
        }
#endif
        tls_.set_options(ssl::context::no_sslv2 | ssl::context::no_sslv3 | ssl::context::no_tlsv1 | ssl::context::no_tlsv1_1);
    }
    void start()
    {
        signals_.async_wait([self = shared_from_this()](Error ec, int) {
            if (!ec) self->guard([&] { self->complete(); });
        });
        deadline_.expires_after(std::chrono::seconds(seconds_));
        deadline_.async_wait([self = shared_from_this()](Error ec) {
            if (!ec) self->guard([&] { self->complete(); });
        });
        note_(std::format(
            "tickforge | Public Binance depth and trade stream\n"
            "REST      | https://{}\nWebSocket | wss://{}{}\n"
            "Mode      | SIMULATION ONLY | {} | no keys or orders\n"
            "Duration  | {} seconds including connection/synchronization\n",
            rest_host, stream_host, core_.stream_target(), join_symbols(core_.symbols()), seconds_));
        start_metadata_fetch();
    }
    const std::string& failure() const { return failure_; }
    FeedSummary summary() const
    {
        const auto& instruments = core_.instruments();
        return {core_.events(), core_.trades(), core_.reconnects(),
                instruments.empty() ? btcusdt_legacy_spec() : instruments.front(), instruments};
    }
private:
    template<class Function> void guard(Function function)
    {
        if (stopping_) return;
        try { function(); }
        catch (const std::exception& error) { fail(error.what()); }
    }
    ReceiveTime receive_time() const
    {
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - origin_).count();
        const auto wall = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        return {wall, elapsed};
    }
    void instruments(const std::vector<InstrumentSpec>& specs)
    {
        if (record_path_ && !recorder_) recorder_.emplace(*record_path_, specs);
        if (on_instruments_) on_instruments_(specs);
    }
    void event_out(const MarketEvent& event)
    {
        if (recorder_) recorder_->append(event); // Record first, so a storage failure stops processing.
        handler_(event);
    }
    void show(const MarketEvent& event, BookResult result, const OrderBook& book)
    {
        if (!show_book_) return;
        const auto now = Clock::now();
        const bool routine = result == BookResult::applied || result == BookResult::stale ||
                             result == BookResult::awaiting_snapshot || result == BookResult::buffering;
        if (routine && now - last_display_ < std::chrono::seconds(1)) return;
        const auto& specs = core_.instruments();
        const auto& spec = specs.at(event.instrument);
        const auto tag = specs.size() > 1 ? std::format(" [{}]", spec.symbol) : std::string{};
        write_console(std::format("\nEvent #{}{} | elapsed={} ns | {}\n{}",
            event.time.ordinal, tag, event.time.receive_elapsed_ns, result_text(result), book_text(book, spec)));
        if (std::fflush(stdout) != 0) throw std::runtime_error("console flush failed");
        last_display_ = now;
    }
    void request(std::string target, std::function<void(std::string, ReceiveTime)> done)
    {
        const auto generation = generation_;
        request_ = std::make_shared<HttpsGet>(io_, tls_, std::move(target),
            [self = shared_from_this(), generation, done = std::move(done)](Error ec, unsigned status, std::string body, std::string retry_after) {
                if (generation != self->generation_) return;
                const auto received = self->receive_time();
                self->guard([&] {
                    self->request_.reset();
                    if (ec) return self->reconnect(std::format("REST transport: {}", ec.message()));
                    if (status != 200) {
                        // Rate-limit/regional/permission errors are never retried blindly.
                        throw std::runtime_error(std::format("REST HTTP {}; Retry-After='{}'; {}",
                            status, retry_after, body.substr(0, 300)));
                    }
                    done(std::move(body), received);
                });
            });
        request_->start();
    }
    void connect()
    {
        core_.connecting(receive_time());
        const auto generation = generation_;
        socket_ = std::make_shared<StreamSocket>(io_, tls_, core_.stream_target(),
            [self = shared_from_this(), generation](std::string message) {
                if (generation != self->generation_) return;
                const auto received = self->receive_time();
                self->guard([&] {
                    if (self->core_.message(message, received) == FeedCore::Delivery::server_shutdown)
                        return self->reconnect("server_shutdown");
                    self->fetch_snapshot();
                });
            }, [self = shared_from_this(), generation](Error ec) {
                if (generation != self->generation_) return;
                self->guard([&] { self->reconnect(std::format("WebSocket: {}", ec.message())); });
            });
        socket_->start();
        watch();
    }
    // One REST snapshot at a time while the stream keeps buffering.
    void fetch_snapshot()
    {
        if (request_) return;
        const auto next = core_.next_snapshot();
        if (!next) return;
        request(next->target, [self = shared_from_this(), id = next->instrument](std::string body, ReceiveTime received) {
            self->core_.snapshot(id, body, received);
            self->fetch_snapshot();
        });
    }
    void watch()
    {
        watchdog_.expires_after(std::chrono::seconds(1));
        const auto generation = generation_;
        watchdog_.async_wait([self = shared_from_this(), generation](Error ec) {
            if (ec || generation != self->generation_) return;
            self->guard([&] {
                if (self->core_.stale(self->receive_time().elapsed_ns)) self->reconnect("stale_depth");
                else self->watch();
            });
        });
    }
    void cancel_network()
    {
        ++generation_;
        watchdog_.cancel();
        if (request_) { request_->stop(); request_.reset(); }
        if (socket_) { socket_->stop(); socket_.reset(); }
    }
    void reconnect(const std::string& reason)
    {
        cancel_network();
        const auto delay = core_.disconnected(reason, receive_time());
        retry_.expires_after(std::chrono::seconds(delay));
        retry_.async_wait([self = shared_from_this()](Error ec) {
            if (!ec) self->guard([&] {
                if (!self->core_.has_metadata()) self->start_metadata_fetch();
                else self->connect();
            });
        });
    }
    void start_metadata_fetch()
    {
        request(core_.metadata_target(), [self = shared_from_this()](std::string body, ReceiveTime) {
            self->core_.metadata(body);
            self->connect();
        });
    }
    void complete()
    {
        cancel_network();
        deadline_.cancel();
        retry_.cancel();
        signals_.cancel();
        core_.finish(receive_time());
        if (recorder_) recorder_->finish();
        stopping_ = true;
        note_(std::format("\nStream complete | {} events ({} trades) | {} reconnects | {}\n",
            core_.events(), core_.trades(), core_.reconnects(), recorder_ ? "recording footer saved" : "not recorded"));
    }
    void fail(std::string message)
    {
        failure_ = std::move(message);
        stopping_ = true;
        cancel_network();
        deadline_.cancel();
        retry_.cancel();
        signals_.cancel();
        // No footer: replay will explicitly reject this incomplete recording.
    }
    net::io_context& io_;
    ssl::context tls_;
    std::optional<std::string> record_path_;
    std::optional<SessionRecorder> recorder_;
    net::steady_timer deadline_, watchdog_, retry_;
    net::signal_set signals_;
    unsigned seconds_;
    bool show_book_;
    Handler handler_;
    Note note_;
    OnInstruments on_instruments_;
    FeedCore core_;
    Clock::time_point origin_ = Clock::now(), last_display_ = origin_;
    std::shared_ptr<HttpsGet> request_;
    std::shared_ptr<StreamSocket> socket_;
    unsigned generation_ = 0;
    bool stopping_ = false;
    std::string failure_;
};
} // namespace

FeedSummary run_multi_feed(const FeedOptions& options, const std::function<void(const MarketEvent&)>& on_event,
                           const std::function<void(std::string_view)>& on_note,
                           const std::function<void(const std::vector<InstrumentSpec>&)>& on_instruments)
{
    if (options.seconds == 0) throw std::runtime_error("stream duration must be positive");
    net::io_context io;
    auto feed = std::make_shared<Feed>(io, options, on_event, on_note, on_instruments);
    feed->start();
    io.run();
    if (!feed->failure().empty()) throw std::runtime_error(feed->failure());
    return feed->summary();
}

FeedSummary run_feed(const FeedOptions& options, const std::function<void(const MarketEvent&)>& on_event,
                     const std::function<void(std::string_view)>& on_note,
                     const std::function<void(const InstrumentSpec&)>& on_instrument)
{
    return run_multi_feed(options, on_event, on_note,
        [&](const std::vector<InstrumentSpec>& specs) {
            if (on_instrument && !specs.empty()) on_instrument(specs.front());
        });
}

void capture(const std::string& path, unsigned seconds, std::string_view symbol)
{
    capture(path, seconds, std::vector<std::string>{std::string(symbol)});
}

void capture(const std::string& path, unsigned seconds, const std::vector<std::string>& symbols)
{
    if (seconds == 0 || seconds > 3600) throw std::runtime_error("capture duration must be 1..3600 seconds");
    FeedOptions opts{seconds, path, true};
    opts.symbols = symbols;
    run_multi_feed(opts, [](const MarketEvent&) {}, [](std::string_view text) { write_console(text); });
    if (std::fflush(stdout) != 0) throw std::runtime_error("console flush failed");
}
} // namespace tickforge::adapters::binance
