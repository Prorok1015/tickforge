#include "cli.hpp"
#include "commands.hpp"
#include <tickforge/console/console.hpp>
#include <tickforge/core/version.hpp>

#include <charconv>
#include <cstdio>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace tickforge::app {
namespace {
void usage(std::string_view program, std::FILE* stream = stdout)
{
    write_console(std::format(
        "Usage     | {} replay SESSION\n"
        "Paper     | {} paper SESSION --config FILE.toml [--set KEY=VALUE]... [--report PREFIX] [--report-json FILE]\n"
        "          |   [--state FILE] [--summary-only | --tui]\n"
        "Strategy  | {} strategy SESSION --config FILE.toml [--set KEY=VALUE]... [--report PREFIX] [--report-json FILE]\n"
        "          |   [--state FILE] [--summary-only | --tui]\n"
        "Overrides | --set strategy.stop_loss=0.3% replaces one config value (repeatable)\n"
        "Reports   | PREFIX-orders.csv, -fills.csv, -summary.csv (new files only)\n"
        "Capture   | {} capture NEW_SESSION [SECONDS] [--symbol SYMBOL[,SYMBOL...]] (requires live-enabled build)\n"
        "Live      | {} live --config FILE.toml [--symbol SYMBOL[,SYMBOL...]] [--set KEY=VALUE]... [--duration SECONDS] [--record NEW_SESSION]\n"
        "          |   [--report PREFIX] [--state FILE] [--plain] (forward paper trading on the public feed; live-enabled build)\n"
        "Optimize  | {} optimize --config FILE.toml --search SEARCH.toml --train SESSION... [--test SESSION...]\n"
        "          |   [--set KEY=VALUE]... [--threads N] [--report PREFIX] (offline parameter search)\n"
        "Compare   | {} compare --config FILE.toml --assumptions FILE.toml --session SESSION...\n"
        "          |   [--set KEY=VALUE]... [--threads N] [--report PREFIX] (scenario comparison)\n"
        "Version   | {} --version\n",
        program, program, program, program, program, program, program, program), stream);
}

std::string version_line()
{
#if defined(TICKFORGE_ENABLE_LIVE)
    constexpr std::string_view build_mode = "live";
#else
    constexpr std::string_view build_mode = "offline";
#endif
    return std::format("tickforge {} ({}, wasm)\n", version(), build_mode);
}

// paper/strategy arguments after the command name. nullopt means a usage error.
std::optional<PaperOptions> paper_options(int argc, char* argv[], bool automatic)
{
    if (argc < 3 || std::string_view(argv[2]).starts_with("--")) return std::nullopt;
    PaperOptions options;
    options.automatic = automatic;
    options.session = argv[2];
    for (int i = 3; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (flag == "--tui") {
            options.tui = true;
            continue;
        }
        if (flag == "--summary-only") {
            options.summary_only = true;
            continue;
        }
        if (i + 1 == argc) return std::nullopt;
        const std::string value = argv[++i];
        if (flag == "--config" && options.config.empty()) options.config = value;
        else if (flag == "--report" && options.report_prefix.empty()) options.report_prefix = value;
        else if (flag == "--report-json" && options.report_json.empty()) options.report_json = value;
        else if (flag == "--state" && options.state_path.empty()) options.state_path = value;
        else if (flag == "--set") options.overrides.push_back(value);
        else return std::nullopt;
    }
    if (options.config.empty()) return std::nullopt;
    return options;
}

// A whole number in 1..max; `what` and `unit` name it in the error.
unsigned bounded(std::string_view text, unsigned max, std::string_view what, std::string_view unit)
{
    unsigned value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value == 0 || value > max)
        throw std::runtime_error(std::format("{} must be an integer in 1..{}{}", what, max, unit));
    return value;
}

unsigned duration(std::string_view text, unsigned max = 3600, std::string_view command = "capture")
{
    return bounded(text, max, std::format("{} duration", command), " seconds");
}

struct CaptureArgs {
    std::string path;
    unsigned seconds = 30;
    std::vector<std::string> symbols{"BTCUSDT"};
};

std::optional<CaptureArgs> capture_options(int argc, char* argv[])
{
    if (argc < 3 || std::string_view(argv[2]).starts_with("--")) return std::nullopt;
    CaptureArgs args{argv[2], 30, {"BTCUSDT"}};
    bool timed = false, has_symbol = false;
    for (int i = 3; i < argc; ++i) {
        const std::string_view token = argv[i];
        if (token.starts_with("--")) {
            if (token != "--symbol" || has_symbol || i + 1 == argc) return std::nullopt;
            const auto parsed = split_symbol_list(argv[++i]);
            if (!parsed) return std::nullopt;
            args.symbols = *parsed;
            has_symbol = true;
        } else {
            if (timed) return std::nullopt;
            args.seconds = duration(token);
            timed = true;
        }
    }
    return args;
}

