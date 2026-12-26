// sys_socket.c

#include "sys_socket.h"
#include "unix_socket.h"
#include "kmalloc.h"
#include "errno.h"
#include "hal/vfs.h"
#include "string.h"
#include "socket.h"
#include "syscall/un.h"
#include "debug.h"
#include "syscall/uio.h"
#include "syscall/cmsg.h"
#include "socket.h"

#define MAX_UNIX_SOCKS 64

extern struct file_operations unix_socket_fops;

extern int inet_is_socket(struct file *f);
extern int inet_connect(struct file *f, const void *a, int l);
extern int inet_so_error(struct file *f);
extern int inet_shutdown(struct file *f, int how);
extern int inet_getsockname(struct file *f, void *out);
extern int inet_getpeername(struct file *f, void *out);
extern long sys_luma_resolve(const char *n, uint32_t *ip);
extern int inet_attach(struct file *f);

static unix_socket_t *g_unix_socks[MAX_UNIX_SOCKS];

int unix_sock_write(struct file *f, const void *buf, size_t size)
{
    unix_socket_t *us = (unix_socket_t *)f->private_data;
    if (!us || !buf)
        return -EINVAL;

    unix_socket_t *peer = us->peer;
    if (!peer)
        return -ENOTCONN;

    if (size == 0)
        return 0;

    // clamp to remaining space in peer buffer
    size_t space = sizeof(peer->buf) - peer->buf_len;
    if (space == 0)
        return -EAGAIN;   // or -ENOBUFS for now

    if (size > space)
        size = space;

    memcpy(peer->buf + peer->buf_len, buf, size);
    peer->buf_len += size;

    return (int)size;
}

int unix_sock_read(struct file *f, void *buf, size_t size)
{
    unix_socket_t *us = (unix_socket_t *)f->private_data;
    if (!us || !buf) return -EINVAL;
    if (us->listening) return -EINVAL;
    if (size == 0) return 0;

    if (us->buf_len == 0)
        return us->peer ? -EAGAIN : 0;      /* alive: try later; closed: EOF */

    if (size > us->buf_len) size = us->buf_len;
    memcpy(buf, us->buf, size);

    size_t remaining = us->buf_len - size;
    if (remaining) memmove(us->buf, us->buf + size, remaining);
    us->buf_len = remaining;
    return (int)size;
}

int unix_sock_ioctl(struct file *f, unsigned long req, void *arg)
{
    (void)f; (void)req; (void)arg;
    return -EINVAL;
}

int unix_fdq_pop(unix_socket_t *s, struct file **out);   /* prototype above this function */
static void unix_unregister_socket(unix_socket_t *us);

int unix_sock_close(struct file *f)
{
    unix_socket_t *us = (unix_socket_t *)f->private_data;
    if (!us) return 0;

    struct file *pf;
    while (unix_fdq_pop(us, &pf) == 0)
        VFS_PutFile(pf);

    /* un-accepted connections still queued on a listener */
    while (us->pending_head != us->pending_tail) {
        unix_socket_t *p = us->pending[us->pending_head];
        us->pending_head = (us->pending_head + 1) % 16;
        if (p->peer) p->peer->peer = NULL;
        kfree(p);
    }

    if (us->peer) us->peer->peer = NULL;      /* peer now sees EOF */
    unix_unregister_socket(us);               /* by pointer, not by path */
    kfree(us);
    f->private_data = NULL;
    return 0;
}

static void unix_unregister_socket(unix_socket_t *us)
{
    for (int i = 0; i < MAX_UNIX_SOCKS; ++i)
        if (g_unix_socks[i] == us) g_unix_socks[i] = NULL;
}

static int unix_can_read(struct file *f)
{
    unix_socket_t *us = (unix_socket_t *)f->private_data;
    if (!us)
        return 0;

    if (us->listening) {
        // readable only if accept() would succeed
        return us->pending_head != us->pending_tail;
    }

    // connected socket: readable if buffer has data
    return us->buf_len > 0 || us->fdq_head != us->fdq_tail || us->peer == NULL;
}

