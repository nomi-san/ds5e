// ds5e host SDK. MIT License.
#include <ds5e/sdk.hpp>

namespace ds5e {

Version sdk_version() noexcept
{
    return {DS5E_SDK_VERSION_MAJOR, DS5E_SDK_VERSION_MINOR, DS5E_SDK_VERSION_PATCH};
}

}  // namespace ds5e
