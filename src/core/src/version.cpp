#include <tickforge/core/version.hpp>

#ifndef TICKFORGE_VERSION_STRING
#define TICKFORGE_VERSION_STRING "0.1.0"
#endif

namespace tickforge {
std::string_view version() noexcept
{
    return TICKFORGE_VERSION_STRING;
}
} // namespace tickforge