static int unix_can_write(struct file *f)
{
    unix_socket_t *us = (unix_socket_t *)f->private_data;
    if (!us)
        return 0;

    if (us->listening)
        return 0; // listening sockets are never writable

    // writable if buffer has space
    return us->buf_len < sizeof(us->buf);
}

static int unix_fdq_push(unix_socket_t *s, struct file *f)
{
    int next = (s->fdq_tail + 1) % 16;
    if (next == s->fdq_head) return -1;
    s->fdq[s->fdq_tail] = f;
    s->fdq_tail = next;
    return 0;
}

int unix_fdq_pop(unix_socket_t *s, struct file **out)
{
    if (s->fdq_head == s->fdq_tail) return -1;
    *out = s->fdq[s->fdq_head];
    s->fdq_head = (s->fdq_head + 1) % 16;
    return 0;
}

uint64_t sys_unix_sendmsg(uint64_t fd_arg, uint64_t msg_ptr_arg, uint64_t flags_arg)
{
    int fd = (int)fd_arg;
    (void)flags_arg;

    struct file *f = VFS_GetFile(fd);
    if (!f || f->fops != &unix_socket_fops)
        return (uint64_t)-EBADF;

    unix_socket_t *us = (unix_socket_t *)f->private_data;
    if (!us || !us->peer)
        return (uint64_t)-ENOTCONN;

    unix_socket_t *peer = us->peer;
    struct msghdr_k *msg = (struct msghdr_k *)msg_ptr_arg;

    // 1. data
    ssize_t total = 0;
    for (size_t i = 0; i < msg->msg_iovlen; ++i) {
        struct iovec_k *iov = &msg->msg_iov[i];
        if (!iov->iov_base || iov->iov_len == 0)
            continue;

        size_t space = sizeof(peer->buf) - peer->buf_len;
        if (space == 0)
            break;

        size_t n = iov->iov_len;
        if (n > space)
            n = space;

        memcpy(peer->buf + peer->buf_len, iov->iov_base, n);
        peer->buf_len += n;
        total += (ssize_t)n;

        if (n < iov->iov_len)
            break;
    }

    // 2. SCM_RIGHTS
    if (msg->msg_control && msg->msg_controllen >= sizeof(struct cmsghdr_k)) {
        struct cmsghdr_k *cmsg = (struct cmsghdr_k *)msg->msg_control;

        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
            size_t hdr_len = CMSG_ALIGN_K(sizeof(struct cmsghdr_k));
            if (cmsg->cmsg_len < hdr_len)
                return (uint64_t)-EINVAL;

            size_t data_len = cmsg->cmsg_len - hdr_len;
            int *fds = (int *)((char *)cmsg + hdr_len);
            int nfds = (int)(data_len / sizeof(int));

            for (int i = 0; i < nfds; ++i) {
                struct file *pf = VFS_GetFile(fds[i]);
                if (!pf) return (uint64_t)-EBADF;

                pf->refcount++;                          /* the in-flight message owns a ref */
                if (unix_fdq_push(peer, pf) < 0) {
                    VFS_PutFile(pf);
                    return (uint64_t)-ENOBUFS;
                }
            }
        }
    }

    return (uint64_t)total;
}

