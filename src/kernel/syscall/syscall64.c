#include "syscall64.h"
#include "syscall_common.h"
#include "syscall_numbers.h"
#include "debug.h"
#include "errno.h"
#include "arch/x86_64/msr.h"
#include "fs/sys_ftruncate.h"
#include "hal/process.h"
#include "sched.h"
#include "fork.h"
#include "syscall_frame.h"

extern void x64_syscall_entry(void);

#define IA32_EFER   0xC0000080
#define IA32_STAR   0xC0000081
#define IA32_LSTAR  0xC0000082
#define IA32_FMASK  0xC0000084

extern uint64_t syscall_next_rip;

void x64_SYSCALL_Initialize(void)
{
    uint64_t efer = rdmsr(IA32_EFER);
    efer |= (1ull << 0);              // SCE
    efer |= (1ull << 11);  // NXE (enable NX bit support)
    wrmsr(IA32_EFER, efer);

    uint16_t kernel_cs = 0x08;
    uint16_t user_cs   = 0x1B;

    uint64_t star =
        ((uint64_t)(user_cs - 0x10) << 48) |   // user base for SYSRET (we won't use it, but it's fine)
        ((uint64_t)kernel_cs        << 32);    // kernel CS for SYSCALL

    wrmsr(IA32_STAR,  star);
    wrmsr(IA32_LSTAR, (uint64_t)&x64_syscall_entry);

    uint64_t fmask = (1ull << 9) | (1ull << 8);  // IF, TF
    wrmsr(IA32_FMASK, fmask);
}
// kernel/syscall/syscall_dbg.c
volatile uint64_t dbg_saved_rip = 0;
volatile uint64_t dbg_saved_rsp = 0;
volatile uint64_t dbg_saved_rflags = 0;

volatile uint64_t dbg_return_rip = 0;
volatile uint64_t dbg_return_rsp = 0;
volatile uint64_t dbg_return_rflags = 0;

/* small hex conversion: writes "0x" + up to 16 hex digits, returns pointer to buffer end */
static char *u64_to_hex(char *buf, uint64_t v)
{
    static const char hex[] = "0123456789abcdef";
    char tmp[17];
    int i = 0;
    if (v == 0) {
        buf[0] = '0'; buf[1] = 'x'; buf[2] = '0'; buf[3] = '\0';
        return buf + 3;
    }
    while (v && i < 16) {
        tmp[i++] = hex[v & 0xF];
        v >>= 4;
    }
    char *p = buf;
    *p++ = '0'; *p++ = 'x';
    for (int j = i - 1; j >= 0; --j) {
        *p++ = tmp[j];
    }
    *p = '\0';
    return p;
}

/* Safe logger: build a single string and pass it as one argument to log_info */
__attribute__((used))
void log_syscall_return_safe(uint64_t rip, uint64_t rsp, uint64_t rflags)
{
    char buf[256];
    char *p = buf;

    /* marker */
    const char *marker = "LOG_HELPER_CALLED\n";
    for (const char *q = marker; *q; ++q) *p++ = *q;

    /* args line */
    const char *args_label = "args: rip=";
    for (const char *q = args_label; *q; ++q) *p++ = *q;
    p = u64_to_hex(p, rip);
    *p++ = ' ';
    const char *rsp_label = "rsp=";
    for (const char *q = rsp_label; *q; ++q) *p++ = *q;
    p = u64_to_hex(p, rsp);
    *p++ = ' ';
    const char *rflags_label = "rflags=";
    for (const char *q = rflags_label; *q; ++q) *p++ = *q;
    p = u64_to_hex(p, rflags);
    *p++ = '\n';

    /* dbg line (raw values stored by assembly) */
    const char *dbg_label = "dbg:  rip=";
    for (const char *q = dbg_label; *q; ++q) *p++ = *q;
    p = u64_to_hex(p, dbg_saved_rip);
    *p++ = ' ';
    for (const char *q = "rsp="; *q; ++q) *p++ = *q;
    p = u64_to_hex(p, dbg_saved_rsp);
    *p++ = ' ';
    for (const char *q = "rflags="; *q; ++q) *p++ = *q;
    p = u64_to_hex(p, dbg_saved_rflags);
    *p++ = '\n';

    /* Null-terminate and emit as a single string argument */
    *p = '\0';
    log_info("SYSCALL", "%s", buf);
}




