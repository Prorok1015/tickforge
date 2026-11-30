#pragma once

namespace tickforge::web {
// Tells the page how far a running engine call is. In the browser it posts
// {type: "progress", phase, done, total} from the engine's Web Worker while the call
// goes on; the native check driver has nobody to tell and ignores it.
void report_progress(const char* phase, double done, double total);

// The error a run reports when the engine's memory is exhausted, instead of a bare
// std::bad_alloc: WebAssembly in a browser tab has a fixed ceiling per worker.
inline constexpr const char* out_of_memory =
    "The engine ran out of memory (a browser worker can use at most 4 GiB). "
    "Use a shorter recording, fewer markets, or a smaller search grid.";
} // namespace tickforge::web
