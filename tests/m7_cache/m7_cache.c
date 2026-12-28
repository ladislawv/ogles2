/*
 * The disk cache's size (ogles2/compiler.c, cache_trim): the first compile of a
 * library's load removes the oldest of its own files when the cache is over
 * ENV:OGLES2/CacheKB, down to 3/4 of it, and touches nothing else.
 *   usage: m7_cache TRIM      100 files of 1 KB, the limit 64 KB (Run-M1 sets it):
 *                             the 52 oldest go, the rest and the others stay; files
 *                             added after the first compile stay this load
 *          m7_cache NOLIMIT   ENV:OGLES2/CacheKB 0: 100 more of them all stay
 *          m7_cache UNDER     30 files of 1 KB, under the limit: they all stay
 *          m7_cache OTHER     60 old files in the compiler's own drawer, 60 newer ones in
 *                             another compiler's, the limit 64 KB: the other's go first,
 *                             its drawer with them, then the oldest of its own
 *          m7_cache DRAWER    a compile leaves its files in OGLES2Cache:<id>/<digit>/, the
 *                             next link of the same sources reads them there; a file from
 *                             before those drawers is not read (the same name, no program)
 * The library must be freshly loaded (Avail FLUSH), and OGLES2Cache: assigned to an
 * empty drawer of this test's (Run-M1). Each compiles a program of its own: its
 * sources differ, so that no earlier run's file answers it.
 *
 * MIT licence (LICENSE).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <exec/types.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/ogles2.h>

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok)
        failures++;
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
}

/* A file of the cache's kind, its date `age` days back (the larger, the older). */
static const char *in_drawer = ""; /* "<id>/0/": the fakes' names begin with 0 */
static int make_fake(int series, int i, int age, const char *suffix)
{
    char path[64];
    static char kb[1024];
    struct DateStamp d;
    BPTR f;
    int ok;
    sprintf(path, "OGLES2Cache:%s%012x%012x%s", in_drawer, series, i, suffix);
    if (!(f = Open((STRPTR)path, MODE_NEWFILE)))
        return 0;
    ok = Write(f, kb, sizeof(kb)) == (LONG)sizeof(kb);
    Close(f);
    DateStamp(&d);
    d.ds_Days -= age;
    return ok && SetFileDate((STRPTR)path, &d);
}

static int fake_exists(int series, int i)
{
    char path[64];
    BPTR l;
    sprintf(path, "OGLES2Cache:%s%012x%012x.vc4p", in_drawer, series, i);
    if (!(l = Lock((STRPTR)path, ACCESS_READ)))
        return 0;
    UnLock(l);
    return 1;
}

/* The compiler's drawer in OGLES2Cache:, made by an earlier compile (8 hex digits); "" if there
 * is none, or more than one beside `not`. */
static void own_drawer(char *id, const char *not)
{
    struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, 0);
    BPTR l = Lock((STRPTR)"OGLES2Cache:", ACCESS_READ);
    int n = 0;
    id[0] = 0;
    if (fib && l && Examine(l, fib))
        while (ExNext(l, fib))
            if (fib->fib_DirEntryType > 0 && strlen((char *)fib->fib_FileName) == 8 &&
                strspn((char *)fib->fib_FileName, "0123456789abcdefABCDEF") == 8 && strcmp((char *)fib->fib_FileName, not)) {
                strcpy(id, (char *)fib->fib_FileName);
                n++;
            }
    if (n > 1)
        id[0] = 0;
    if (l)
        UnLock(l);
    FreeDosObject(DOS_FIB, fib);
}

/* The files in a compiler's drawer, all 16 of its own; *ext: those that end so. */
static int drawer_files(const char *id, const char *ext, int *with, char *first)
{
    struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, 0);
    char path[64];
    int d, n = 0;
    *with = 0;
    for (d = 0; d < 16 && fib; d++) {
        BPTR l;
        sprintf(path, "OGLES2Cache:%s/%x", id, d);
        if (!(l = Lock((STRPTR)path, ACCESS_READ)))
            continue;
        if (Examine(l, fib))
            while (ExNext(l, fib)) {
                const char *f = (const char *)fib->fib_FileName;
                n++;
                if (strlen(f) > 5 && !strcmp(f + strlen(f) - 5, ext)) {
                    if (!(*with)++ && first)
                        strcpy(first, f);
                }
            }
        UnLock(l);
    }
    FreeDosObject(DOS_FIB, fib);
    return n;
}