void log_syscall_entry(uint64_t rip, uint64_t rsp, uint64_t nr)
{
    log_info("SYSCALL", "entry: user_rip=%#llx user_rsp=%#llx nr=%llu",
             (unsigned long long)rip,
             (unsigned long long)rsp,
             (unsigned long long)nr);
}


uint64_t syscall_dispatch(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                          uint64_t a3, uint64_t a4, uint64_t a5,
                          struct syscall_frame *frame)
{
    uint64_t r = do_syscall(nr, a0, a1, a2, a3, a4, a5, frame);
    g_poll_yields = 0;                 /* a process made progress */
    return r;
}

uint64_t do_syscall(uint64_t nr,
                          uint64_t a0,
                          uint64_t a1,
                          uint64_t a2,
                          uint64_t a3,
                          uint64_t a4,
                          uint64_t a5,
                          struct syscall_frame *frame)
{
    // log_info("SYSCALL", "do_syscall: nr=%llu a0=%llx a1=%llx a2=%llx a3=%llx a4=%llx a5=%llx",
    //          nr, a0, a1, a2, a3, a4, a5);

             
    switch (nr) {
    case SYS_write:
        return sys_write(a0, (const char *)a1, a2);

    // case SYS_exit:
    //     sys_exit(a0);
    //     __builtin_unreachable();

    case SYS_open:
        return sys_open((const char *)a0, a1, a2);

    case SYS_read:
        return sys_read(a0, (void *)a1, a2);

    case SYS_close:
        return sys_close(a0);

    case SYS_mmap:
        // log_info("SYSCALL", "SYS_mmap: nr=%llu a0=%llx a1=%llx a2=%llx a3=%llx a4=%llx a5=%llx",
        //      (unsigned long long)nr,
        //      (unsigned long long)a0,
        //      (unsigned long long)a1,
        //      (unsigned long long)a2,
        //      (unsigned long long)a3,
        //      (unsigned long long)a4,
        //      (unsigned long long)a5);
        return sys_mmap(a0, a1, a2, a3, a4, a5);

    case SYS_munmap:
        return sys_munmap(a0, a1);

    case SYS_mprotect:
        return sys_mprotect(a0, a1, a2);

    case SYS_brk:
        return sys_brk(a0);
    
    case SYS_poll:
        return sys_poll(a0, a1, a2);

    case SYS_stat:
    case SYS_lstat:
        return sys_stat(a0, a1);

    case SYS_fstat:
        return sys_fstat(a0, a1);

    case SYS_lseek:
        return sys_lseek(a0, a1, a2);

    case SYS_getdents:
       return sys_getdents(a0, a1, a2);

    case SYS_dup:
        return sys_dup(a0);

    case SYS_dup2:
        return sys_dup2(a0, a1);

    case SYS_fcntl:
        return sys_fcntl(a0, a1, a2);

    case SYS_pipe:
        return sys_pipe(a0);

    case SYS_klog:
        return sys_klog(a0);

    case SYS_clock_gettime:
        return sys_clock_gettime(a0, a1);

    case SYS_nanosleep:
        return sys_nanosleep(a0, a1);

    case SYS_socketpair:
        log_info("SYSCALL", "SYS_socketpair: nr=%llu a0=%llx a1=%llx a2=%llx a3=%llx",
            (unsigned long long)nr,
            (unsigned long long)a0,
            (unsigned long long)a1,
            (unsigned long long)a2,
            (unsigned long long)a3);
        return sys_socketpair((int)a0, (int)a1, (int)a2, (int *)a3);

    case SYS_sendmsg:
        return sys_sendmsg(a0, a1, a2);

    case SYS_recvmsg:
        return sys_recvmsg(a0, a1, a2);

    case SYS_memfd_create:
        return sys_memfd_create(a0, a1);

    case SYS_ftruncate:
        return sys_ftruncate(a0, a1);

    // case SYS_getpid: return sys_getpid();
    case SYS_getppid: return sys_getppid();
    case SYS_uname: return sys_uname((struct utsname*)a0);
    case SYS_getcwd: return sys_getcwd((char*)a0, a1);
    case SYS_madvise: return sys_madvise((void*)a0, a1, a2);


    // case SYS_set_tid_address: return sys_set_tid_address((int*)a0);
    case SYS_set_tid_address: {
        int ret = sys_set_tid_address((int*)a0);
        log_info("SYSCALL", "set_tid_address ret=%d", ret);

        // // TEMP HACK: force user RIP to main()
        // // We know from objdump that main is at 0x4000098f
        // current_process->regs.rip = 0x4000098f;
        return ret;   // <-- let userspace resume
    }

    case SYS_prlimit64: return sys_prlimit64(a0, a1, (void*)a2, (void*)a3);
    case SYS_getrandom: return sys_getrandom((void*)a0, a1, a2);
    // case SYS_exit_group: return sys_exit_group(a0);

    case SYS_arch_prctl:
    {
        uint64_t fs_before = rdmsr(MSR_FS_BASE);

        int ret = sys_arch_prctl(a0, a1);

        uint64_t fs_after = rdmsr(MSR_FS_BASE);


        log_info("SYSCALLDBG",
                "arch_prctl: code=%llu addr=%llu FS_BASE before=0x%llx after=0x%llx ret=%d",
                (unsigned long long)a0,
                (unsigned long long)a1,
                (unsigned long long)fs_before,
                (unsigned long long)fs_after,
                ret);

        return ret;
    }

    case SYS_ioctl: 
        return sys_ioctl((int)a0, (unsigned long)(uint32_t)a1, (unsigned long)a2);

    case SYS_readv:
        return sys_readv((int)a0, (const struct iovec *)a1, (int)a2);
        
    case SYS_writev:
        return sys_writev((int)a0, (const struct iovec*)a1, (int)a2);

    case SYS_socket:
        return sys_socket(a0, a1, a2);
    case SYS_bind:
        return sys_bind(a0, a1, a2);
    case SYS_listen:
        return sys_listen(a0, a1);
    case SYS_accept:
        return sys_accept(a0, a1, a2);
    case SYS_connect:
        return sys_connect(a0, a1, a2);

    case SYS_execve:
        return sys_execve(a0, a1, a2);

    case  SYS_getpriority:
        return sys_getpriority((int)a0, (int)a1);

    case SYS_getuid:  
        log_info("SYSCALL", "SYS_getuid, returnign hardcoded 0 for now");
        return sys_getuid();

    case SYS_getgid:  
        log_info("SYSCALL", "SYS_getgid, returnign hardcoded 0 for now");
        return sys_getgid();

    case SYS_geteuid: 
        log_info("SYSCALL", "SYS_geteuid, returnign hardcoded 0 for now");
        return sys_geteuid();

    case SYS_getegid: 
        log_info("SYSCALL", "SYS_getegid, returnign hardcoded 0 for now");
        return sys_getegid();


    case SYS_faccessat:
        return sys_faccessat((int)a0, (const char *)a1, (int)a2, (int)a3);

    case SYS_faccessat2:
        log_error("SYSCALL", "Tell libc this syscall is not implemented, please fall back");
        // Tell libc "this syscall is not implemented, please fall back"
        return -ENOSYS;

    case SYS_rt_sigaction:  
        return sys_rt_sigaction((int)a0,
                                      (const struct sigaction*)a1,
                                      (struct sigaction*)a2,
                                      (size_t)a3);
    case SYS_rt_sigprocmask: 
        return sys_rt_sigprocmask((int)a0,
                                        (const sigset_t*)a1,
                                        (sigset_t*)a2,
                                        (size_t)a3);
    case SYS_clone: 
        return sys_clone((unsigned long)a0,
                               (void*)a1,
                               (void*)a2,
                               (void*)a3,
                               (void*)a4);
    case SYS_tkill:
        return sys_tkill((int)a0, (int)a1);

    case SYS_eventfd2:
        return sys_eventfd2((unsigned int)a0, (int)a1);
        
    case SYS_epoll_create1: {
        long ret = sys_epoll_create1(a0);
        log_info("SYSCALL", "SYS_epoll_create1(flags=%llx) -> %ld (0x%lx)",
                (unsigned long long)a0, ret, (unsigned long long)ret);
        return ret;
    }

    case SYS_epoll_ctl:
        return sys_epoll_ctl(a0, a1, a2, a3);  // epfd, op, fd, event*

    case SYS_epoll_wait:
    case SYS_epoll_pwait:
    {
        return sys_epoll_wait(a0, a1, a2, a3); // epfd, events*, maxevents, timeout
    }

    case SYS_preadv:
        // preadv(fd, iov, vlen, offset)
        // flags = 0, unused = 0
        return sys_preadv2(a0, a1, a2, a3, 0, 0);

    case SYS_pwritev:
        // pwritev(fd, iov, vlen, offset)
        return sys_pwritev2(a0, a1, a2, a3, 0, 0);

    case SYS_preadv2:
        // preadv2(fd, iov, vlen, offset, flags)
        return sys_preadv2(a0, a1, a2, a3, a4, 0);

    case SYS_pwritev2:
        // pwritev2(fd, iov, vlen, offset, flags)
        return sys_pwritev2(a0, a1, a2, a3, a4, 0);


    case SYS_membarrier:
        return sys_membarrier((int)a0, (int)a1);

    case SYS_flock:
        return 0;

    case SYS_accept4:
        return sys_accept4(a0, a1, a2, a3);

    case SYS_getsockopt:
        return sys_getsockopt(a0, a1, a2, a3, a4);

    case SYS_fork:
    case SYS_vfork: 
        return sys_fork(frame);

    case SYS_spawn:
        return sys_spawn(a0, a1, a2, a3);

    case SYS_wait4:
        return sys_wait4((int)a0, a1, (int)a2, a3);

    case SYS_getpid:
    case SYS_gettid:
        return get_pid();

    // case SYS_getppid:
    //     return current_process->parent ? current_process->parent->pid : 0;

    case SYS_sched_yield:
        schedule();
        return 0;

    case SYS_ppoll:
        return sys_ppoll(a0, a1, a2, a3, a4);

    case SYS_exit:
    case SYS_exit_group:
        do_exit((int)a0);


    case SYS_rename:    return sys_rename((const char *)a0, (const char *)a1);
    case SYS_mkdir:     return sys_mkdir((const char *)a0, (uint32_t)a1);
    case SYS_rmdir:     return sys_rmdir((const char *)a0);
    case SYS_unlink:    return sys_unlink((const char *)a0);
    case SYS_mkdirat:   return sys_mkdirat((int)a0, (const char *)a1, (uint32_t)a2);
    case SYS_unlinkat:  return sys_unlinkat((int)a0, (const char *)a1, (int)a2);
    case SYS_renameat:  return sys_renameat((int)a0, (const char *)a1, (int)a2, (const char *)a3);
    case SYS_renameat2: return sys_renameat2((int)a0, (const char *)a1, (int)a2, (const char *)a3, (unsigned)a4);


    case SYS_sendto:       return sys_sendto(a0, a1, a2, a3, a4, a5);
    case SYS_recvfrom:     return sys_recvfrom(a0, a1, a2, a3, a4, a5);
    case SYS_shutdown:     return sys_shutdown(a0, a1);
    case SYS_setsockopt:   return sys_setsockopt(a0, a1, a2, a3, a4);
    case SYS_getsockname:  return sys_getsockname(a0, a1, a2);
    case SYS_getpeername:  return sys_getpeername(a0, a1, a2);
    case SYS_luma_resolve: return sys_luma_resolve_wrap(a0, a1);
    // case SYS_timerfd_create:
    //     return sys_timerfd_create((int)a0, (int)a1);

    // case SYS_timerfd_settime:
    //     return sys_timerfd_settime((int)a0, (int)a1, (const struct itimerspec*)a2, (struct itimerspec*)a3);

    // case SYS_signalfd4:
    //     return sys_signalfd4((int)a0, (const sigset_t*)a1, (size_t)a2, (int)a3);

    case SYS_test:
        log_info("SYSCALL", "TEST: a0=%llx a1=%llx a2=%llx a3=%llx a4=%llx a5=%llx",
                (unsigned long long)a0,
                (unsigned long long)a1,
                (unsigned long long)a2,
                (unsigned long long)a3,
                (unsigned long long)a4,
                (unsigned long long)a5);
        return 12345;
    }

    log_error("SYSCALL", "Unknown syscall %llu", (unsigned long long)nr);
    return -ENOSYS;
}