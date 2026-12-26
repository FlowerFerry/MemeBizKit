#pragma once

#include <map>
#include <string>

// Record exactly what the multipart helper passes to libhv.
struct HttpRequest {
    std::string body;
    std::map<std::string, std::string> headers;

    void SetBody(const std::string& value) { body = value; }
    void SetHeader(const std::string& key, const std::string& value) { headers[key] = value; }
};
