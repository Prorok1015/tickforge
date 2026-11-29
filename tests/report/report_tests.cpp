#include <tickforge/report/report.hpp>
#include <cstdio>
#include <source_location>
#include <stdexcept>
#include <string>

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
} // namespace

int main()
{
    try {
        sha256_vectors();
        envelope_and_inputs();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