static int plain_file(const char *name)
{
    char path[64];
    BPTR f;
    sprintf(path, "OGLES2Cache:%s", name);
    if (!(f = Open((STRPTR)path, MODE_NEWFILE)))
        return 0;
    Write(f, "keep", 4);
    Close(f);
    return 1;
}

static int plain_exists(const char *name)
{
    char path[64];
    BPTR l;
    sprintf(path, "OGLES2Cache:%s", name);
    if (!(l = Lock((STRPTR)path, ACCESS_READ)))
        return 0;
    UnLock(l);
    return 1;
}

/* Compiles a program whose sources no other run has: tag makes them differ. */
static int compile_one(const char *tag)
{
    static char vs[200], fs[200];
    const char *v = vs, *f = fs;
    GLuint sv, sf, p;
    GLint ok = 0;
    sprintf(vs, "attribute vec4 a; /* %s */\nvoid main() { gl_Position = a; }\n", tag);
    sprintf(fs, "precision mediump float; /* %s */\nvoid main() { gl_FragColor = vec4(1.0); }\n", tag);
    sv = glCreateShader(GL_VERTEX_SHADER);
    sf = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(sv, 1, &v, 0);
    glShaderSource(sf, 1, &f, 0);
    glCompileShader(sv);
    glCompileShader(sf);
    p = glCreateProgram();
    glAttachShader(p, sv);
    glAttachShader(p, sf);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    glDeleteShader(sv);
    glDeleteShader(sf);
    glDeleteProgram(p);
    return ok;
}

