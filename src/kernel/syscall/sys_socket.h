#pragma once

#include <stdint.h>
#include <types.h>
#include <unix_socket.h>

uint64_t sys_sp_sendmsg(uint64_t fd_arg, uint64_t msg_ptr_arg, uint64_t flags_arg);
uint64_t sys_sp_recvmsg(uint64_t fd_arg, uint64_t msg_ptr_arg, uint64_t flags_arg);
uint64_t sys_socket(uint64_t domain, uint64_t type, uint64_t protocol);
uint64_t sys_bind(uint64_t fd, uint64_t addr_ptr, uint64_t addrlen);
uint64_t sys_listen(uint64_t fd, uint64_t backlog);
uint64_t sys_connect(uint64_t fd, uint64_t addr_ptr, uint64_t addrlen);
uint64_t sys_accept(uint64_t fd, uint64_t addr_ptr, uint64_t addrlen_ptr);
uint64_t sys_accept4(uint64_t fd, uint64_t addr, uint64_t alen, uint64_t flags);
int unix_unbind_path(const char *path);
uint64_t sys_getsockopt(uint64_t fd_arg,
                        uint64_t level_arg,
                        uint64_t optname_arg,
                        uint64_t optval_arg,
                        uint64_t optlen_arg);
uint64_t sys_sendto(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_recvfrom(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_shutdown(uint64_t, uint64_t);
uint64_t sys_setsockopt(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t sys_getsockname(uint64_t, uint64_t, uint64_t);
uint64_t sys_getpeername(uint64_t, uint64_t, uint64_t);
uint64_t sys_luma_resolve_wrap(uint64_t, uint64_t);