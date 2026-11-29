#include <tickforge/adapters/binance/capture.hpp>
#include <tickforge/adapters/binance/live_feed.hpp>
#include <tickforge/adapters/binance/binance_protocol.hpp>
#include <tickforge/core/book_tracker.hpp>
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
#include <deque>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <limits>
#include <stdexcept>
#include <type_traits>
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
constexpr auto rest_host = "data-api.binance.vision";
constexpr auto stream_host = "data-stream.binance.vision";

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
        configure_tls(stream_, rest_host);
        request_ = {http::verb::get, std::move(target), 11};
        request_.set(http::field::host, rest_host);
        request_.set(http::field::user_agent, std::format("tickforge/{}", version()));
        response_.body_limit(4 * 1024 * 1024);
    }
    void start()
    {
        resolver_.async_resolve(rest_host, "443", [self = shared_from_this()](Error ec, tcp::resolver::results_type endpoints) {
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
        configure_tls(stream_.next_layer(), stream_host);
        stream_.read_message_max(2 * 1024 * 1024);
    }
    void start()
    {
        resolver_.async_resolve(stream_host, "443", [self = shared_from_this()](Error ec, tcp::resolver::results_type endpoints) {
            if (ec) return self->finish(ec);
            beast::get_lowest_layer(self->stream_).expires_after(std::chrono::seconds(10));
            beast::get_lowest_layer(self->stream_).async_connect(endpoints, [self](Error error, const tcp::endpoint&) {
                if (error) return self->finish(error);
                self->stream_.next_layer().async_handshake(ssl::stream_base::client, [self](Error error) {
                    if (error) return self->finish(error);
                    beast::get_lowest_layer(self->stream_).expires_never();
                    self->stream_.set_option(websocket::stream_base::timeout{
                        std::chrono::seconds(10), std::chrono::seconds(10), true});
                    self->stream_.async_handshake(stream_host, self->target_, [self](Error error) {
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

std::vector<std::string> resolve_symbols(const FeedOptions& options)
{
    const auto raw = options.symbols.empty() ? std::vector<std::string>{options.symbol} : options.symbols;
    if (raw.empty() || raw.size() > 64) throw std::runtime_error("feed requires 1..64 symbols");
    std::vector<std::string> out;
    out.reserve(raw.size());
    for (const auto& s : raw) {
        auto norm = normalize_symbol(s);
        if (std::find(out.begin(), out.end(), norm) != out.end())
            throw std::runtime_error(std::format("duplicate Binance symbol '{}'", norm));
        out.push_back(std::move(norm));
    }
    return out;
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

class Feed : public std::enable_shared_from_this<Feed> {
public:
    using Handler = std::function<void(const MarketEvent&)>;
    using Note = std::function<void(std::string_view)>;
    using OnInstruments = std::function<void(const std::vector<InstrumentSpec>&)>;
    Feed(net::io_context& io, const FeedOptions& options, Handler handler, Note note, OnInstruments on_instruments)
        : io_(io), tls_(ssl::context::tls_client), record_path_(options.record_path),
          symbols_(resolve_symbols(options)), stream_target_(combined_stream_target(symbols_)),
          deadline_(io), watchdog_(io), retry_(io), signals_(io, SIGINT, SIGTERM), seconds_(options.seconds),
          show_book_(options.show_book), handler_(std::move(handler)), note_(std::move(note)),
          on_instruments_(std::move(on_instruments)), trackers_(symbols_.size()),
          ever_synced_(symbols_.size(), false), snapshot_queued_(symbols_.size(), false),
          last_depth_(symbols_.size(), origin_)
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
            rest_host, stream_host, stream_target_, join_symbols(symbols_), seconds_));
        start_metadata_fetch();
    }
    const std::string& failure() const { return failure_; }
    FeedSummary summary() const
    {
        return {ordinal_, trades_, reconnects_,
                rules_.empty() ? btcusdt_legacy_spec() : rules_.front(), rules_};
    }
private:
    template<class Function> void guard(Function function)
    {
        if (stopping_) return;
        try { function(); }
        catch (const std::exception& error) { fail(error.what()); }
    }
    EventTime receive_time()
    {
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - origin_).count();
        const auto received = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        return {0, 0, received, elapsed};
    }
    template<class Data>
    BookResult emit(InstrumentId inst, Data data, std::int64_t exchange = 0, std::optional<EventTime> received = std::nullopt)
    {
        if (ordinal_ == std::numeric_limits<std::int64_t>::max()) throw std::runtime_error("event ordinal overflow");
        auto time = received ? *received : receive_time();
        time.ordinal = ++ordinal_;
        time.exchange_ns = exchange;
        MarketEvent event{time, std::move(data), inst};
        if (recorder_) recorder_->append(event); // Record first, so a storage failure stops processing.
        handler_(event);
        auto& tracker = trackers_.at(inst);
        const auto result = std::visit([&](const auto& value) -> BookResult {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, Trade>) return BookResult::stale;
            else return tracker.apply(value);
        }, event.data);
        if (tracker.view().synchronized()) {
            ever_synced_[inst] = true;
            if (!ever_ready_ && std::all_of(ever_synced_.begin(), ever_synced_.end(), [](bool ok) { return ok; }))
                ever_ready_ = true;
            // Every book is trusted again: the outage is over, so its retry budgets refill.
            // The budgets bound one recovery, not a whole day of ordinary reconnects.
            if (recovering_ && std::all_of(trackers_.begin(), trackers_.end(),
                                           [](const auto& t) { return t.view().synchronized(); })) {
                recovering_ = false;
                retries_ = 0;
                snapshot_requests_ = 0;
            }
        }
        const auto now = Clock::now();
        if (show_book_ && ((result != BookResult::applied && result != BookResult::stale &&
            result != BookResult::awaiting_snapshot && result != BookResult::buffering) || now - last_display_ >= std::chrono::seconds(1))) {
            const auto& spec = rules_.at(inst);
            const auto tag = rules_.size() > 1 ? std::format(" [{}]", spec.symbol) : std::string{};
            write_console(std::format("\nEvent #{}{} | elapsed={} ns | {}\n{}",
                ordinal_, tag, event.time.receive_elapsed_ns, result_text(result), book_text(tracker.view(), spec)));
            if (std::fflush(stdout) != 0) throw std::runtime_error("console flush failed");
            last_display_ = now;
        }
        return result;
    }
    void emit_all_resets(const char* reason)
    {
        for (std::size_t i = 0; i < symbols_.size(); ++i)
            emit(static_cast<InstrumentId>(i), BookReset{reason});
    }
    void request(std::string target, std::function<void(std::string, EventTime)> done)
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
        emit_all_resets("connecting");
        const auto now = Clock::now();
        std::fill(last_depth_.begin(), last_depth_.end(), now);
        const auto generation = generation_;
        socket_ = std::make_shared<StreamSocket>(io_, tls_, stream_target_,
            [self = shared_from_this(), generation](std::string message) {
                if (generation != self->generation_) return;
                const auto received = self->receive_time();
                self->guard([&] {
                    if (is_server_shutdown(message)) return self->reconnect("server_shutdown");
                    auto parsed = parse_stream_message(message, self->rules_);
                    const auto id = parsed.instrument;
                    if (auto* trade = std::get_if<Trade>(&parsed.data)) {
                        // Trades never refresh depth staleness: a quiet market is not a broken feed,
                        // and a live trade stream does not prove that depth updates still arrive.
                        ++self->trades_;
                        self->emit(id, *trade, parsed.exchange_ns, received);
                        return;
                    }
                    self->last_depth_.at(id) = Clock::now();
                    self->emit(id, std::get<BookUpdate>(std::move(parsed.data)), parsed.exchange_ns, received);
                    if (self->trackers_.at(id).needs_snapshot() && !self->snapshot_queued_.at(id)) {
                        self->snapshot_queued_.at(id) = true;
                        self->snapshot_queue_.push_back(id);
                        self->pump_snapshots();
                    }
                });
            }, [self = shared_from_this(), generation](Error ec) {
                if (generation != self->generation_) return;
                self->guard([&] { self->reconnect(std::format("WebSocket: {}", ec.message())); });
            });
        socket_->start();
        watch();
    }
    void pump_snapshots()
    {
        if (request_ || snapshot_queue_.empty()) return;
        const auto id = snapshot_queue_.front();
        snapshot_queue_.pop_front();
        const unsigned max_snapshots = static_cast<unsigned>(12 * symbols_.size());
        if (++snapshot_requests_ > max_snapshots) throw std::runtime_error("snapshot retry budget exhausted");
        const unsigned depth_limit = symbols_.size() == 1 ? 5000U : 1000U;
        if (symbols_.size() == 1)
            note_("Snapshot  | requesting up to 5000 levels per side; stream continues buffering\n");
        else
            note_(std::format("Snapshot  | [{}] requesting up to {} levels per side; stream continues buffering\n",
                              symbols_[id], depth_limit));
        request(std::format("/api/v3/depth?symbol={}&limit={}", symbols_[id], depth_limit),
            [self = shared_from_this(), id](std::string body, EventTime received) {
                self->snapshot_queued_.at(id) = false;
                const auto result = self->emit(id, parse_snapshot(body, self->rules_.at(id)), 0, received);
                if (result == BookResult::invalid) throw std::runtime_error("invalid REST snapshot/book");
                // A gap during bootstrap waits for the next depth message on that symbol before retrying.
                self->pump_snapshots();
            });
    }
    void watch()
    {
        watchdog_.expires_after(std::chrono::seconds(1));
        const auto generation = generation_;
        watchdog_.async_wait([self = shared_from_this(), generation](Error ec) {
            if (ec || generation != self->generation_) return;
            self->guard([&] {
                const auto now = Clock::now();
                const bool stale = std::any_of(self->last_depth_.begin(), self->last_depth_.end(),
                    [&](const Clock::time_point& t) { return now - t > std::chrono::seconds(5); });
                if (stale) self->reconnect("stale_depth");
                else self->watch();
            });
        });
    }
    void cancel_network()
    {
        ++generation_;
        watchdog_.cancel();
        snapshot_queue_.clear();
        std::fill(snapshot_queued_.begin(), snapshot_queued_.end(), false);
        if (request_) { request_->stop(); request_.reset(); }
        if (socket_) { socket_->stop(); socket_.reset(); }
    }
    void reconnect(const std::string& reason)
    {
        cancel_network();
        if (metadata_loaded_) emit_all_resets(reason == "stale_depth" ? "stale_depth" : "disconnect");
        ++reconnects_;
        recovering_ = true;
        if (++retries_ > 5) throw std::runtime_error("reconnect retry budget exhausted");
        const auto delay = std::min(1U << (retries_ - 1), 8U);
        note_(std::format("Reconnect | {} | retry {}/5 in {} seconds\n", reason, retries_, delay));
        retry_.expires_after(std::chrono::seconds(delay));
        retry_.async_wait([self = shared_from_this()](Error ec) {
            if (!ec) self->guard([&] {
                if (!self->metadata_loaded_) self->start_metadata_fetch();
                else self->connect();
            });
        });
    }
    void start_metadata_fetch()
    {
        request(exchange_info_target(symbols_), [self = shared_from_this()](std::string body, EventTime) {
            self->rules_ = parse_instruments(body, self->symbols_);
            self->metadata_loaded_ = true;
            if (self->record_path_ && !self->recorder_)
                self->recorder_.emplace(*self->record_path_, self->rules_);
            if (self->on_instruments_) self->on_instruments_(self->rules_);
            for (const auto& spec : self->rules_) {
                self->note_(std::format("Metadata  | {} | tick={} {} | step={} {} | min notional={} {}\n",
                    spec.symbol,
                    price_text(spec.price_tick_atoms, spec), spec.quote_asset,
                    quantity_text(spec.quantity_step_atoms, spec), spec.base_asset,
                    quote_text(spec.min_notional_quote_atoms, spec), spec.quote_asset));
            }
            self->connect();
        });
    }
    void complete()
    {
        if (!ever_ready_) throw std::runtime_error("stream ended before any synchronized book was established");
        cancel_network();
        deadline_.cancel();
        retry_.cancel();
        signals_.cancel();
        emit_all_resets("shutdown");
        if (recorder_) recorder_->finish();
        stopping_ = true;
        note_(std::format("\nStream complete | {} events ({} trades) | {} reconnects | {}\n",
            ordinal_, trades_, reconnects_, recorder_ ? "recording footer saved" : "not recorded"));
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
    std::vector<std::string> symbols_;
    std::string stream_target_;
    std::optional<SessionRecorder> recorder_;
    net::steady_timer deadline_, watchdog_, retry_;
    net::signal_set signals_;
    unsigned seconds_;
    bool show_book_;
    Handler handler_;
    Note note_;
    OnInstruments on_instruments_;
    std::vector<InstrumentSpec> rules_;
    bool metadata_loaded_ = false;
    std::vector<BookTracker> trackers_;
    std::vector<bool> ever_synced_;
    std::vector<bool> snapshot_queued_;
    std::deque<InstrumentId> snapshot_queue_;
    Clock::time_point origin_ = Clock::now(), last_display_ = origin_;
    std::vector<Clock::time_point> last_depth_;
    std::shared_ptr<HttpsGet> request_;
    std::shared_ptr<StreamSocket> socket_;
    std::int64_t ordinal_ = 0, trades_ = 0;
    // reconnects_ counts the whole run; retries_ and snapshot_requests_ count the current
    // recovery and reset once every book is synchronized again.
    unsigned generation_ = 0, reconnects_ = 0, retries_ = 0, snapshot_requests_ = 0;
    bool recovering_ = true;
    bool stopping_ = false, ever_ready_ = false;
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