/* The oldest `gone` of series' n files removed, the rest there. */
static void expect_series(int series, int n, int gone, const char *what)
{
    char msg[120];
    int i, wrong_gone = 0, wrong_kept = 0;
    for (i = 0; i < n; i++) { /* file 0 is the oldest */
        if (i < gone ? fake_exists(series, i) : !fake_exists(series, i)) {
            if (i < gone)
                wrong_kept++;
            else
                wrong_gone++;
        }
    }
    sprintf(msg, "%s: of %d files the %d oldest gone (%d old ones left, %d new ones lost)", what, n, gone, wrong_kept, wrong_gone);
    check(!wrong_kept && !wrong_gone, msg);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "TRIM";
    void *ctx;
    ULONG e = 0;
    int i, ok = 1;
    printf("ogles2 M7: the disk cache's size, %s\n", mode);
    if (!OGLES2Open()) {
        printf("needs %s\n", OGLES2NAME);
        return 20;
    }
    ctx = aglCreateContextTags2(&e, OGLES2_CCT_PISTORM_WIDTH, 64, OGLES2_CCT_PISTORM_HEIGHT, 64, TAG_DONE);
    if (!ctx) {
        check(0, "a window context");
        OGLES2Close();
        return 20;
    }
    aglMakeCurrent(ctx);
    if (!strcmp(mode, "TRIM")) {
        /* File 0 the oldest; 100 KB against 64: down to 48 KB means 52 go. */
        for (i = 0; i < 100 && ok; i++)
            ok = make_fake(1, i, 100 - i, ".vc4p");
        ok = ok && plain_file("keepme.txt") && plain_file("short.vc4p") && plain_file("0123456789abcdef01234567.dat") &&
             plain_file("0123456789ABCDEF01234567.vc4p");
        check(ok, "the test's files made");
        check(compile_one("m7_cache trim 1"), "a program compiled");
        expect_series(1, 100, 52, "first compile, over the limit");
        check(plain_exists("keepme.txt"), "another program's file stays");
        check(plain_exists("short.vc4p"), "a shorter name stays");
        check(plain_exists("0123456789abcdef01234567.dat"), "another extension stays");
        check(plain_exists("0123456789ABCDEF01234567.vc4p"), "capital digits stay");
        /* Once a load: more now are not looked at until the next. */
        for (i = 0; i < 100 && ok; i++)
            ok = make_fake(2, i, 200 - i, ".vc4p");
        check(compile_one("m7_cache trim 2"), "a second program compiled");
        expect_series(2, 100, 0, "a second compile of the load");
    } else if (!strcmp(mode, "NOLIMIT")) {
        for (i = 0; i < 100 && ok; i++)
            ok = make_fake(3, i, 300 - i, ".vc4p");
        check(ok, "the test's files made");
        check(compile_one("m7_cache nolimit"), "a program compiled");
        expect_series(3, 100, 0, "with the limit 0");
    } else if (!strcmp(mode, "OTHER")) {
        char id[32], own[32], path[64];
        BPTR l;
        /* Run after a compile by an earlier load: the drawer it left is the compiler's */
        own_drawer(id, "deadbeef");
        check(id[0] != 0, "the compiler has a drawer in OGLES2Cache:");
        sprintf(own, "%s/0/", id);
        sprintf(path, "OGLES2Cache:%s/0", id);
        if ((l = CreateDir((STRPTR)path)) != 0) /* it may be there */
            UnLock(l);
        if ((l = CreateDir((STRPTR)"OGLES2Cache:deadbeef")) != 0)
            UnLock(l);
        if ((l = CreateDir((STRPTR)"OGLES2Cache:deadbeef/0")) != 0)
            UnLock(l);
        in_drawer = own;
        for (i = 0; i < 60 && ok; i++)
            ok = make_fake(5, i, 500 - i, ".vc4p");
        in_drawer = "deadbeef/0/";
        for (i = 0; i < 60 && ok; i++)
            ok = make_fake(6, i, 70 - i, ".v3dp");
        check(ok, "the test's files made");
        check(compile_one("m7_cache other"), "a program compiled");
        l = Lock((STRPTR)"OGLES2Cache:deadbeef", ACCESS_READ);
        check(!l, "another compiler's drawer goes, its files newer or not");
        if (l)
            UnLock(l);
        in_drawer = own;
        for (i = 0; i < 60 && !fake_exists(5, i); i++)
            ;
        check(i >= 12 && i <= 20, "then the oldest of its own");
        expect_series(5, 60, i, "its own files");
    } else if (!strcmp(mode, "DRAWER")) {
        char id[32], a[32] = "", b[64];
        int n1, n2, bins = 0;
        LONG t;
        check(compile_one("m7_cache drawer"), "a program compiled");
        own_drawer(id, "deadbeef");
        n1 = id[0] ? drawer_files(id, ".v3dp", &bins, a) : 0;
        if (!bins)
            n1 = id[0] ? drawer_files(id, ".vc4p", &bins, a) : 0;
        sprintf(b, "its files are in the compiler's drawer (%s: %d, one a binary: %d)", id, n1, bins);
        check(n1 >= 3 && bins == 1, b);
        n2 = 0;
        if (a[0]) {
            /* the binary taken out of its drawer, to where files were before: compiled again */
            char from[64], to[64];
            sprintf(from, "OGLES2Cache:%s/%c/%s", id, a[0], a);
            sprintf(to, "OGLES2Cache:%s", a);
            n2 = Rename((STRPTR)from, (STRPTR)to) != 0;
            check(n2, "the binary moved to where files were before");
            aglDestroyContext(ctx); /* its programs in memory with it */
            ctx = aglCreateContextTags2(&e, OGLES2_CCT_PISTORM_WIDTH, 64, OGLES2_CCT_PISTORM_HEIGHT, 64, TAG_DONE);
            aglMakeCurrent(ctx);
            check(compile_one("m7_cache drawer"), "the program links again");
            t = (LONG)Lock((STRPTR)from, ACCESS_READ);
            check(t != 0, "compiled again: a file beside the drawers is not read");
            if (t)
                UnLock((BPTR)t);
            DeleteFile((STRPTR)to);
        }
    } else {
        for (i = 0; i < 30 && ok; i++)
            ok = make_fake(4, i, 30 - i, ".vc4p");
        check(ok, "the test's files made");
        check(compile_one("m7_cache under"), "a program compiled");
        expect_series(4, 30, 0, "under the limit");
    }
    aglDestroyContext(ctx);
    OGLES2Close();
    printf("%s: %d of %d checks passed\n", failures ? "FAILED" : "PASS", checks - failures, checks);
    return failures ? 10 : 0;
}
