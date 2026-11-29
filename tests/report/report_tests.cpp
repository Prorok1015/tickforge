#include <tickforge/report/report.hpp>
#include <cstdio>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tickforge;

namespace {
void check(bool ok, std::source_location where = std::source_location::current())
{
    if (!ok) throw std::runtime_error("report contract failed at line " + std::to_string(where.line()));
}

void sha256_vectors()
{
    // FIPS 180-4 examples, including messages that need a second padding block.
    check(report::sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    check(report::sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    check(report::sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    check(report::sha256_hex(std::string(1000000, 'a')) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    // 64 bytes exactly: one data block and one padding block.
    check(report::sha256_hex(std::string(64, 'a')) ==
          "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
}

void envelope_and_inputs()
{
    toml::table body{{"home_asset", "USDT"}};
    report::seal(body, "replay");
    check(body["format"].value<std::string>() == "tickforge-report" && body["version"].value<std::int64_t>() == 1 &&
          body["kind"].value<std::string>() == "replay" && body["engine"]["version"].value<std::string>().has_value());
    const auto file = report::input_file("a.csv", "abc");
    check(file["name"].value<std::string>() == "a.csv" && file["bytes"].value<std::int64_t>() == 3 &&
          file["sha256"].value<std::string>() == report::sha256_hex("abc"));
    const auto json = report::to_json(toml::table{{"x", 1}});
    check(json.front() == '{' && json.find("\"x\"") != std::string::npos);
}

void candles_and_gaps()
{
    // Values within one second form one candle; the next second starts another.
    report::Candles c;
    c.add(0, 200, 99);
    c.add(0, 210, 104);
    c.add(0, 190, 94);
    c.add(0, 205, 101);
    c.add(3, 220, 109);
    check(c.t == std::vector<std::int64_t>{0, 3} && c.open2 == std::vector<std::int64_t>{200, 220} &&
          c.high2 == std::vector<std::int64_t>{210, 220} && c.low2 == std::vector<std::int64_t>{190, 220} &&
          c.close2 == std::vector<std::int64_t>{205, 220} && c.bid == std::vector<std::int64_t>{101, 109});
    // Seconds 1-2 were quiet, not missing: no gap.
    check(c.gaps.list().empty());

    // A gap opens at the first untrusted second and closes at the next trusted value;
    // repeated untrusted events do not open another one, and one may last to the end.
    report::EquityRows e;
    e.add(0, 100, 0, 0);
    e.gaps.missing(1);
    e.gaps.missing(2);
    e.add(4, 101, 1, 1);
    e.add(4, 102, 2, 2);
    e.gaps.missing(5);
    check(e.t == std::vector<std::int64_t>{0, 4} && e.equity == std::vector<std::int64_t>{100, 102});
    const auto& gaps = e.gaps.list();
    check(gaps.size() == 2 && gaps[0].from == 1 && gaps[0].to == 4 && gaps[1].from == 5 && !gaps[1].to);
}
} // namespace

int main()
{
    try {
        sha256_vectors();
        envelope_and_inputs();
        candles_and_gaps();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
