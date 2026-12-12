#include "codec.h"
#include <stdio.h>

static int output_fd = -1;
int worker_output_fd(void) { return output_fd; }

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <fcntl.h>
#include <io.h>
#include <wchar.h>

static volatile LONG interrupted;

static BOOL WINAPI console_control(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) return FALSE;
    InterlockedExchange(&interrupted, 2);
    return TRUE;
}

int cancel_signal(void) { return (int)InterlockedCompareExchange(&interrupted, 0, 0); }
int watch_interrupts(void) { return SetConsoleCtrlHandler(console_control, TRUE) != 0; }

static void job_name(wchar_t buf[40], uint64_t nonce) {
    static const wchar_t prefix[] = L"Local\\ctkimg-";
    static const wchar_t hex[] = L"0123456789abcdef";
    size_t i = 0;
    for (; prefix[i]; ++i) buf[i] = prefix[i];
    for (int s = 60; s >= 0; s -= 4) buf[i++] = hex[(nonce >> s) & 15];
    buf[i] = 0;
}

void *create_worker_job(uint64_t nonce) {
    wchar_t name[40];
    job_name(name, nonce);
    HANDLE job = CreateJobObjectW(NULL, name);
    if (!job) return NULL;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(job);
        SetLastError(ERROR_ALREADY_EXISTS);
        return NULL;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
        JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_PROCESS_TIME |
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart = 600000000;
    limits.ProcessMemoryLimit = 768UL * 1024 * 1024;
    if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return job;
    DWORD error = GetLastError();
    CloseHandle(job);
    SetLastError(error);
    return NULL;
}

int attach_worker_job(void *job, void *worker) { return AssignProcessToJobObject(job, worker) != 0; }
void drop_worker_job(void *job) { CloseHandle(job); }

int worker_limits(uint32_t parent, uint64_t nonce) {
    (void)parent;
    wchar_t name[40];
    job_name(name, nonce);
    for (int i = 0; i < 200; ++i) {
        HANDLE job = OpenJobObjectW(JOB_OBJECT_QUERY, FALSE, name);
        if (!job) return 0;
        BOOL member = FALSE;
        BOOL ok = IsProcessInJob(GetCurrentProcess(), job, &member);
        CloseHandle(job);
        if (!ok) return 0;
        if (member) return 1;
        Sleep(5);
    }
    return 0;
}

int random_id(void *out) {
    return BCryptGenRandom(NULL, out, 8, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

void *create_private_file(const wchar_t *path) {
    union { TOKEN_USER user; BYTE bytes[256]; } identity;
    union { ACL acl; BYTE bytes[256]; } access;
    SECURITY_DESCRIPTOR sd;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), &sd, FALSE };
    DWORD bytes;
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return NULL;
    BOOL ok = GetTokenInformation(token, TokenUser, &identity, sizeof(identity), &bytes);
    DWORD error = GetLastError();
    CloseHandle(token);
    if (!ok) {
        SetLastError(error);
        return NULL;
    }
    if (!InitializeAcl(&access.acl, sizeof(access), ACL_REVISION) ||
        !AddAccessAllowedAce(&access.acl, ACL_REVISION, FILE_ALL_ACCESS, identity.user.User.Sid) ||
        !InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&sd, TRUE, &access.acl, FALSE) ||
        !SetSecurityDescriptorControl(&sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) return NULL;
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    return file == INVALID_HANDLE_VALUE ? NULL : file;
}

int worker_input_header(unsigned char *out, unsigned len) {
    intptr_t a = _get_osfhandle(0), b = _get_osfhandle(1);
    if (a == -1 || b == -1) return -1;
    HANDLE input = (HANDLE)a, result = (HANDLE)b;
    BY_HANDLE_FILE_INFORMATION i, o;
    if (GetFileType(input) != FILE_TYPE_DISK || GetFileType(result) != FILE_TYPE_DISK ||
        !GetFileInformationByHandle(input, &i) || !GetFileInformationByHandle(result, &o) ||
        ((i.dwFileAttributes | o.dwFileAttributes) & FILE_ATTRIBUTE_DIRECTORY) ||
        i.nFileSizeHigh || i.nFileSizeLow > CTK_MAX_INPUT || o.nFileSizeHigh || o.nFileSizeLow ||
        (i.dwVolumeSerialNumber == o.dwVolumeSerialNumber && i.nFileIndexHigh == o.nFileIndexHigh &&
         i.nFileIndexLow == o.nFileIndexLow)) return -1;
    if (_setmode(0, _O_BINARY) < 0 || _setmode(1, _O_BINARY) < 0 ||
        _lseeki64(0, 0, SEEK_SET) < 0) return -1;
    int n = _read(0, out, len);
    if (n < 0 || _lseeki64(0, 0, SEEK_SET) < 0) return -1;
    int saved = _dup(1);
    if (saved < 0) return -1;
    int sink = _open("NUL", _O_WRONLY | _O_BINARY | _O_NOINHERIT);
    int ok = sink >= 0 && _dup2(sink, 1) == 0;
    if (sink >= 0) _close(sink);
    if (!ok || !SetStdHandle(STD_OUTPUT_HANDLE, (HANDLE)_get_osfhandle(1))) {
        _close(saved);
        return -1;
    }
    output_fd = saved;
    return n;
}

