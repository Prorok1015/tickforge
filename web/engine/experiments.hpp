#pragma once

#include <toml.hpp>
#include <cstddef>
#include <string>

namespace tickforge::web {
toml::table compare(const std::string& recording, const std::string& config, const std::string& assumptions);
// The whole search in one call: check, train every candidate, finish.
toml::table optimize(const std::string& train, const std::string& test, const std::string& config,
                     const std::string& search);
// A search split over workers: check the two recordings (and tell the grid size), train shard `shard` of
// `shards` (candidates i with i % shards == shard), then rank the shards' results
// (a JSON array of their outputs, in a file) and test the leaders.
toml::table optimize_check(const std::string& train, const std::string& test, const std::string& search);
toml::table optimize_train(const std::string& train, const std::string& config, const std::string& search,
                           std::size_t shard, std::size_t shards);
toml::table optimize_finish(const std::string& train, const std::string& test, const std::string& config,
                            const std::string& search, const std::string& trained_json);
} // namespace tickforge::web