// live arguments after the command name. nullopt means a usage error.
std::optional<LiveOptions> live_options(int argc, char* argv[])
{
    LiveOptions options;
    bool timed = false;
    for (int i = 2; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (flag == "--plain" && !options.plain) { options.plain = true; continue; }
        if (i + 1 == argc) return std::nullopt; // every other flag takes a value
        const std::string value = argv[++i];
        if (flag == "--config" && options.config.empty()) options.config = value;
        else if (flag == "--symbol" && options.symbol.empty() && split_symbol_list(value).has_value()) options.symbol = value;
        else if (flag == "--report" && options.report_prefix.empty()) options.report_prefix = value;
        else if (flag == "--record" && options.record_path.empty()) options.record_path = value;
        else if (flag == "--state" && options.state_path.empty()) options.state_path = value;
        else if (flag == "--duration" && !timed) { options.seconds = duration(value, 86400, "live"); timed = true; }
        else if (flag == "--set") options.overrides.push_back(value);
        else return std::nullopt;
    }
    if (options.config.empty()) return std::nullopt;
    return options;
}

// optimize arguments after the command name. nullopt means a usage error.
std::optional<OptimizeOptions> optimize_options(int argc, char* argv[])
{
    OptimizeOptions options;
    bool threaded = false;
    for (int i = 2; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (i + 1 == argc) return std::nullopt; // every flag takes a value
        const std::string value = argv[++i];
        if (flag == "--config" && options.config.empty()) options.config = value;
        else if (flag == "--search" && options.search.empty()) options.search = value;
        else if (flag == "--report" && options.report_prefix.empty()) options.report_prefix = value;
        else if (flag == "--set") options.overrides.push_back(value);
        else if (flag == "--train") options.train.push_back(value);
        else if (flag == "--test") options.test.push_back(value);
        else if (flag == "--threads" && !threaded) { options.threads = bounded(value, 256, "optimize --threads", ""); threaded = true; }
        else return std::nullopt;
    }
    if (options.config.empty() || options.search.empty() || options.train.empty()) return std::nullopt;
    return options;
}

// compare arguments after the command name. nullopt means a usage error.
std::optional<CompareOptions> compare_options(int argc, char* argv[])
{
    CompareOptions options;
    bool threaded = false;
    for (int i = 2; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (i + 1 == argc) return std::nullopt; // every flag takes a value
        const std::string value = argv[++i];
        if (flag == "--config" && options.config.empty()) options.config = value;
        else if (flag == "--assumptions" && options.assumptions.empty()) options.assumptions = value;
        else if (flag == "--report" && options.report_prefix.empty()) options.report_prefix = value;
        else if (flag == "--set") options.overrides.push_back(value);
        else if (flag == "--session") options.sessions.push_back(value);
        else if (flag == "--threads" && !threaded) {
            options.threads = bounded(value, 256, "compare --threads", "");
            threaded = true;
        } else return std::nullopt;
    }
    if (options.config.empty() || options.assumptions.empty() || options.sessions.empty()) return std::nullopt;
    return options;
}

int dispatch(int argc, char* argv[])
{
    const std::string_view program = argv[0];
    if (argc == 1) {
        write_console(std::format("tickforge | Market research engine ({})\nMode      | SIMULATION ONLY\n", version()));
        usage(program);
        write_console(std::format("Example   | {} replay examples/synthetic-book.csv\n", program));
    } else if (argc == 2 && (std::string_view(argv[1]) == "--version" || std::string_view(argv[1]) == "-V" ||
                             std::string_view(argv[1]) == "-v" || std::string_view(argv[1]) == "version")) {
        write_console(version_line());
    } else if (std::string_view(argv[1]) == "replay" && argc == 3) {
        replay_session(argv[2]);
    } else if (std::string_view(argv[1]) == "capture") {
        const auto args = capture_options(argc, argv);
        if (!args) {
            usage(program, stderr);
            return 2;
        }
        capture_session(args->path, args->seconds, args->symbols);
    } else if (const std::string_view command = argv[1]; command == "paper" || command == "strategy") {
        const auto options = paper_options(argc, argv, command == "strategy");
        if (!options) {
            usage(program, stderr);
            return 2;
        }
        paper_session(*options);
    } else if (command == "live") {
        const auto options = live_options(argc, argv);
        if (!options) {
            usage(program, stderr);
            return 2;
        }
        live_session(*options);
    } else if (command == "optimize") {
        const auto options = optimize_options(argc, argv);
        if (!options) {
            usage(program, stderr);
            return 2;
        }
        optimize_session(*options);
    } else if (command == "compare") {
        const auto options = compare_options(argc, argv);
        if (!options) {
            usage(program, stderr);
            return 2;
        }
        compare_session(*options);
    } else {
        usage(program, stderr);
        return 2;
    }
    if (std::fflush(stdout) != 0) throw std::runtime_error("console flush failed");
    return 0;
}
} // namespace

int run(int argc, char* argv[])
{
    try {
        return dispatch(argc, argv);
    } catch (const std::exception& error) {
        std::fflush(stdout);
        const auto message = std::format("[ERROR] Session aborted: {}\nPartial output is not a completed session.\n", error.what());
        std::fputs(message.c_str(), stderr);
        return 1;
    }
}
} // namespace tickforge::app
