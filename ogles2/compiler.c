/*
 * The on-target shader compiler, seen from the library (plan section 8.4,
 * stage S2): v3dglslc running as a server process (v3dp/v3dglsl_port.h).
 *
 * The compiler is a separate program, not a library: it is Mesa built with
 * GCC 16 and libnix, ogles2 is GCC 6 and clib2, and a process keeps the two
 * C runtimes, Mesa's C++ static constructors and its 19 MB apart. It is
 * started on the first program the library has no binary for, stays
 * resident (its start costs about a second, a compile about 0.2 s on the
 * A1200), serves every program that uses the library one request at a
 * time, and is stopped when the library is expunged or a program calls
 * glReleaseShaderCompiler. It writes each program's .v3dp into the disk
 * cache, where the library then loads it like any other.
 */
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>
#include "ogles2_internal.h"
#include "backend.h"
#include "../v3dp/v3dglsl_port.h"

/* Where the compiler is looked for: installed, then beside the program
 * that uses the library (its drawer's libs/, then the drawer itself), so a
 * program can bring it when it is not installed. */
static const char *const compiler_where[] = {"LIBS:v3dglslc", "PROGDIR:libs/v3dglslc", "PROGDIR:v3dglslc"};
static char compiler_path[256]; /* the one found, as an absolute path ("" until then) */
#define COMPILER_STACK (4UL * 1024 * 1024) /* what the A1200 spike runs used */
#define START_TICKS    (60 * 50)           /* the first start reads 19 MB */

static BOOL server_up(void)
{
    BOOL up;
    Forbid();
    up = FindPort((STRPTR)V3DGLSL_PORT_NAME) != 0;
    Permit();
    return up;
}

/* An assign of that name exists (without the "insert volume" requester an
 * Open or Lock of a missing one would put up). */
static BOOL assign_exists(const char *name)
{
    struct DosList *dl = LockDosList(LDF_ASSIGNS | LDF_READ);
    BOOL found = FindDosEntry(dl, (STRPTR)name, LDF_ASSIGNS) != 0;
    UnLockDosList(LDF_ASSIGNS | LDF_READ);
    return found;
}

BOOL ogles2_cache_assigned(void)
{
    return assign_exists("OGLES2Cache");
}

static void make_dir(const char *path)
{
    BPTR l;
    if ((l = Lock((STRPTR)path, SHARED_LOCK)) != 0 || (l = CreateDir((STRPTR)path)) != 0)
        UnLock(l);
}

/* Where compiled programs go, those whose name begins with hex digit `d`:
 * OGLES2Cache:<compiler>/<d>/ if that assign exists (kept; the drawers may be
 * missing: ogles2_cache_make); else T: (until the next reboot). <compiler> is the compiler's
 * id (ogles2_compiler_id, 8 hex digits): a file made by another compiler, whose
 * faults this one may have fixed, is in a drawer of its own and never read for
 * this one (since 2026-12-28; before, the cache had to be emptied by hand). 16
 * drawers in it: a lookup in one of tens of thousands of files is slow. Without
 * a compiler OGLES2Cache: itself, where the files were before. Into `buf`
 * (OGLES2_CACHE_DIR bytes). ogles3's, 939f6ff. */
const char *ogles2_cache_dir(char *buf, char d)
{
    static BOOL told;
    ULONG id;
    if (!ogles2_cache_assigned())
        return "T:";
    if (!(id = ogles2_compiler_id()))
        return "OGLES2Cache:";
    ogles2_format(buf, OGLES2_CACHE_DIR, "OGLES2Cache:%08lx/", id);
    buf[21] = d;
    buf[22] = '/';
    buf[23] = 0;
    if (!told) {
        told = TRUE;
        ogles2_log("compiler: the cache is OGLES2Cache:%08lx/", id);
    }
    return buf;
}

/* Before a file `path` is written: its drawers made if they are ogles2_cache_dir's
 * and missing. Not at each lookup: that took 0.7 ms a link (2026-12-28). */