uint64_t sys_unix_recvmsg(uint64_t fd_arg, uint64_t msg_ptr_arg, uint64_t flags_arg)
{
    int fd = (int)fd_arg;
    (void)flags_arg;

    struct file *f = VFS_GetFile(fd);
    if (!f || f->fops != &unix_socket_fops)
        return (uint64_t)-EBADF;

    unix_socket_t *us = (unix_socket_t *)f->private_data;
    if (!us)
        return (uint64_t)-ENOTCONN;

    struct msghdr_k *msg = (struct msghdr_k *)msg_ptr_arg;

    // 1. data
    ssize_t total = 0;
    for (size_t i = 0; i < msg->msg_iovlen; ++i) {
        struct iovec_k *iov = &msg->msg_iov[i];
        if (!iov->iov_base || iov->iov_len == 0)
            continue;

        if (us->buf_len == 0)
            break;

        size_t n = iov->iov_len;
        if (n > us->buf_len)
            n = us->buf_len;

        memcpy(iov->iov_base, us->buf, n);

        size_t remaining = us->buf_len - n;
        if (remaining > 0)
            memmove(us->buf, us->buf + n, remaining);
        us->buf_len = remaining;

        total += (ssize_t)n;
        if (n < iov->iov_len)
            break;
    }

    msg->msg_flags = 0;
    int got = 0;

    // 2. SCM_RIGHTS receive
    if (msg->msg_control && msg->msg_controllen >= sizeof(struct cmsghdr_k)) {
        int available = (us->fdq_tail - us->fdq_head + 16) % 16;
        if (available > 0) {
            size_t max_fd_bytes = msg->msg_controllen - CMSG_ALIGN_K(sizeof(struct cmsghdr_k));
            int max_fds = (int)(max_fd_bytes / sizeof(int));
            if (max_fds <= 0) {
                msg->msg_controllen = 0;
                return (uint64_t)total == 0 ? -EAGAIN : (uint64_t)total;
            }

            int nfds = available;
            if (nfds > max_fds)
                nfds = max_fds;

            struct cmsghdr_k *cmsg = (struct cmsghdr_k *)msg->msg_control;
            size_t hdr_len = CMSG_ALIGN_K(sizeof(struct cmsghdr_k));
            int *fds = (int *)((char *)cmsg + hdr_len);

            for (int i = 0; i < nfds; ++i) {
                struct file *pf;
                if (unix_fdq_pop(us, &pf) < 0) break;

                int newfd = VFS_AllocFd();
                if (newfd < 0) {                         /* out of fds: drop the ref */
                    VFS_PutFile(pf);
                    break;
                }
                VFS_SetFd(newfd, pf);                    /* keeps the ref taken at send time */
                fds[got++] = newfd;
            }

            if (got > 0) 
            {
                size_t fd_bytes = got * sizeof(int);
                cmsg->cmsg_level = SOL_SOCKET;
                cmsg->cmsg_type  = SCM_RIGHTS;
                cmsg->cmsg_len   = CMSG_LEN_K(fd_bytes);
                msg->msg_controllen = CMSG_SPACE_K(fd_bytes);
            }
            else {
                msg->msg_controllen = 0;
            }
        } else {
            msg->msg_controllen = 0;
        }
    } else {
        msg->msg_controllen = 0;
    }

    if (total == 0 && got == 0)
    {
        return us->peer ? (uint64_t)-EAGAIN : 0;
    }
    return (uint64_t)total;
}


uint64_t sys_sendmsg(uint64_t fd_arg, uint64_t msg_ptr_arg, uint64_t flags_arg)
{
    int fd = (int)fd_arg;

    struct file *f = VFS_GetFile(fd);
    if (!f)
        return (uint64_t)-EBADF;

    // AF_UNIX stream socket
    if (f->fops == &unix_socket_fops) {
        return sys_unix_sendmsg(fd_arg, msg_ptr_arg, flags_arg);
    }

    // socketpair or other type
    return sys_sp_sendmsg(fd_arg, msg_ptr_arg, flags_arg);
}

uint64_t sys_recvmsg(uint64_t fd_arg, uint64_t msg_ptr_arg, uint64_t flags_arg)
{
    int fd = (int)fd_arg;

    struct file *f = VFS_GetFile(fd);
    if (!f)
        return (uint64_t)-EBADF;

    if (f->fops == &unix_socket_fops) {
        return sys_unix_recvmsg(fd_arg, msg_ptr_arg, flags_arg);
    }

    return sys_sp_recvmsg(fd_arg, msg_ptr_arg, flags_arg);
}

