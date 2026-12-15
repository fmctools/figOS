// fig_err_str (fig_err.h).
#include "fig_err.h"

const char *fig_err_str(fig_err_t e)
{
    switch (e) {
    case FIG_OK: return "FIG_OK";
    case FIG_ERR_DENIED: return "FIG_ERR_DENIED: not allowed";
    case FIG_ERR_OFFLINE: return "FIG_ERR_OFFLINE: not connected";
    case FIG_ERR_NO_HOST: return "FIG_ERR_NO_HOST: no paired host app serves this app";
    case FIG_ERR_TIMEOUT: return "FIG_ERR_TIMEOUT: no answer in time, the outcome is unknown";
    case FIG_ERR_FULL: return "FIG_ERR_FULL: no room";
    case FIG_ERR_TOO_BIG: return "FIG_ERR_TOO_BIG: too long";
    case FIG_ERR_BUSY: return "FIG_ERR_BUSY: try again later";
    case FIG_ERR_EXPIRED: return "FIG_ERR_EXPIRED: too late";
    case FIG_ERR_REMOTE: return "FIG_ERR_REMOTE: the other side failed";
    case FIG_ERR_UNSUPPORTED: return "FIG_ERR_UNSUPPORTED: this device can't do that";
    case FIG_ERR_ARG: return "FIG_ERR_ARG: a bad argument";
    case FIG_ERR_QUOTA: return "FIG_ERR_QUOTA: over the app's storage quota";
    case FIG_ERR_NOT_FOUND: return "FIG_ERR_NOT_FOUND: no such thing";
    case FIG_ERR_IO: return "FIG_ERR_IO: storage failed";
    case FIG_ERR_NO_MEM: return "FIG_ERR_NO_MEM: out of memory";
    case FIG_ERR_CANCELLED: return "FIG_ERR_CANCELLED: cancelled";
    case FIG_ERR_EXISTS: return "FIG_ERR_EXISTS: already there";
    case FIG_ERR_NETWORK: return "FIG_ERR_NETWORK: the connection failed";
    default: return "an unknown error";
    }
}