#else
#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <time.h>
#else
#error unsupported OS
#endif

static int lower(int resource, rlim_t ceiling) {
    struct rlimit r;
    if (getrlimit(resource, &r) != 0) return 0;
    if (r.rlim_cur > ceiling) r.rlim_cur = ceiling;
    if (r.rlim_max > ceiling) r.rlim_max = ceiling;
    return setrlimit(resource, &r) == 0;
}

static volatile sig_atomic_t interrupted;
static void mark_interrupted(int signo) { interrupted = signo; }
int cancel_signal(void) { return interrupted; }
int watch_interrupts(void) {
    struct sigaction act = {0}, old;
    const int signals[] = {SIGINT, SIGTERM, SIGHUP};
    act.sa_handler = mark_interrupted;
    sigemptyset(&act.sa_mask);
    act.sa_flags = SA_RESTART;
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
        if (sigaction(signals[i], NULL, &old) != 0) return 0;
        if (old.sa_handler != SIG_IGN && sigaction(signals[i], &act, NULL) != 0) return 0;
    }
    return 1;
}

#ifdef __APPLE__
static void *watch_parent(void *expected) {
    const struct timespec interval = {0, 50000000};
    while (getppid() == (pid_t)(uintptr_t)expected) nanosleep(&interval, NULL);
    _exit(1);
}
#endif

int worker_limits(uint32_t parent, uint64_t nonce) {
    (void)nonce;
    if (parent <= 1 || (uint32_t)getppid() != parent) return 0;
#ifdef __linux__
    if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || (uint32_t)getppid() != parent ||
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return 0;
#endif
    if (!lower(RLIMIT_CORE, 0) || !lower(RLIMIT_AS, 768UL * 1024 * 1024) ||
        !lower(RLIMIT_CPU, 60) || !lower(RLIMIT_FSIZE, CTK_MAX_INPUT)) return 0;
#ifdef __APPLE__
    pthread_t monitor;
    if (pthread_create(&monitor, NULL, watch_parent, (void *)(uintptr_t)parent) != 0) return 0;
    if (pthread_detach(monitor) != 0 || (uint32_t)getppid() != parent) return 0;
#endif
    return 1;
}

int input_nonblocking_flag(void) { return O_NONBLOCK; }

int worker_input_header(unsigned char *out, unsigned len) {
    struct stat i, o;
    int ri = fcntl(0, F_GETFL), ro = fcntl(1, F_GETFL);
    if (ri < 0 || ro < 0 || (ri & O_ACCMODE) != O_RDONLY || (ro & O_ACCMODE) == O_RDONLY ||
        fstat(0, &i) || fstat(1, &o) || !S_ISREG(i.st_mode) || !S_ISREG(o.st_mode) ||
        (i.st_dev == o.st_dev && i.st_ino == o.st_ino) || i.st_size < 0 ||
        (uint64_t)i.st_size > CTK_MAX_INPUT || o.st_size != 0) return -1;
    int n = (int)pread(0, out, len, 0);
    if (n < 0) return -1;
    int saved = fcntl(1, F_DUPFD_CLOEXEC, 3);
    if (saved < 0) return -1;
    int sink = open("/dev/null", O_WRONLY | O_CLOEXEC);
    int ok = sink >= 0 && dup2(sink, 1) >= 0;
    if (sink >= 0) close(sink);
    if (!ok) {
        close(saved);
        return -1;
    }
    output_fd = saved;
    return n;
}
#endif