void ogles2_cache_make(const char *path)
{
    char dir[OGLES2_CACHE_DIR];
    int i;
    for (i = 0; i < 23; i++)
        if (!path[i] || (i < 12 && path[i] != "OGLES2Cache:"[i]))
            return;
    if (path[20] != '/' || path[22] != '/')
        return; /* the cache without drawers: no compiler */
    memcpy(dir, path, 22);
    dir[20] = 0;
    make_dir(dir);
    dir[20] = '/';
    dir[22] = 0;
    make_dir(dir);
}

/* The compiler (compiler_where's first): its size and build stamp, hashed
 * (never 0), or 0 when there is none. A shader record of a failed compile carries it, so
 * another compiler compiles that shader again (program.c). Not the file's
 * date: copying the same compiler again (as every A1200 test package does)
 * changes it. The size alone matched two different builds in M7 (19,538,220
 * bytes twice): the stamp ("$V3DGLSLC-STAMP:...$", build_m68k.sh) is in the
 * compiler's data hunk, which comes after its code, so the last 64 KB of
 * the file hold it. A compiler without one is known by its size. Found once
 * while the library is open. */
static ULONG compiler_id;

#define STAMP_TAIL 65536UL

/* FNV-1a over the stamp's text, from the file's tail; 0 if there is none. */
static ULONG stamp_hash(BPTR fh, ULONG size)
{
    static const char tag[] = "$V3DGLSLC-STAMP:";
    ULONG n = size < STAMP_TAIL ? size : STAMP_TAIL, i, k, h = 0;
    UBYTE *buf;
    LONG got;
    if (!n || !(buf = AllocVec(n, MEMF_ANY)))
        return 0;
    if (Seek(fh, -(LONG)n, OFFSET_END) >= 0 && (got = Read(fh, buf, (LONG)n)) > 0) {
        for (i = 0; i + sizeof(tag) - 1 < (ULONG)got && !h; i++) {
            if (memcmp(buf + i, tag, sizeof(tag) - 1))
                continue;
            h = 2166136261UL;
            for (k = i + sizeof(tag) - 1; k < (ULONG)got && buf[k] != '$'; k++)
                h = (h ^ buf[k]) * 16777619UL;
        }
    }
    FreeVec(buf);
    return h;
}

ULONG ogles2_compiler_id(void)
{
    struct Process *me = (struct Process *)FindTask(0);
    struct FileInfoBlock *fib;
    APTR win = 0;
    BPTR lock = 0, fh;
    ULONG id = 0, size = 0;
    unsigned i;
    if (compiler_id)
        return compiler_id;
    /* No requester for a missing file or drawer. PROGDIR: is the calling
     * program's (a task has none: LIBS: only). The one found is kept as an
     * absolute path: the server is started from it, and another program's
     * PROGDIR: would name another drawer. */
    if (me->pr_Task.tc_Node.ln_Type != NT_PROCESS)
        lock = Lock((STRPTR)compiler_where[0], ACCESS_READ);
    else {
        win = me->pr_WindowPtr;
        me->pr_WindowPtr = (APTR)-1;
        for (i = 0; i < sizeof(compiler_where) / sizeof(compiler_where[0]) && !lock; i++)
            lock = Lock((STRPTR)compiler_where[i], ACCESS_READ);
        me->pr_WindowPtr = win;
    }
    if (!lock)
        return 0;
    if (!NameFromLock(lock, (STRPTR)compiler_path, sizeof(compiler_path))) {
        UnLock(lock);
        compiler_path[0] = 0;
        return 0;
    }
    if ((fib = AllocDosObject(DOS_FIB, 0))) {
        if (Examine(lock, fib)) {
            size = (ULONG)fib->fib_Size;
            id = size * 2654435761UL;
        }
        FreeDosObject(DOS_FIB, fib);
    }
    if (size && (fh = OpenFromLock(lock))) {
        lock = 0; /* the file handle has it now */
        id ^= stamp_hash(fh, size);
        Close(fh);
    }
    if (lock)
        UnLock(lock);
    compiler_id = id ? id : 1;
    ogles2_log("compiler: %s, %lu bytes, id %08lx", (ULONG)compiler_path, size, compiler_id);
    return compiler_id;
}

