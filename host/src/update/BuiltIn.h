#pragma once

// The one place that says whom the program trusts. There is no switch, setting or variable to change it at run time.

#include "emugbds/update/Update.h"

namespace emugbds::update {

inline Source BuiltInSource() {
#ifdef EMUGBDS_UPDATE_TEST_URL // tools/update-test.py: a server on this PC and a key made for one run
    return {EMUGBDS_VERSION, EMUGBDS_UPDATE_KEYS, EMUGBDS_UPDATE_TEST_URL "/releases", EMUGBDS_UPDATE_TEST_URL "/api"};
#else
    return {EMUGBDS_VERSION, EMUGBDS_UPDATE_KEYS, "https://github.com/Shrxmy/emuGBDS/releases",
        "https://api.github.com/repos/Shrxmy/emuGBDS/releases?per_page=30"};
#endif
}

} // namespace emugbds::update