struct file_operations unix_socket_fops = {
    .open      = NULL,
    .close     = unix_sock_close,
    .read      = unix_sock_read,
    .write     = unix_sock_write,
    .ioctl     = unix_sock_ioctl,
    .readdir   = NULL,
    .stat      = NULL,
    .can_read  = unix_can_read,
    .can_write = unix_can_write,
};



static void unix_register_socket(unix_socket_t *us)
{
    for (int i = 0; i < MAX_UNIX_SOCKS; ++i) {
        if (!g_unix_socks[i]) {
            g_unix_socks[i] = us;
            return;
        }
    }
}

static unix_socket_t *unix_find_by_path(const char *path)
{
    for (int i = 0; i < MAX_UNIX_SOCKS; ++i) {
        unix_socket_t *us = g_unix_socks[i];
        if (us && strcmp(us->path, path) == 0)
        {
            log_info("SYS_SOCKET", "unix_find_by_path: path=%s -> us=%p listening=%u", path, us, us->listening);
            return us;
        }
    }
    log_info("SYS_SOCKET", "unix_find_by_path: path=%s -> NULL", path);
    return NULL;
}

static int copy_sockaddr_un(struct sockaddr_un *out, uint64_t uaddr, uint64_t addrlen)
{
    if (addrlen < 3 || addrlen > sizeof(*out))   /* family + at least 1 path byte */
        return -EINVAL;
    memset(out, 0, sizeof(*out));
    memcpy(out, (void *)(uintptr_t)uaddr, addrlen);   /* only what the caller gave us */
    if (out->sun_family != AF_UNIX)
        return -EINVAL;
    out->sun_path[sizeof(out->sun_path) - 1] = '\0';
    if (out->sun_path[0] == '\0')                 /* abstract socket: not supported */
        return -EINVAL;
    return 0;
}

uint64_t sys_socket(uint64_t domain, uint64_t type, uint64_t protocol)
{
    (void)protocol;

    if (domain == AF_INET) {
        if ((type & 0xf) != 1) return (uint64_t)-EINVAL;
        struct file *f = VFS_AllocFile();
        if (!f) return (uint64_t)-EMFILE;
        f->path = NULL; f->subpath = NULL; f->position = 0;
        f->refcount = 1; f->socketpair_side = 0;
        f->flags = (type & 0x800) ? O_NONBLOCK : 0;
        int r = inet_attach(f);
        if (r < 0) { f->fops->close(f); return (uint64_t)(int64_t)r; }
        int fd = VFS_AllocFd();
        if (fd < 0) { f->fops->close(f); return (uint64_t)(int64_t)fd; }
        VFS_SetFd(fd, f);
        return (uint64_t)fd;
    }


    if (domain != AF_UNIX || type != SOCK_STREAM)
        return (uint64_t)-EINVAL;

    unix_socket_t *us = kmalloc(sizeof(unix_socket_t));
    if (!us)
        return (uint64_t)-ENOMEM;

    memset(us, 0, sizeof(*us));
    log_info("SYS_SOCKET", "sys_socket: us=%p", us);

    struct file *f = VFS_AllocFile();
    if (!f) {
        kfree(us);
        return (uint64_t)-EMFILE;
    }

    f->path            = NULL;
    f->subpath         = NULL;
    f->fops            = &unix_socket_fops;
    f->private_data    = us;
    f->position        = 0;
    f->refcount        = 1;
    f->flags           = 0;
    f->socketpair_side = 0;
    f->flags           = (type & 0x800) ? O_NONBLOCK : 0;    /* SOCK_NONBLOCK */


    int fd = VFS_AllocFd();
    if (fd < 0) {
        unix_sock_close(f);
        return (uint64_t)fd;
    }

    VFS_SetFd(fd, f);
    return (uint64_t)fd;
}

