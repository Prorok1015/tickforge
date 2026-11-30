#pragma once

#include <string>

namespace tickforge::web {
// Drives the live API (tickforge_live_*) with a transcript of what a browser driver
// would receive, one line per input: "metadata 0 0 BODY", "connecting UNIX ELAPSED",
// "message UNIX ELAPSED TEXT", "snapshot UNIX ELAPSED BODY" (answers the pending
// request), "disconnected UNIX ELAPSED REASON", "finish UNIX ELAPSED". Returns the
// final JSON: the live report, or {"error": ...}. The native check driver uses it.
std::string run_live_transcript(const std::string& transcript, const std::string& config, const std::string& symbols);
} // namespace tickforge::web
