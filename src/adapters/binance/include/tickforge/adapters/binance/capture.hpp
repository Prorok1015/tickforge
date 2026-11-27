#pragma once
#include <string>
#include <string_view>

namespace tickforge::adapters::binance {
// Public depth capture only. No authentication or order-submission code exists.
void capture(const std::string& path, unsigned seconds, std::string_view symbol = "BTCUSDT");
}
