#include <string>
#include "esp_http_server.h"
#include "lwip/sockets.h"

namespace portal {

std::string peer_address(httpd_req_t* req) {
    sockaddr_in6 a{};
    socklen_t n = sizeof(a);
    if (getpeername(httpd_req_to_sockfd(req), (sockaddr*)&a, &n) != 0) return "?";
    char buf[48] = "?";
    if (a.sin6_family == AF_INET) inet_ntoa_r(((sockaddr_in*)&a)->sin_addr, buf, sizeof(buf));
    else inet6_ntoa_r(a.sin6_addr, buf, sizeof(buf));
    return buf;
}

}  // namespace portal
