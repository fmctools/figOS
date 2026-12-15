// figOS's error codes, shared by its services: 0 is FIG_OK, every error is negative, and fig_err_str says it in words.
// A call that returns an id or a count returns a negative fig_err_t when it fails.
#pragma once

typedef int fig_err_t;
enum {
    FIG_OK = 0,
    FIG_ERR_DENIED = -1,                 // the user hasn't granted this app to that host app
    FIG_ERR_OFFLINE = -2,                // no granted host app is connected now
    FIG_ERR_NO_HOST = -3,                // no paired host app serves this app
    FIG_ERR_TIMEOUT = -4,                // no answer in time: the outcome is unknown (the host may have acted)
    FIG_ERR_FULL = -5,
    FIG_ERR_TOO_BIG = -6,                // body over 4 KB (FIG_LINK_BODY_MAX)
    FIG_ERR_BUSY = -7,                   // a budget (requests in flight): try again after an event
    FIG_ERR_EXPIRED = -8,
    FIG_ERR_REMOTE = -9,                 // the host app failed; its message is the reply's body
    FIG_ERR_UNSUPPORTED = -10,           // a feature this phase doesn't have (FIG_LINK_QUEUE…)
    FIG_ERR_ARG = -11,                   // a bad path or argument
    FIG_ERR_QUOTA = -12,                 // the app's storage quota would be passed: nothing was written
    FIG_ERR_NOT_FOUND = -13,             // no such key
    FIG_ERR_IO = -14,                    // the flash failed (or the store isn't there: an old partition layout)
    FIG_ERR_NO_MEM = -15,                // out of memory
    FIG_ERR_CANCELLED = -16,             // cancelled before it finished
    FIG_ERR_EXISTS = -17,                // already there (an app id registered twice)
    FIG_ERR_NETWORK = -18,               // no connection, or it failed on the way (DNS, TLS, reset)
    
};

/// The error in words, for logs ("FIG_ERR_TIMEOUT: no answer in time"). Never NULL.
const char *fig_err_str(fig_err_t e);
