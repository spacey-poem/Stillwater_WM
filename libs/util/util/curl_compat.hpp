// libcurl calls whose spelling changed between versions. The prebuilt releases build against
// AlmaLinux 9's curl 7.76 (docs/distribution.md); CURLOPT_PROTOCOLS_STR came in 7.85. The older
// bitmask option is deprecated but still honoured by every libcurl since, so a binary built with
// either spelling restricts transfers the same way on any distribution's libcurl.
// Include after <curl/curl.h>.
#pragma once

namespace stillwater::curl {

// Allow only http and https for this handle, redirects included.
inline CURLcode httpOnly(CURL *c) {
#if LIBCURL_VERSION_NUM >= 0x075500
    CURLcode rc = curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "http,https");
    if (rc == CURLE_OK) rc = curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    return rc;
#else
    CURLcode rc = curl_easy_setopt(c, CURLOPT_PROTOCOLS, long(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    if (rc == CURLE_OK) rc = curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS, long(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    return rc;
#endif
}

}  // namespace stillwater::curl
