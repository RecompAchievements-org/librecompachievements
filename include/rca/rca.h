/** Public C API of librecompachievements, the RecompAchievements client SDK.
 *  This header is the SDK's only binary interface: it declares plain C functions and types
 *  so any C or C++ recomp can use it, whatever compiler built the library.
**/
#ifndef RCA_RCA_H
#define RCA_RCA_H

#include "rca/export.h"
#include "rca/version.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Result of an SDK call. The numbers never change; new results get new numbers.
 *  rca_result_string() gives a short English description for logs.
**/
typedef enum rca_result {
    RCA_OK = 0,
    RCA_ERROR_INVALID_ARGUMENT = 1, /* A required value is missing or malformed */
    RCA_ERROR_OUT_OF_MEMORY = 2,    /* An allocation failed */
    RCA_ERROR_NETWORK = 3,          /* The request couldn't reach the platform */
    RCA_ERROR_TIMEOUT = 4,          /* The platform didn't answer in time */
    RCA_ERROR_UNSUPPORTED = 5,      /* No way to send requests on this system (e.g. no libcurl) */

    /** Not a result: keeps rca_result 32 bits wide on every compiler, so any value a caller passes
     *  is valid for the type and the ABI never changes size.
    **/
    RCA_RESULT_MAX_ENUM = 0x7FFFFFFF,
} rca_result;

// Returns a static English description of `result`, for logs. Never NULL.
RCA_API const char* rca_result_string(rca_result result);

/** Returns the version of the linked library as "MAJOR.MINOR.PATCH" or
 *  "MAJOR.MINOR.PATCH-PRERELEASE". Compare it with RCA_VERSION_STRING to detect a game built
 *  against different headers than the library it loads. The string is static; never free it.
**/
RCA_API const char* rca_version(void);

#ifdef __cplusplus
}
#endif

#endif
