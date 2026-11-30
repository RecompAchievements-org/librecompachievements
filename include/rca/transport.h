/** Custom HTTP transport for librecompachievements.
 *  By default the SDK sends requests with the operating system's HTTP stack (WinHTTP on Windows,
 *  the system libcurl elsewhere). A game that already has its own HTTP client, or a test, can
 *  supply one through this interface instead.
**/
#ifndef RCA_TRANSPORT_H
#define RCA_TRANSPORT_H

#include "rca/rca.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// One HTTP header. Both strings are UTF-8 and NUL-terminated.
typedef struct rca_http_header {
    const char* name;
    const char* value;
} rca_http_header;

/** A request for the transport to send. Every pointer stays valid until send() returns.
 *  `url` is absolute and already checked by the SDK (HTTPS, or plain HTTP only to this computer).
 *  `body` may be NULL when `body_size` is 0.
**/
typedef struct rca_http_request {
    const char* method; /* "GET", "POST", "PATCH", or "DELETE" */
    const char* url;
    const rca_http_header* headers;
    size_t header_count;
    const unsigned char* body;
    size_t body_size;
    unsigned int timeout_ms; /* Give up after this long */
} rca_http_request;

/** A response filled in by the transport. The SDK reads it, then hands it back to
 *  free_response(); `transport_data` is for the transport's own bookkeeping.
**/
typedef struct rca_http_response {
    int status; /* HTTP status code, e.g. 200 */
    const rca_http_header* headers;
    size_t header_count;
    const unsigned char* body;
    size_t body_size;
    void* transport_data;
} rca_http_response;

/** A custom transport. Set `struct_size` to sizeof(rca_transport).
 *  send() is called only on the SDK's own thread and blocks until the request finishes. It
 *  returns RCA_OK whenever an HTTP response arrived, whatever its status, and fills `response`;
 *  otherwise it returns RCA_ERROR_NETWORK, RCA_ERROR_TIMEOUT, or RCA_ERROR_OUT_OF_MEMORY and
 *  leaves `response` alone. A transport must check TLS certificates and must not follow
 *  redirects. free_response() is called once for every response send() filled in.
**/
typedef struct rca_transport {
    size_t struct_size;
    void* user_data;
    rca_result (*send)(void* user_data, const rca_http_request* request,
                       rca_http_response* response);
    void (*free_response)(void* user_data, rca_http_response* response);
} rca_transport;

#ifdef __cplusplus
}
#endif

#endif
