// Built only where <curl/curl.h> exists: checks the SDK's own libcurl declarations against it.
#include "transport/curl_abi.hpp"

// CURLOPT_PROTOCOLS is deprecated in new curl versions but is the one curl 7.74 knows.
#define CURL_DISABLE_DEPRECATION
#include <curl/curl.h>

static_assert(rca::curl::kGlobalDefault == CURL_GLOBAL_DEFAULT);
static_assert(rca::curl::kOk == CURLE_OK);
static_assert(rca::curl::kOperationTimedOut == CURLE_OPERATION_TIMEDOUT);
static_assert(rca::curl::kWriteData == CURLOPT_WRITEDATA);
static_assert(rca::curl::kUrl == CURLOPT_URL);
static_assert(rca::curl::kWriteFunction == CURLOPT_WRITEFUNCTION);
static_assert(rca::curl::kPostFields == CURLOPT_POSTFIELDS);
static_assert(rca::curl::kHttpHeader == CURLOPT_HTTPHEADER);
static_assert(rca::curl::kHeaderData == CURLOPT_HEADERDATA);
static_assert(rca::curl::kSslVersion == CURLOPT_SSLVERSION);
static_assert(rca::curl::kCustomRequest == CURLOPT_CUSTOMREQUEST);
static_assert(rca::curl::kFollowLocation == CURLOPT_FOLLOWLOCATION);
static_assert(rca::curl::kSslVerifyPeer == CURLOPT_SSL_VERIFYPEER);
static_assert(rca::curl::kHeaderFunction == CURLOPT_HEADERFUNCTION);
static_assert(rca::curl::kSslVerifyHost == CURLOPT_SSL_VERIFYHOST);
static_assert(rca::curl::kNoSignal == CURLOPT_NOSIGNAL);
static_assert(rca::curl::kPostFieldSizeLarge == CURLOPT_POSTFIELDSIZE_LARGE);
static_assert(rca::curl::kTimeoutMs == CURLOPT_TIMEOUT_MS);
static_assert(rca::curl::kConnectTimeoutMs == CURLOPT_CONNECTTIMEOUT_MS);
static_assert(rca::curl::kNoProxy == CURLOPT_NOPROXY);
static_assert(rca::curl::kProtocols == CURLOPT_PROTOCOLS);
static_assert(rca::curl::kProtocolsHttpAndHttps == (CURLPROTO_HTTP | CURLPROTO_HTTPS));
static_assert(rca::curl::kSslVersionTls12 == CURL_SSLVERSION_TLSv1_2);
static_assert(rca::curl::kInfoResponseCode == CURLINFO_RESPONSE_CODE);
static_assert(sizeof(rca::curl::OffT) == sizeof(curl_off_t));