BOOL ogles2_compiler_installed(void)
{
    return ogles2_compiler_id() != 0;
}

/* The compiler's execute bit, set if it is missing: files copied to the Amiga
 * from a PC or unpacked there often lose it, and the Shell then refuses to run
 * them. Looked at before the start, not after a failed one: SystemTagList with
 * SYS_Asynch succeeds once the Shell runs, so the refusal is never seen here,
 * only START_TICKS of silence. FALSE: missing, and it cannot be set (a
 * write-protected volume). In fib_Protection the bit SET means not executable. */
static BOOL make_executable(void)
{
    struct Process *me = (struct Process *)FindTask(0);
    struct FileInfoBlock *fib;
    APTR win = me->pr_WindowPtr;
    BPTR lock;
    LONG prot = 0; /* not readable here: the start is tried as it is */
    BOOL ok = TRUE;
    me->pr_WindowPtr = (APTR)-1; /* no "volume is write protected" requester */
    if ((fib = AllocDosObject(DOS_FIB, 0))) {
        if ((lock = Lock((STRPTR)compiler_path, ACCESS_READ))) {
            if (Examine(lock, fib))
                prot = fib->fib_Protection;
            UnLock(lock);
        }
        FreeDosObject(DOS_FIB, fib);
    }
    if (prot & FIBF_EXECUTE) {
        ok = SetProtection((STRPTR)compiler_path, prot & ~FIBF_EXECUTE) != 0;
        if (ok)
            ogles2_log("compiler: %s had no execute bit: set", (ULONG)compiler_path);
        else
            ogles2_log("compiler: %s has no execute bit and it could not be set (DOS error %ld)",
                       (ULONG)compiler_path, IoErr());
    }
    me->pr_WindowPtr = win;
    return ok;
}

static BOOL start_server(void)
{
    struct TagItem tags[6];
    char cmd[sizeof(compiler_path) + 16];
    BPTR in, out;
    LONG rc, t;
    if (!ogles2_compiler_id()) /* finds the compiler (compiler_path) */
        return FALSE;
    if (!make_executable())
        return FALSE;
    ogles2_format(cmd, sizeof(cmd), "\"%s\" SERVER", (ULONG)compiler_path);
    in = Open((STRPTR) "NIL:", MODE_OLDFILE);
    out = Open((STRPTR) "NIL:", MODE_NEWFILE);
    if (!in || !out) {
        if (in)
            Close(in);
        if (out)
            Close(out);
        return FALSE;
    }
    tags[0].ti_Tag = SYS_Input;    tags[0].ti_Data = (ULONG)in;
    tags[1].ti_Tag = SYS_Output;   tags[1].ti_Data = (ULONG)out;
    tags[2].ti_Tag = SYS_Asynch;   tags[2].ti_Data = TRUE;
    tags[3].ti_Tag = NP_StackSize; tags[3].ti_Data = COMPILER_STACK;
    tags[4].ti_Tag = NP_Name;      tags[4].ti_Data = (ULONG) "v3dglsl compiler";
    tags[5].ti_Tag = TAG_DONE;
    rc = SystemTagList((STRPTR)cmd, tags);
    if (rc == -1) { /* not started: the handles are still ours */
        Close(in);
        Close(out);
        ogles2_log("compiler: %s could not be started", (ULONG)compiler_path);
        return FALSE;
    }
    for (t = 0; t < START_TICKS; t += 5) {
        if (server_up()) {
            ogles2_log("compiler: started (%ld s)", t / 50);
            return TRUE;
        }
        Delay(5);
    }
    ogles2_log("compiler: %s did not answer within %ld s", (ULONG)compiler_path, (LONG)START_TICKS / 50);
    return FALSE;
}

