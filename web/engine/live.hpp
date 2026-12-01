#pragma once

#include <string>

namespace tickforge::web {
// Drives the live API (tickforge_live_*) with a transcript of what a browser driver
// would receive, one line per input: "metadata 0 0 BODY", "connecting UNIX ELAPSED",
// "message UNIX ELAPSED TEXT", "snapshot UNIX ELAPSED BODY" (answers the pending
// request), "disconnected UNIX ELAPSED REASON", "state 0 0" (what the page would be
// sent), "control UNIX ELAPSED ACTION [ARGUMENT]" (a person's command),
// "reload UNIX ELAPSED" (the page goes away mid-row and a new one continues
// the run from its recording), "show 0 0 INDEX" (the variant the page shows),
// "finish UNIX ELAPSED". With `variants` (a comparison file) the run compares them. Returns the final JSON: the live report, or with
// `states` the array of states taken, or {"error": ...}. With `recording`, the run is
// recorded into that file as the browser records it. The native check driver uses it.
std::string run_live_transcript(const std::string& transcript, const std::string& config, const std::string& symbols,
                                bool states = false, const std::string& recording = {}, const std::string& variants = {});
} // namespace tickforge::web
