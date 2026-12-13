#include <string>
#include "esp_http_server.h"
#include "lwip/sockets.h"

namespace portal {

std::string peer_address(httpd_req_t* req) {
    sockaddr_in6 a{};
    socklen_t n = sizeof(a);
    if (getpeername(httpd_req_to_sockfd(req), (sockaddr*)&a, &n) != 0) return "?";
    char buf[48] = "?";
    // The server listens on IPv6, so an IPv4 client comes as ::ffff:a.b.c.d: give it as a.b.c.d.
    const uint32_t* w = a.sin6_addr.un.u32_addr;
    if (a.sin6_family == AF_INET) inet_ntoa_r(((sockaddr_in*)&a)->sin_addr, buf, sizeof(buf));
    else if (w[0] == 0 && w[1] == 0 && w[2] == PP_HTONL(0xffff)) {
        in_addr v4{};
        v4.s_addr = w[3];
        inet_ntoa_r(v4, buf, sizeof(buf));
    } else inet6_ntoa_r(a.sin6_addr, buf, sizeof(buf));
    return buf;
}

}  // namespace portal