/* ---- the disk cache's size ----
 * Every program compiled leaves its files there and nothing else removes them: a
 * drawer that grows without end makes each new file slower to create (a dEQP run's
 * made a 3 ms compile take 260 ms; an ogles3 run's reached a million files). Once
 * a library's load, before its first compile: over CACHE_MAX_FILES files or
 * ENV:OGLES2/CacheKB kilobytes (CACHE_KB; 0: no limit), the oldest go until the
 * cache is at 3/4 of both. Only this library's own files (24 hex digits and one of
 * its extensions); never PROGDIR:. A file removed is compiled again if it is needed.
 * Bounded, so a first compile never waits long: CACHE_MAX_SCAN files are looked at
 * and CACHE_MAX_DELETE removed, the next load going on from there. In OGLES2Cache:
 * it looks through every compiler's drawer (<id>/<d>/) and at the files beside them,
 * from before those drawers: what this compiler did not make goes first. */
#define CACHE_KB         (64UL * 1024)
#define CACHE_MAX_FILES  8192UL
#define CACHE_MAX_SCAN   16384UL
#define CACHE_MAX_DELETE 2048UL
#define CACHE_MAX_IDS    32UL   /* compilers' drawers looked through */
#define CACHE_OWN        0x80000000UL /* in a file's age: this compiler's (dates reach it in 2046) */

struct cache_file
{
    ULONG age, size;
    UBYTE where;    /* 0: the cache's own drawer; else 1 + the number of its compiler's */
    char name[31];
};

struct cache_list
{
    struct cache_file *f;
    ULONG n, kb;
    ULONG ids, id[CACHE_MAX_IDS];
};

static BOOL cache_trimmed;

static BOOL cache_file_name(const char *n)
{
    static const char *const ext[] = {".v3dp", ".v3dw", ".v3da", ".v3ds", ".vc4p", ".vc4k"};
    ULONG i;
    for (i = 0; i < 24; i++)
        if (!((n[i] >= '0' && n[i] <= '9') || (n[i] >= 'a' && n[i] <= 'f')))
            return FALSE;
    for (i = 0; i < sizeof(ext) / sizeof(ext[0]); i++)
        if (!memcmp(n + 24, ext[i], 6)) /* with its end: no C library's strcmp here */
            return TRUE;
    return FALSE;
}

static ULONG cache_limit_kb(void)
{
    char var[16];
    ULONG v = 0, i;
    if (GetVar((STRPTR) "OGLES2/CacheKB", (STRPTR)var, sizeof(var), GVF_GLOBAL_ONLY) <= 0)
        return CACHE_KB;
    for (i = 0; var[i] >= '0' && var[i] <= '9'; i++)
        v = v * 10 + (ULONG)(var[i] - '0');
    return i ? v : CACHE_KB;
}

/* A compiler's drawer: 8 hex digits, nothing more; its id, 0 if it is none.
 * In capitals as exec's RawDoFmt writes %lx (the file system takes both). */
static ULONG cache_id_name(const char *n)
{
    ULONG id = 0, i;
    for (i = 0; i < 8; i++) {
        if (n[i] >= '0' && n[i] <= '9')
            id = id << 4 | (ULONG)(n[i] - '0');
        else if (n[i] >= 'a' && n[i] <= 'f')
            id = id << 4 | (ULONG)(n[i] - 'a' + 10);
        else if (n[i] >= 'A' && n[i] <= 'F')
            id = id << 4 | (ULONG)(n[i] - 'A' + 10);
        else
            return 0;
    }
    return n[8] ? 0 : id;
}

