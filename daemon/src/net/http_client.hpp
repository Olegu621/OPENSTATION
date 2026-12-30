#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>

namespace openstation {

struct HttpClientResponse;

struct HttpClientRequest {
    std::string method = "GET";
    std::string url;
    std::string connect_host; // Optional TCP connect host/IP override while keeping URL Host & TLS SNI
    std::map<std::string, std::string> headers;
    std::string body;
    int timeout_ms = 8000;
    int max_redirects = 5;
    size_t max_body_bytes = 512 * 1024;
    bool verify_tls = true;
    const std::atomic<bool>* abort_req = nullptr;
    std::function<void(size_t)> on_body_progress;
    // Optional zero-RAM streaming sink for HTTP 200 bodies; return false to abort.
    std::function<bool(const char* data, size_t len)> on_body_chunk;
    // Opt-in: with on_body_chunk, incrementally decode chunked HTTP 200 bodies into sink.
    bool stream_chunked = false;
    // Opt-in: max gap between successful socket reads (also bounds first-byte/header read).
    int idle_timeout_ms = 0;
    // Opt-in: for unframed (no Content-Length, non-chunked) bodies, also accept transport EOF without
    // close_notify (MBEDTLS_ERR_SSL_CONN_EOF) as end of body. Clean EOF (close_notify / TCP FIN) already
    // ends unframed bodies. Resets, timeouts and other IO errors still fail; framed bodies stay strict.
    bool allow_eof_terminated_body = false;
    // Called after response headers are parsed and before body bytes are streamed.
    std::function<bool(const HttpClientResponse& headers)> on_headers;
    // Optional pre-redirect URL validator; returning false aborts redirect before connecting.
    std::function<bool(const std::string& next_url, std::string& out_error)> allow_redirect;
    // Alternate TCP destination only. Host header, TLS SNI and certificate identity
    // remain those of url. Cleared on a cross-origin redirect.
    std::string connect_host_override;
    // Only the assistant's built-in Gemini API calls opt in. Never inherited on redirects.
    bool gemini_assistant = false;
};

struct HttpClientResponse {
    bool ok = false;
    int status_code = 0;
    std::string status_text;
    std::string final_url;
    std::string content_type;
    std::map<std::string, std::string> headers; // lower-cased keys
    std::string body;
    bool truncated = false;
    bool headers_rejected = false;
    std::string error;
    bool via_opengemini = false;
    size_t raw_body_bytes = 0; // Raw body bytes received from socket (incl. with headers, before chunk decoding)
    int last_io_rc = 0;        // 0 on timeout; last non-positive read_some code/error on read failure
    long long body_ms = 0;     // Elapsed ms in body receive loop
};

HttpClientResponse http_perform(const HttpClientRequest& req);

std::string url_encode(const std::string& s);
std::string html_decode_entities(const std::string& in);
std::string html_to_text(const std::string& html, size_t max_chars = 6000);
std::string cp1251_to_utf8(const std::string& in);
std::string ensure_utf8_and_truncate(const std::string& raw, size_t max_bytes,
                                     const std::string& content_type_hint = "");

} // namespace openstation