uint64_t sys_bind(uint64_t fd, uint64_t addr_ptr, uint64_t addrlen)
{
    struct file *f = VFS_GetFile((int)fd);
    if (!f || f->fops != &unix_socket_fops)
        return (uint64_t)-EBADF;

    unix_socket_t *us = (unix_socket_t *)f->private_data;
    log_info("SYS_SOCKET", "sys_bind: fd=%d us=%p", (int)fd, us);
    if (!us)
        return (uint64_t)-EINVAL;


    struct sockaddr_un sun;
    int rc = copy_sockaddr_un(&sun, addr_ptr, addrlen);
    if (rc < 0) return (uint64_t)(int64_t)rc;

    size_t len = strnlen(sun.sun_path, sizeof(sun.sun_path));
    if (len == 0 || len >= sizeof(us->path))
        return (uint64_t)-EINVAL;

    // NEW: check if path already bound
    if (unix_find_by_path(sun.sun_path) != NULL) {
        log_info("SYS_SOCKET", "sys_bind: path %s already in use", sun.sun_path);
        return (uint64_t)-EADDRINUSE;
    }

    memcpy(us->path, sun.sun_path, len + 1);
    unix_register_socket(us);
    log_info("SYS_SOCKET", "sys_bind: registered path=%s us=%p", us->path, us);

    return 0;
}


uint64_t sys_listen(uint64_t fd, uint64_t backlog)
{
    (void)backlog; // we clamp to pending[16]

    struct file *f = VFS_GetFile((int)fd);
    if (!f || f->fops != &unix_socket_fops)
        return (uint64_t)-EBADF;

    unix_socket_t *us = (unix_socket_t *)f->private_data;
    log_info("SYS_SOCKET", "sys_listen: fd=%d us=%p before listening=%u", (int)fd, us, us ? us->listening : 0);
    if (!us)
        return (uint64_t)-EINVAL;

    us->listening = true;
    log_info("SYS_SOCKET", "sys_listen: fd=%d us=%p after listening=%u", (int)fd, us, us->listening);
    return 0;
}

uint64_t sys_connect(uint64_t fd, uint64_t addr_ptr, uint64_t addrlen)
{
    log_info("SYS_SOCKET", "sys_connect start fd = %ul addr_ptr = %ul addrlen = %ul",fd, addr_ptr, addrlen);

    struct file *f = VFS_GetFile((int)fd);
    if (f && inet_is_socket(f))
        return (uint64_t)(int64_t)inet_connect(f, (void *)(uintptr_t)addr_ptr, (int)addrlen);

    if (!f || f->fops != &unix_socket_fops)
        return (uint64_t)-EBADF;

    unix_socket_t *cli = (unix_socket_t *)f->private_data;
    if (!cli)
        return (uint64_t)-EINVAL;

    struct sockaddr_un sun;
    int rc = copy_sockaddr_un(&sun, addr_ptr, addrlen);
    if (rc < 0) return (uint64_t)(int64_t)rc;

    size_t len = strnlen(sun.sun_path, sizeof(sun.sun_path));
    if (len == 0 || len >= sizeof(cli->path))
        return (uint64_t)-EINVAL;

    unix_socket_t *srv = unix_find_by_path(sun.sun_path);
    if (!srv || !srv->listening)
        return (uint64_t)-ECONNREFUSED;

    int next = (srv->pending_tail + 1) % 16;
    if (next == srv->pending_head)
    {
        return (uint64_t)-ECONNREFUSED;
    }

    unix_socket_t *srv_side = kmalloc(sizeof(*srv_side));
    if (!srv_side)
    {
        return (uint64_t)-ENOMEM;
    }

    memset(srv_side, 0, sizeof(*srv_side));
    srv_side->peer = cli;  cli->peer = srv_side;
    srv_side->connected = cli->connected = true;
    srv->pending[srv->pending_tail] = srv_side;
    srv->pending_tail = next;

    log_info("SYS_SOCKET",
         "queued connection: head=%d tail=%d",
         srv->pending_head,
         srv->pending_tail);

    return 0;
}

