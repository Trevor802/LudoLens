#pragma once

// Exit codes of ludolens-inject-<arch>.exe, which the launcher turns into messages.
enum InjectResult : int {
    kInjected = 0,
    kFailed = 1,
    kBadUsage = 2,
    kProcessNotFound = 3,
    kAccessDenied = 4,
    kWrongArchitecture = 5,
    kAgentMissing = 6,
    kAgentRejected = 7,
    kTimedOut = 8,
    kAlreadyInjected = 9,
    kStillLoaded = 10,  // an earlier agent stopped but its DLL is still there
};
