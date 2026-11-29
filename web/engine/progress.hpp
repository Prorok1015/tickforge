#pragma once

namespace tickforge::web {
// Tells the page how far a running engine call is. In the browser it posts
// {type: "progress", phase, done, total} from the engine's Web Worker while the call
// goes on; the native check driver has nobody to tell and ignores it.
void report_progress(const char* phase, double done, double total);
} // namespace tickforge::web
