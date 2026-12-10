/** @file rca/transport.h
 *  @brief Custom HTTP transport for librecompachievements.
 *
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

/** @defgroup api_transport Custom transport
 *  @brief Sending the SDK's requests through the game's own HTTP client.
 *  @{
**/

/** @brief One HTTP header. Both strings are UTF-8 and NUL-terminated. **/
typedef struct rca_http_header {
    const char* name;  /**< The header's name, e.g. "Content-Type" */
    const char* value; /**< The header's value */
} rca_http_header;

/** @brief A request for the transport to send.
 *
 *  Every pointer stays valid until send() returns. `url` is absolute and already checked by the
 *  SDK (HTTPS, or plain HTTP only to this computer).
**/
typedef struct rca_http_request {
    const char* method;             /**< "GET", "POST", "PATCH", or "DELETE" */
    const char* url;                /**< The absolute address to send it to */
    const rca_http_header* headers; /**< The headers to send */
    size_t header_count;            /**< Number of `headers` */
    const unsigned char* body;      /**< The body; may be NULL when `body_size` is 0 */
    size_t body_size;               /**< Size of `body` in bytes */
    unsigned int timeout_ms;        /**< Give up after this long */
} rca_http_request;

/** @brief A response filled in by the transport.
 *
 *  The SDK reads it, then hands it back to free_response().
**/
typedef struct rca_http_response {
    int status;                     /**< HTTP status code, e.g. 200 */
    const rca_http_header* headers; /**< The headers received */
    size_t header_count;            /**< Number of `headers` */
    const unsigned char* body;      /**< The body received */
    size_t body_size;               /**< Size of `body` in bytes */
    void* transport_data;           /**< For the transport's own bookkeeping */
} rca_http_response;

/** @brief A custom transport, passed in rca_config.transport.
 *
 *  A transport must check TLS certificates and must not follow redirects. A response body far
 *  larger than the platform ever sends counts as a network failure, so a transport may stop reading
 *  one and return RCA_ERROR_NETWORK.
**/
typedef struct rca_transport {
    size_t struct_size; /**< Set it to sizeof(rca_transport) */
    void* user_data;    /**< Passed to both functions as is */

    /** Sends a request. Called only on the SDK's own thread; blocks until the request finishes.
     *  Returns RCA_OK whenever an HTTP response arrived, whatever its status, and fills
     *  `response`; otherwise returns RCA_ERROR_NETWORK, RCA_ERROR_TIMEOUT, or
     *  RCA_ERROR_OUT_OF_MEMORY and leaves `response` alone.
    **/
    rca_result (*send)(void* user_data, const rca_http_request* request,
                       rca_http_response* response);

    /** Frees a response. Called once for every response send() filled in. **/
    void (*free_response)(void* user_data, rca_http_response* response);
} rca_transport;

/** @} **/

#ifdef __cplusplus
}
#endif

#endif
