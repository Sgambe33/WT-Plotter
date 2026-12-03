#ifndef RPC_MANAGER_H
#define RPC_MANAGER_H

#include <string>

#include "telemetry_thread.h"

// Loads the map image for a presence image key into g_AppState.presenceImageTexture.
void LoadPresenceImage(const std::string &imageKey);

// Does nothing when Rich Presence is disabled or not built in.
void UpdateRichPresence(const TelemetryUpdate &telemetry);

#endif // RPC_MANAGER_H
