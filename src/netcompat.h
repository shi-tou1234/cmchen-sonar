/* socket 名字兼容层：让 webserver.c 用同一套名字在三个平台上编译。
 *
 * 只抹平"名字"层面的差异（closesocket/close、SOCKET/int、错误码取值）；
 * 真正有语义差异的四件事走 plat_net_* 小接口：
 *   ① 启动与收尾（Windows 要 WSAStartup/WSACleanup，POSIX 还要忽略 SIGPIPE）
 *   ② 收/发超时（Windows 收 DWORD 毫秒，POSIX 收 struct timeval）
 *   ③ select 的第一个参数（Windows 忽略，POSIX 必须给 max+1）
 *   ④ 阻塞/中断类错误码（Windows WSAEWOULDBLOCK，POSIX EINTR/EAGAIN）
 */
#ifndef NETCOMPAT_H
#define NETCOMPAT_H

#include "plat.h"

#if DS_OS_WINDOWS
#  include <winsock2.h>
#  include <ws2tcpip.h>
typedef SOCKET plat_socket;
#  define PLAT_INVALID_SOCKET INVALID_SOCKET
#  define plat_closesocket     closesocket
#  define plat_sock_errno()    WSAGetLastError()
#else
#  include <sys/types.h>
#  include <sys/time.h>   /* struct timeval：SO_RCVTIMEO 要用 */
#  include <sys/select.h> /* select / fd_set / FD_ZERO / FD_SET：sys/socket.h 不保证带进来 */
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <arpa/inet.h>
#  include <unistd.h>
#  include <errno.h>
typedef int plat_socket;
#  define PLAT_INVALID_SOCKET (-1)
#  define plat_closesocket     close
#  define plat_sock_errno()    errno
#endif

/* 进程级网络初始化 / 收尾。必须成对：POSIX 侧顺手忽略 SIGPIPE
 * （否则对端提前断开时 send 会把整个进程打死——Windows 的 send 只是返回错误码）。 */
int  plat_net_startup(void);
void plat_net_cleanup(void);

int plat_net_set_reuseaddr(plat_socket s);
/* 收/发超时（毫秒）；0 = 不超时 */
int plat_net_set_timeout(plat_socket s, int ms);
/* select 的 nfds：Windows 忽略该参数，POSIX 必须传 max+1 */
int plat_net_select_nfds(plat_socket s);
/* 这个 socket 错误码是不是"暂时没数据/被信号打断"（都该回去重试而不是当失败） */
int plat_net_err_wouldblock(int e);

#endif /* NETCOMPAT_H */
