#pragma once

namespace dawn::platform {
class Platform;
}

namespace picanative::gpu {

// What Dawn is given to run its work on: threads that compile pipelines, src/workers.cpp. For as long as the process lives
dawn::platform::Platform* platform();

} // namespace picanative::gpu
