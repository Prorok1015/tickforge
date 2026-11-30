#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::adapters::binance {
// Public depth capture only. No authentication or order-submission code exists.
void capture(const std::string& path, unsigned seconds, std::string_view symbol = "BTCUSDT");
void capture(const std::string& path, unsigned seconds, const std::vector<std::string>& symbols);
}