/* The library's files in one drawer, into `c`; with `ids` the compilers' drawers in it too. */
static void cache_scan(struct cache_list *c, struct FileInfoBlock *fib, const char *path, UBYTE where, ULONG own, BOOL ids)
{
    BPTR lock = Lock((STRPTR)path, ACCESS_READ);
    ULONG id;
    if (!lock)
        return;
    if (Examine(lock, fib))
        while (c->n < CACHE_MAX_SCAN && ExNext(lock, fib)) {
            const char *name = (const char *)fib->fib_FileName;
            struct cache_file *f = &c->f[c->n];
            if (fib->fib_DirEntryType >= 0) {
                if (ids && c->ids < CACHE_MAX_IDS && (id = cache_id_name(name)) != 0)
                    c->id[c->ids++] = id;
                continue;
            }
            if (!cache_file_name(name))
                continue;
            f->age = own | ((ULONG)fib->fib_Date.ds_Days * 86400UL + (ULONG)fib->fib_Date.ds_Minute * 60UL +
                            (ULONG)fib->fib_Date.ds_Tick / TICKS_PER_SECOND);
            f->size = (ULONG)fib->fib_Size;
            f->where = where;
            strcpy(f->name, name);
            c->kb += (f->size + 1023) / 1024;
            c->n++;
        }
    UnLock(lock);
}

/* The drawer of a compiler's files that begin with digit d (0: that of them all). */
static void cache_id_dir(char *path, ULONG id, char d)
{
    ogles2_format(path, OGLES2_CACHE_DIR, "OGLES2Cache:%08lx", id);
    if (d) {
        path[20] = '/';
        path[21] = d;
        path[22] = 0;
    }
}

static void cache_trim_now(ULONG limit_kb)
{
    static const char digits[] = "0123456789abcdef";
    const char *dir = ogles2_cache_assigned() ? "OGLES2Cache:" : "T:";
    struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, 0);
    struct cache_list *c = AllocVec(sizeof(*c), MEMF_ANY | MEMF_CLEAR);
    struct cache_file *f = AllocVec(CACHE_MAX_SCAN * sizeof(*f), MEMF_ANY);
    ULONG n, kb, keep_files = CACHE_MAX_FILES / 4 * 3, keep_kb = limit_kb / 4 * 3, gap, i, j, gone = 0, gone_kb = 0;
    char path[OGLES2_CACHE_DIR + 32];
    if (fib && c && f) {
        BOOL assigned = dir[0] == 'O';
        c->f = f;
        cache_scan(c, fib, dir, 0, assigned ? 0 : CACHE_OWN, assigned);
        for (i = 0; i < c->ids; i++)
            for (j = 0; j < 16; j++) {
                cache_id_dir(path, c->id[i], digits[j]);
                cache_scan(c, fib, path, (UBYTE)(i + 1), c->id[i] == compiler_id ? CACHE_OWN : 0, FALSE);
            }
        n = c->n;
        kb = c->kb;
        if (n > CACHE_MAX_FILES || kb > limit_kb) {
            /* oldest first (Shell's sort: no C library here) */
            for (gap = n / 2; gap; gap /= 2)
                for (i = gap; i < n; i++) {
                    struct cache_file t = f[i];
                    for (j = i; j >= gap && f[j - gap].age > t.age; j -= gap)
                        f[j] = f[j - gap];
                    f[j] = t;
                }
            for (i = 0; i < n && gone < CACHE_MAX_DELETE && (n - gone > keep_files || kb - gone_kb > keep_kb); i++) {
                if (f[i].where) {
                    cache_id_dir(path, c->id[f[i].where - 1], f[i].name[0]);
                    strcat(path, "/");
                } else
                    strcpy(path, dir);
                strcat(path, f[i].name);
                if (DeleteFile((STRPTR)path)) { /* a file in use stays */
                    gone++;
                    gone_kb += (f[i].size + 1023) / 1024;
                }
            }
            ogles2_log("compiler: the cache %s held %ld files, %ld KB (limit %ld KB): the %ld oldest removed, %ld KB",
                       (ULONG)dir, n, kb, limit_kb, gone, gone_kb);
            /* another compiler's drawers, those now empty (a full one stays: DOS refuses) */
            for (i = 0; i < c->ids; i++)
                if (c->id[i] != compiler_id) {
                    for (j = 0; j < 16; j++) {
                        cache_id_dir(path, c->id[i], digits[j]);
                        DeleteFile((STRPTR)path);
                    }
                    cache_id_dir(path, c->id[i], 0);
                    DeleteFile((STRPTR)path);
                }
        }
    }
    if (f)
        FreeVec(f);
    if (c)
        FreeVec(c);
    if (fib)
        FreeDosObject(DOS_FIB, fib);
}

