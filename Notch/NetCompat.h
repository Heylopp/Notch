#pragma once
// NetCompat.h -- the few socket spellings that differ between Winsock and POSIX.
#include <cstdint>
#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using raop_sock_t = SOCKET;
  #define RAOP_INVALID INVALID_SOCKET
  inline void raopClose(raop_sock_t s) { closesocket(s); }
  inline void raopShutdown(raop_sock_t s) { shutdown(s, SD_BOTH); }
  using raop_socklen_t = int;
#else
  #include <arpa/inet.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <sys/select.h>
  #include <sys/socket.h>
  #include <unistd.h>
  using raop_sock_t = int;
  #define RAOP_INVALID (-1)
  inline void raopClose(raop_sock_t s) { close(s); }
  inline void raopShutdown(raop_sock_t s) { shutdown(s, SHUT_RDWR); }
  using raop_socklen_t = socklen_t;
#endif
