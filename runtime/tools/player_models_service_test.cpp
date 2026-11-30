// SPDX-License-Identifier: MPL-2.0
// Startup with no player-model choice must not read the optional model area. The desktop guest window
// maps that gap, which used to hide this crash; on Switch only the declared guest ranges are backed.
#include <cstdio>
#include <cstdlib>
#include <map>

#include "gcmodel/gcm_io.h"
#include "mods/player_models.h"

void log_msg(const char*, ...) {}

// The startup-only test never loads a model; keep the file-format library out of this small test binary.
namespace gcmodel {
gcmodel::Bytes yaz0_decode(const gcmodel::Bytes&) { return {}; }
std::map<std::string, gcmodel::Bytes> sarc_read(const gcmodel::Bytes&) { return {}; }
}  // namespace gcmodel

namespace ss {
uint64_t last_load_frame() { return 0; }
uint64_t last_arrival_frame() { return 0; }
}  // namespace ss

namespace game_progress {
uint32_t save_address() { return 0; }
}  // namespace game_progress

int main() {
#ifdef _WIN32
    _putenv_s("WWHD_TEST_PLAYER_MODEL", "");
#else
    unsetenv("WWHD_TEST_PLAYER_MODEL");
#endif
    // PPC_MEM_BASE is deliberately not initialised: any guest-memory probe is an access violation.
    player_models::service();
    player_models::service();
    if (!player_models::current().empty()) return 1;
    std::puts("player_models_service_test: ok");
    return 0;
}