/* Once a load: the first compile looks. No requester for a cache that is gone. */
static void cache_trim(void)
{
    struct Process *me = (struct Process *)FindTask(0);
    ULONG limit;
    APTR win;
    ObtainSemaphore(&OGLES2LibBase->compiler_lock);
    if (!cache_trimmed) {
        cache_trimmed = TRUE;
        win = me->pr_WindowPtr;
        me->pr_WindowPtr = (APTR)-1;
        if ((limit = cache_limit_kb()) != 0)
            cache_trim_now(limit);
        me->pr_WindowPtr = win;
    }
    ReleaseSemaphore(&OGLES2LibBase->compiler_lock);
}

/* Sends `r` to the server; FALSE if there is none. */
static BOOL send(struct V3DGLSLRequest *r)
{
    struct MsgPort *port;
    Forbid();
    if ((port = FindPort((STRPTR)V3DGLSL_PORT_NAME)))
        PutMsg(port, &r->msg);
    Permit();
    return port != 0;
}

/* One request, start to reply: FALSE if the compiler could not be run;
 * else *result is the server's. */
static BOOL request(ULONG op, const char *vs, const char *fs, const char *bindings, const char *path,
                    const void *keys, ULONG keys_size, char *log, ULONG log_size, LONG *result)
{
    struct V3DGLSLRequest r;
    struct MsgPort *reply;
    struct DateStamp t0, t1;
    BOOL sent;

    if (log_size)
        log[0] = 0;
    cache_trim();
    if (path)
        ogles2_cache_make(path); /* the server writes it */
    if (!(reply = CreateMsgPort()))
        return FALSE;
    memset(&r, 0, sizeof(r));
    r.msg.mn_Node.ln_Type = NT_MESSAGE;
    r.msg.mn_Length = sizeof(r);
    r.msg.mn_ReplyPort = reply;
    r.version = V3DGLSL_VERSION;
    if (ogles2_backend->device != V3DGLSL_DEVICE_V3D42) {
        /* another GPU (the Pi 3): the request names it (V3DGLSL_VERSION_DEVICE);
         * the Pi 4's stays version 1, as since 1.0 */
        r.version = V3DGLSL_VERSION_DEVICE;
        r.device = ogles2_backend->device;
        r.vc4_keys = keys;
        r.vc4_keys_size = keys_size;
    }
    r.op = op;
    r.vs = vs;
    r.fs = fs;
    r.out_path = path;
    r.bindings = bindings;
    r.log = log;
    r.log_size = log_size;
    r.result = 2;

    DateStamp(&t0);
    /* Two programs may start it at once; the second server leaves again. */
    ObtainSemaphore(&OGLES2LibBase->compiler_lock);
    sent = send(&r) || (start_server() && send(&r));
    ReleaseSemaphore(&OGLES2LibBase->compiler_lock);
    if (!sent) {
        DeleteMsgPort(reply);
        return FALSE;
    }
    /* Wait for the reply, giving up if the server disappears (it replies to
     * everything queued when it quits, so only a crash loses a request). */
    while (!GetMsg(reply)) {
        if (!server_up()) {
            Delay(5);
            if (GetMsg(reply))
                break;
            ogles2_log("compiler: the server went away during a compile");
            DeleteMsgPort(reply); /* r is lost with it; the server cannot use it */
            return FALSE;
        }
        Delay(1);
    }
    DeleteMsgPort(reply);
    DateStamp(&t1);
    ogles2_log("compiler: %s %s in %ld ms%s%s", (ULONG)(op == V3DGLSL_COMPILE ? "shader" : "program"),
               (ULONG)(r.result ? "failed" : "compiled"),
               ((t1.ds_Days - t0.ds_Days) * 86400L * 50 + (t1.ds_Minute - t0.ds_Minute) * 3000L +
                (t1.ds_Tick - t0.ds_Tick)) * 20,
               (ULONG)(path ? ", " : ""), (ULONG)(path ? path : ""));
    *result = r.result;
    return TRUE;
}

