#include "rca/rca.h"

extern "C" const char* rca_version(void) {
    return RCA_VERSION_STRING;
}

extern "C" const char* rca_result_string(rca_result result) {
    switch (result) {
    case RCA_OK:
        return "success";
    case RCA_ERROR_INVALID_ARGUMENT:
        return "invalid argument";
    case RCA_ERROR_OUT_OF_MEMORY:
        return "out of memory";
    case RCA_ERROR_NETWORK:
        return "network error";
    case RCA_ERROR_TIMEOUT:
        return "timed out";
    case RCA_ERROR_UNSUPPORTED:
        return "not supported on this system";
    case RCA_RESULT_MAX_ENUM:
        break;
    }
    return "unknown result";
}
