#include "progress.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>

EM_JS(void, tf_post_progress, (const char* phase, double done, double total), {
    postMessage({ type: "progress", phase: UTF8ToString(phase), done: done, total: total });
});
#endif

namespace tickforge::web {
void report_progress(const char* phase, double done, double total)
{
#ifdef __EMSCRIPTEN__
    tf_post_progress(phase, done, total);
#else
    static_cast<void>(phase);
    static_cast<void>(done);
    static_cast<void>(total);
#endif
}
} // namespace tickforge::web