BOOL ogles2_compile_program(const char *vs, const char *fs, const char *path, char *log,
                            ULONG log_size)
{
    LONG result;
    return request(V3DGLSL_LINK, vs, fs, 0, path, 0, 0, log, log_size, &result) && result == 0;
}

BOOL ogles2_compile_program_keys(const char *vs, const char *fs, const char *bindings, const char *path,
                                 const void *keys, ULONG keys_size, char *log, ULONG log_size)
{
    LONG result;
    return request(bindings ? V3DGLSL_LINK_BOUND : V3DGLSL_LINK, vs, fs, bindings, path, keys, keys_size, log,
                   log_size, &result) &&
           result == 0;
}

/* As ogles2_compile_program, with glBindAttribLocation's bindings applied
 * before the link (aliased attributes). A compiler older than
 * V3DGLSL_LINK_BOUND refuses the request (result 3). */
BOOL ogles2_compile_program_bound(const char *vs, const char *fs, const char *bindings, const char *path,
                                  char *log, ULONG log_size)
{
    LONG result;
    return request(V3DGLSL_LINK_BOUND, vs, fs, bindings, path, 0, 0, log, log_size, &result) && result == 0;
}

/* The variants for samplers that return 32 bits (the program's .v3dw). A
 * compiler older than V3DGLSL_LINK32 refuses the request (result 3). */
BOOL ogles2_compile_program_wide(const char *vs, const char *fs, const char *path, char *log,
                                 ULONG log_size)
{
    LONG result;
    return request(V3DGLSL_LINK32, vs, fs, 0, path, 0, 0, log, log_size, &result) && result == 0;
}

/* The alpha-to-coverage variants (the program's .v3da). A compiler older
 * than V3DGLSL_LINK_A2C refuses the request (result 3). */
BOOL ogles2_compile_program_a2c(const char *vs, const char *fs, const char *path, char *log,
                                ULONG log_size)
{
    LONG result;
    return request(V3DGLSL_LINK_A2C, vs, fs, 0, path, 0, 0, log, log_size, &result) && result == 0;
}

int ogles2_compile_shader(BOOL fragment, const char *src, char *log, ULONG log_size)
{
    LONG result;
    if (!request(V3DGLSL_COMPILE, fragment ? 0 : src, fragment ? src : 0, 0, 0, 0, 0, log, log_size, &result))
        return -1;
    return result == 0 ? 1 : result == 1 ? 0 : -1;
}

/* Stops the server without waiting (also from LibExpunge, under Forbid):
 * a QUIT without a reply port belongs to the server, which frees it. */
void ogles2_compiler_stop(void)
{
    struct V3DGLSLRequest *r = AllocVec(sizeof(*r), MEMF_PUBLIC | MEMF_CLEAR);
    if (!r)
        return;
    r->msg.mn_Node.ln_Type = NT_MESSAGE;
    r->msg.mn_Length = sizeof(*r);
    r->version = V3DGLSL_VERSION;
    r->op = V3DGLSL_QUIT;
    if (!send(r))
        FreeVec(r);
}

void ogles2_glReleaseShaderCompiler(struct OGLES2Context *ctx)
{
    if (ogles2_context_valid(ctx))
        ogles2_compiler_stop(); /* started again by the next program without a binary */
}