uint64_t sys_accept(uint64_t fd, uint64_t addr_ptr, uint64_t addrlen_ptr)
{
    log_info("SYS_SOCKET", "sys_accept start fd = %ul addr_ptr = %ul addrlen_ptr = %ul",fd, addr_ptr, addrlen_ptr);
    (void)addr_ptr;
    (void)addrlen_ptr; // ignore peer address for now

    struct file *f = VFS_GetFile((int)fd);
    if (!f || f->fops != &unix_socket_fops)
    {
        log_info("SYS_SOCKET", "sys_accept  1 return");

        return (uint64_t)-EBADF;
    }

    unix_socket_t *srv = (unix_socket_t *)f->private_data;

    log_info("SYS_SOCKET", "sys_accept: fd=%d srv=%p listening=%u",
         (int)fd, srv, srv ? srv->listening : 0);

    if (!srv || !srv->listening)
    {
        log_info("SYS_SOCKET", "sys_accept  2 return");
        return (uint64_t)-EINVAL;
    }

    if (srv->pending_head == srv->pending_tail)
    {
        log_info("SYS_SOCKET", "sys_accept  3 return");
        return (uint64_t)-EAGAIN;
    }

    unix_socket_t *cli_side = srv->pending[srv->pending_head];
    srv->pending_head = (srv->pending_head + 1) % 16;

    struct file *f_cli = VFS_AllocFile();
    if (!f_cli)
    {
        log_info("SYS_SOCKET", "sys_accept  4 return");
        return (uint64_t)-EMFILE;
    }

    f_cli->path            = NULL;
    f_cli->subpath         = NULL;
    f_cli->fops            = &unix_socket_fops;
    f_cli->private_data    = cli_side;
    f_cli->position        = 0;
    f_cli->refcount        = 1;
    f_cli->flags           = 0;
    f_cli->socketpair_side = 0;

    int newfd = VFS_AllocFd();
    if (newfd < 0) {
        unix_sock_close(f_cli);
        log_info("SYS_SOCKET", "sys_accept  5 return");
        return (uint64_t)newfd;
    }

    VFS_SetFd(newfd, f_cli);
    log_info("SYS_SOCKET", "sys_accept  6 return");
    return (uint64_t)newfd;
}

uint64_t sys_accept4(uint64_t fd, uint64_t addr, uint64_t alen, uint64_t flags)
{
    uint64_t r = sys_accept(fd, addr, alen);
    if ((int64_t)r >= 0 && (flags & 0x800)) {
        struct file *nf = VFS_GetFile((int)r);
        if (nf) nf->flags |= O_NONBLOCK;
    }
    return r;
}

int unix_unbind_path(const char *path)
{
    for (int i = 0; i < MAX_UNIX_SOCKS; ++i) {
        unix_socket_t *us = g_unix_socks[i];
        if (us && strcmp(us->path, path) == 0) {
            g_unix_socks[i] = NULL;
            us->path[0] = '\0';
            return 0;
        }
    }
    return -ENOENT;
}

