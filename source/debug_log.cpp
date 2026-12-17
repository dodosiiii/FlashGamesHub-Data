#include "debug_log.hpp"

// Logging is disabled: SD-card logging can block startup on a slow or failing
// card. Keep these compatibility functions as no-ops so the rest of the app
// can report failures on-screen instead.
bool logHubEvent(const char*) {
    return true;
}

bool logHubResult(const char*, Result) {
    return true;
}