uint64_t sys_getsockopt(uint64_t fd_arg,
                        uint64_t level_arg,
                        uint64_t optname_arg,
                        uint64_t optval_arg,
                        uint64_t optlen_arg)
{
    int fd      = (int)fd_arg;
    int level   = (int)level_arg;
    int optname = (int)optname_arg;

    log_info("SOCKET",
             "getsockopt fd=%d level=%d opt=%d",
             fd,
             level,
             optname);

    struct file *f = VFS_GetFile(fd);
    if (!f)
        return (uint64_t)-EBADF;

    uint32_t *optlen = (uint32_t *)(uintptr_t)optlen_arg;
    if (!optlen)
        return (uint64_t)-EFAULT;

    uint32_t len = *optlen;

    switch (level)
    {
        case SOL_SOCKET:
        {
            switch (optname)
            {
                case SO_ERROR:
                {
                    if (len < sizeof(int))
                        return (uint64_t)-EINVAL;

                    int err = inet_is_socket(f) ? inet_so_error(f) : 0;

                    memcpy((void *)(uintptr_t)optval_arg,
                           &err,
                           sizeof(err));

                    *optlen = sizeof(int);

                    log_info("SOCKET",
                             "getsockopt SO_ERROR -> 0");

                    return 0;
                }
                case SO_PEERCRED: {
                    if (len < 12) return (uint64_t)-EINVAL;
                    struct { int32_t pid; uint32_t uid, gid; } uc = { 1, 0, 0 };
                    if (copy_to_user(optval_arg, &uc, sizeof(uc)) != 0) return (uint64_t)-EFAULT;
                    uint32_t n = sizeof(uc);
                    copy_to_user(optlen_arg, &n, sizeof(n));
                    return 0;
                }

                default:
                {
                    log_info("SOCKET",
                             "unsupported SOL_SOCKET opt=%d",
                             optname);

                    return (uint64_t)-ENOPROTOOPT; 
                }
            }
        }

        default:
        {
            log_info("SOCKET",
                     "unsupported level=%d opt=%d",
                     level,
                     optname);

            return 0;
        }
    }
}

static struct file *inet_fd(uint64_t fd)
{
    struct file *f = VFS_GetFile((int)fd);
    return (f && inet_is_socket(f)) ? f : NULL;
}

uint64_t sys_sendto(uint64_t fd, uint64_t buf, uint64_t len, uint64_t flags,
                    uint64_t addr, uint64_t alen)
{
    (void)flags; (void)addr; (void)alen;
    struct file *f = inet_fd(fd);
    if (!f) return (uint64_t)-EBADF;
    if (len > (1u << 20)) len = 1u << 20;
    return (uint64_t)(int64_t)f->fops->write(f, (const void *)(uintptr_t)buf, (size_t)len);
}

uint64_t sys_recvfrom(uint64_t fd, uint64_t buf, uint64_t len, uint64_t flags,
                      uint64_t addr, uint64_t alenp)
{
    (void)flags; (void)addr; (void)alenp;
    struct file *f = inet_fd(fd);
    if (!f) return (uint64_t)-EBADF;
    if (len > (1u << 20)) len = 1u << 20;
    return (uint64_t)(int64_t)f->fops->read(f, (void *)(uintptr_t)buf, (size_t)len);
}

uint64_t sys_shutdown(uint64_t fd, uint64_t how)
{
    struct file *f = inet_fd(fd);
    if (!f) return (uint64_t)-EBADF;
    return (uint64_t)(int64_t)inet_shutdown(f, (int)how);
}

uint64_t sys_setsockopt(uint64_t fd, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    (void)a; (void)b; (void)c; (void)d;
    return VFS_GetFile((int)fd) ? 0 : (uint64_t)-EBADF;
}

static uint64_t inet_name(uint64_t fd, uint64_t addr, uint64_t alenp, int peer)
{
    struct file *f = inet_fd(fd);
    if (!f) return (uint64_t)-EBADF;
    uint8_t tmp[16];
    int r = peer ? inet_getpeername(f, tmp) : inet_getsockname(f, tmp);
    if (r < 0) return (uint64_t)(int64_t)r;
    uint32_t *lp = (uint32_t *)(uintptr_t)alenp;
    uint32_t n = lp ? *lp : 16; if (n > 16) n = 16;
    memcpy((void *)(uintptr_t)addr, tmp, n);
    if (lp) *lp = 16;
    return 0;
}
uint64_t sys_getsockname(uint64_t fd, uint64_t a, uint64_t l) { return inet_name(fd, a, l, 0); }
uint64_t sys_getpeername(uint64_t fd, uint64_t a, uint64_t l) { return inet_name(fd, a, l, 1); }

uint64_t sys_luma_resolve_wrap(uint64_t name, uint64_t ip)
{
    return (uint64_t)sys_luma_resolve((const char *)(uintptr_t)name, (uint32_t *)(uintptr_t)ip);
}