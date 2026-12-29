/* theoshim — подмены для запуска оригинальной Linux-версии Theocracy из самодостаточной папки (LD_PRELOAD). Часть репозитория theocracy-lutris.
 *
 * Что делает:
 *  1. Пути. Игра ждёт /mnt/cdrom (cd.key, ролики), /dev/cdrom, /dev/dsp. Здесь они переписываются на папку игры
 *     ($THEO_ROOT/cd), /dev/null, FIFO звука ($THEO_DSP). Контейнер и root не нужны.
 *  2. Звук OSS: на FIFO ioctl звуковой карты не работают — отвечаем «да», буфер FIFO 8 КБ (≈90 мс).
 *  3. Скорость: THEO_SPEED=k делит интервал ITIMER_REAL (такт игры 33 мс) на k.
 *  4. CD-audio (музыка): эмуляция READTOCHDR/READTOCENTRY/PLAYTRKIND/PLAYMSF/SUBCHNL/STOP/PAUSE/RESUME.
 *     Дорожки — $THEO_ROOT/cdtracks.txt (номер, тип, LBA, смещение в $THEO_CDIMAGE, секторов),
 *     звук (CD-DA 44100/стерео/s16le) пишет в FIFO $THEO_CDAUDIO процесс-проигрыватель. Он запускается
 *     при загрузке библиотеки, пока у игры ещё нет потоков: fork() из многопоточной игры (как было в
 *     oracle/shim/dspshim.c) мог повесить её на старте. Нет FIFO — дорожка «играется» тишиной по времени.
 *  5. Экран. Видеодрайвер игры умеет только 16 бит (RGB565), а современные X-серверы (Xwayland, X.org) —
 *     24 бита. Библиотека подменяет в структуре Display глубину и визуал на «16 бит, 565», отдаёт игре
 *     поддельные 16-битные XImage, а при XShmPutImage переводит кадр в настоящий формат и масштабирует
 *     (с сохранением пропорций, по центру). Координаты мыши пересчитываются обратно и прижимаются к краям
 *     картинки — так прокрутка карты краем экрана работает и в полях.
 *     THEO_FULLROOT=1 — окно игры на весь корень X (для rootful Xwayland); THEO_FULLSCREEN=1 — просить
 *     у оконного менеджера полный экран; THEO_SCALE=k — целый масштаб окна (по умолчанию — сколько влезет).
 *
 * Сборка (любой x86-64 Linux с gcc и binutils; заголовки — из sysroot woody):
 *   shim/build.sh
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/soundcard.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <linux/cdrom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/extensions/XShm.h>

#define LOG(...) do { if (getenv("THEO_DEBUG")) fprintf(stderr, "theoshim: " __VA_ARGS__); } while (0)
#define SAY(...) fprintf(stderr, "theoshim: " __VA_ARGS__)

/* ================================================================ настоящие функции libc */
static int (*real_open)(const char *, int, ...);
static int (*real_open64)(const char *, int, ...);
static FILE *(*real_fopen)(const char *, const char *);
static FILE *(*real_fopen64)(const char *, const char *);
static DIR *(*real_opendir)(const char *);
static int (*real_xstat)(int, const char *, struct stat *);
static int (*real_xstat64)(int, const char *, struct stat64 *);
static int (*real_access)(const char *, int);
static int (*real_chdir)(const char *);
static int (*real_ioctl)(int, unsigned long, ...);
static int (*real_close)(int);
static int (*real_setitimer)(__itimer_which_t, const struct itimerval *, struct itimerval *);

static void init_libc(void)
{
    if (real_open) return;
    real_open = dlsym(RTLD_NEXT, "open");
    real_open64 = dlsym(RTLD_NEXT, "open64");
    real_fopen = dlsym(RTLD_NEXT, "fopen");
    real_fopen64 = dlsym(RTLD_NEXT, "fopen64");
    real_opendir = dlsym(RTLD_NEXT, "opendir");
    real_xstat = dlsym(RTLD_NEXT, "__xstat");
    real_xstat64 = dlsym(RTLD_NEXT, "__xstat64");
    real_access = dlsym(RTLD_NEXT, "access");
    real_chdir = dlsym(RTLD_NEXT, "chdir");
    real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    real_close = dlsym(RTLD_NEXT, "close");
    real_setitimer = dlsym(RTLD_NEXT, "setitimer");
}

/* ================================================================ 1. пути */
static int starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

/* Вернуть путь, который надо открыть на самом деле (buf — 4096 байт), или сам p. */
static const char *redir(const char *p, char *buf)
{
    const char *root = getenv("THEO_ROOT"), *s;
    if (!p) return p;
    if (root && starts(p, "/mnt/cdrom") && (p[10] == 0 || p[10] == '/')) {
        snprintf(buf, 4096, "%s/cd%s", root, p + 10);
        return buf;
    }
    if (strcmp(p, "/dev/cdrom") == 0) return "/dev/null";
    if (strcmp(p, "/dev/dsp") == 0) return (s = getenv("THEO_DSP")) ? s : "/nonexistent/dsp";
    return p;
}

/* ================================================================ 2. звук OSS */
static int dsp_fd = -1;

static int dsp_ioctl(unsigned long req, void *arg)
{
    int *ip = (int *)arg;
    static int fmt = AFMT_S16_LE;
    switch (req) {
    case SNDCTL_DSP_SETFMT:   if (*ip != AFMT_QUERY) fmt = *ip; else *ip = fmt; return 0;
    case SNDCTL_DSP_GETFMTS:  *ip = AFMT_U8 | AFMT_S16_LE; return 0;
    case SNDCTL_DSP_GETCAPS:  *ip = DSP_CAP_TRIGGER; return 0;
    case SNDCTL_DSP_GETBLKSIZE: *ip = 4096; return 0;
    case SNDCTL_DSP_GETOSPACE: {
        audio_buf_info *b = (audio_buf_info *)arg;
        b->fragments = 4; b->fragstotal = 4; b->fragsize = 4096; b->bytes = 16384;
        return 0;
    }
    case SNDCTL_DSP_SPEED: LOG("dsp speed %d\n", *ip); return 0;
    default: return 0;
    }
}

/* ================================================================ 4. CD-audio */
#define MAXTRK 99
#define MAXCDFD 16
struct track { int audio; long lba; long long off; long nsec; };
static struct track trk[MAXTRK + 1];
static int ntrk = 0;
static int cd_fds[MAXCDFD], n_cd_fds = 0;
static int cd_sock = -1;          /* канал к проигрывателю */
static int play_gen = 0;
static long play_lba0, play_lba_end;
static struct timeval play_t0, pause_t0;
static int cd_status = CDROM_AUDIO_NO_STATUS;

struct cdcmd { int op; int gen; long long off; long nsec; };
enum { OP_PLAY = 1, OP_STOP, OP_PAUSE, OP_RESUME, OP_DONE };

static void load_tracks(void)
{
    char path[4096];
    const char *root = getenv("THEO_ROOT");
    FILE *f;
    int n; char kind[16]; long lba, nsec; long long off;
    if (ntrk || !root) return;
    snprintf(path, sizeof path, "%s/cdtracks.txt", root);
    init_libc();
    f = real_fopen(path, "r");
    if (!f) { SAY("нет %s — музыки не будет\n", path); return; }
    while (fscanf(f, "%d %15s %ld %lld %ld", &n, kind, &lba, &off, &nsec) == 5) {
        if (n < 1 || n > MAXTRK) continue;
        trk[n].audio = strcmp(kind, "audio") == 0;
        trk[n].lba = lba; trk[n].off = off; trk[n].nsec = nsec;
        if (n > ntrk) ntrk = n;
    }
    fclose(f);
    LOG("CD: %d дорожек\n", ntrk);
}

static int is_cd_fd(int fd)
{
    int i;
    for (i = 0; i < n_cd_fds; i++) if (cd_fds[i] == fd) return 1;
    return 0;
}

static void lba_to_msf(long lba, struct cdrom_msf0 *m)
{
    lba += CD_MSF_OFFSET;
    m->minute = lba / (CD_SECS * CD_FRAMES);
    m->second = (lba / CD_FRAMES) % CD_SECS;
    m->frame = lba % CD_FRAMES;
}
static long msf_to_lba(int mi, int s, int fr) { return (mi * CD_SECS + s) * CD_FRAMES + fr - CD_MSF_OFFSET; }
static int track_of_lba(long lba)
{
    int t;
    for (t = ntrk; t >= 1; t--) if (lba >= trk[t].lba) return t;
    return 1;
}
static long long lba_to_off(long lba) { int t = track_of_lba(lba); return trk[t].off + (long long)(lba - trk[t].lba) * 2352; }
static long track_end_lba(int t) { return trk[t].lba + trk[t].nsec; }

static long ms_between(struct timeval *a, struct timeval *b)
{
    return (b->tv_sec - a->tv_sec) * 1000L + (b->tv_usec - a->tv_usec) / 1000L;
}

/* --- процесс-проигрыватель: живёт отдельно с самого старта, команды — по сокету */
static void player_loop(int sock)
{
    const char *img = getenv("THEO_CDIMAGE"), *fifo = getenv("THEO_CDAUDIO");
    int in = img ? open(img, O_RDONLY) : -1, out = -1, playing = 0, paused = 0, gen = 0;
    long left = 0;
    char buf[2352 * 8];   /* 8 секторов ≈ 0.1 с */
    struct cdcmd c;
    struct pollfd pf;
    signal(SIGPIPE, SIG_IGN);
    for (;;) {
        pf.fd = sock; pf.events = POLLIN;
        if (poll(&pf, 1, (playing && !paused) ? 0 : -1) > 0) {
            if (read(sock, &c, sizeof c) != sizeof c) _exit(0);   /* игра закрылась */
            switch (c.op) {
            case OP_PLAY:
                gen = c.gen; left = c.nsec; playing = 1; paused = 0;
                if (in >= 0) lseek64(in, c.off, SEEK_SET);
                if (out < 0 && fifo) {
                    out = open(fifo, O_WRONLY | O_NONBLOCK);   /* нет читателя — играем тишиной */
                    if (out >= 0) { fcntl(out, F_SETFL, 0); fcntl(out, 1031, 16384); }
                }
                break;
            case OP_STOP: playing = 0; break;
            case OP_PAUSE: paused = 1; break;
            case OP_RESUME: paused = 0; break;
            }
            continue;
        }
        if (!playing || paused) continue;
        {
            long n = left > 8 ? 8 : left;
            int ok = 0;
            if (out >= 0 && in >= 0 && read(in, buf, n * 2352) == n * 2352) {
                if (write(out, buf, n * 2352) == n * 2352) ok = 1;
                else { close(out); out = -1; }
            }
            if (!ok) usleep(n * 1000000L / 75);   /* тишина по времени */
            left -= n;
        }
        if (left <= 0) {
            playing = 0;
            c.op = OP_DONE; c.gen = gen;
            write(sock, &c, sizeof c);
        }
    }
}

__attribute__((constructor)) static void theo_ctor(void)
{
    int sv[2];
    pid_t p;
    if (!getenv("THEO_ROOT") || !getenv("THEO_CDIMAGE")) return;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) return;
    p = fork();
    if (p == 0) { close(sv[0]); player_loop(sv[1]); _exit(0); }
    close(sv[1]);
    if (p < 0) { close(sv[0]); return; }
    cd_sock = sv[0];
    fcntl(cd_sock, F_SETFD, FD_CLOEXEC);
}

static void cd_send(int op, long long off, long nsec)
{
    struct cdcmd c;
    if (cd_sock < 0) return;
    c.op = op; c.gen = play_gen; c.off = off; c.nsec = nsec;
    write(cd_sock, &c, sizeof c);
}

static void poll_player(void)
{
    struct cdcmd c;
    struct pollfd pf;
    if (cd_sock < 0) return;
    pf.fd = cd_sock; pf.events = POLLIN;
    while (poll(&pf, 1, 0) > 0 && read(cd_sock, &c, sizeof c) == sizeof c)
        if (c.op == OP_DONE && c.gen == play_gen && cd_status == CDROM_AUDIO_PLAY)
            cd_status = CDROM_AUDIO_COMPLETED;
}

static int start_play(long a, long b)
{
    if (b <= a) return -1;
    play_gen++;
    play_lba0 = a; play_lba_end = b;
    gettimeofday(&play_t0, NULL);
    cd_status = CDROM_AUDIO_PLAY;
    cd_send(OP_PLAY, lba_to_off(a), b - a);
    LOG("CD play LBA %ld..%ld (дорожка %d)\n", a, b, track_of_lba(a));
    return 0;
}

static int cd_ioctl(unsigned long req, void *arg)
{
    load_tracks();
    poll_player();
    switch (req) {
    case CDROMREADTOCHDR: {
        struct cdrom_tochdr *h = arg;
        if (!ntrk) { errno = EIO; return -1; }
        h->cdth_trk0 = 1; h->cdth_trk1 = ntrk;
        return 0;
    }
    case CDROMREADTOCENTRY: {
        struct cdrom_tocentry *e = arg;
        int t = e->cdte_track;
        long lba;
        if (t == CDROM_LEADOUT) lba = track_end_lba(ntrk);
        else if (t >= 1 && t <= ntrk) lba = trk[t].lba;
        else { errno = EINVAL; return -1; }
        e->cdte_adr = 1;
        e->cdte_ctrl = (t != CDROM_LEADOUT && !trk[t].audio) ? CDROM_DATA_TRACK : 0;
        if (e->cdte_format == CDROM_MSF) lba_to_msf(lba, &e->cdte_addr.msf);
        else e->cdte_addr.lba = lba;
        e->cdte_datamode = 0;
        return 0;
    }
    case CDROMPLAYTRKIND: {
        struct cdrom_ti *ti = arg;
        int t0 = ti->cdti_trk0, t1 = ti->cdti_trk1;
        if (t1 > ntrk) t1 = ntrk;
        if (t0 < 1 || t0 > ntrk || t1 < t0 || !trk[t0].audio) { errno = EINVAL; return -1; }
        return start_play(trk[t0].lba, track_end_lba(t1));
    }
    case CDROMPLAYMSF: {
        struct cdrom_msf *m = arg;
        return start_play(msf_to_lba(m->cdmsf_min0, m->cdmsf_sec0, m->cdmsf_frame0),
                          msf_to_lba(m->cdmsf_min1, m->cdmsf_sec1, m->cdmsf_frame1));
    }
    case CDROMSUBCHNL: {
        struct cdrom_subchnl *sc = arg;
        struct timeval now;
        long lba = play_lba0, rel;
        int t;
        gettimeofday(&now, NULL);
        if (cd_status == CDROM_AUDIO_PLAY) lba = play_lba0 + ms_between(&play_t0, &now) * 75 / 1000;
        else if (cd_status == CDROM_AUDIO_PAUSED) lba = play_lba0 + ms_between(&play_t0, &pause_t0) * 75 / 1000;
        else if (cd_status == CDROM_AUDIO_COMPLETED) lba = play_lba_end - 1;
        if (lba >= play_lba_end) lba = play_lba_end - 1;
        if (lba < 0) lba = 0;
        t = ntrk ? track_of_lba(lba) : 1;
        rel = lba - trk[t].lba;
        sc->cdsc_audiostatus = cd_status;
        sc->cdsc_adr = 1;
        sc->cdsc_ctrl = trk[t].audio ? 0 : CDROM_DATA_TRACK;
        sc->cdsc_trk = t;
        sc->cdsc_ind = 1;
        if (sc->cdsc_format == CDROM_MSF) {
            lba_to_msf(lba, &sc->cdsc_absaddr.msf);
            sc->cdsc_reladdr.msf.minute = rel / (CD_SECS * CD_FRAMES);
            sc->cdsc_reladdr.msf.second = (rel / CD_FRAMES) % CD_SECS;
            sc->cdsc_reladdr.msf.frame = rel % CD_FRAMES;
        } else {
            sc->cdsc_absaddr.lba = lba;
            sc->cdsc_reladdr.lba = rel;
        }
        if (cd_status == CDROM_AUDIO_COMPLETED) cd_status = CDROM_AUDIO_NO_STATUS;  /* сообщается один раз */
        return 0;
    }
    case CDROMSTOP:
        play_gen++;
        cd_send(OP_STOP, 0, 0);
        cd_status = CDROM_AUDIO_NO_STATUS;
        return 0;
    case CDROMPAUSE:
        if (cd_status == CDROM_AUDIO_PLAY) {
            cd_send(OP_PAUSE, 0, 0);
            gettimeofday(&pause_t0, NULL);
            cd_status = CDROM_AUDIO_PAUSED;
        }
        return 0;
    case CDROMRESUME:
        if (cd_status == CDROM_AUDIO_PAUSED) {
            struct timeval now;
            gettimeofday(&now, NULL);
            play_t0.tv_sec += now.tv_sec - pause_t0.tv_sec;
            play_t0.tv_usec += now.tv_usec - pause_t0.tv_usec;
            cd_send(OP_RESUME, 0, 0);
            cd_status = CDROM_AUDIO_PLAY;
        }
        return 0;
    default:
        return 0;
    }
}

/* ================================================================ перехваты libc */
int open(const char *path, int flags, ...)
{
    va_list ap; int mode, fd; char buf[4096]; const char *p;
    init_libc();
    va_start(ap, flags); mode = va_arg(ap, int); va_end(ap);
    p = redir(path, buf);
    fd = real_open(p, flags, mode);
    if (fd >= 0 && path && strcmp(path, "/dev/dsp") == 0) {
        dsp_fd = fd;
        fcntl(fd, 1031, 8192);   /* F_SETPIPE_SZ: ≈90 мс задержки вместо ≈0.7 с */
        LOG("/dev/dsp -> %s (fd %d)\n", p, fd);
    }
    if (fd >= 0 && path && strcmp(path, "/dev/cdrom") == 0 && n_cd_fds < MAXCDFD)
        cd_fds[n_cd_fds++] = fd;
    return fd;
}

int open64(const char *path, int flags, ...)
{
    va_list ap; int mode; char buf[4096];
    init_libc();
    va_start(ap, flags); mode = va_arg(ap, int); va_end(ap);
    if (path && (strcmp(path, "/dev/dsp") == 0 || strcmp(path, "/dev/cdrom") == 0))
        return open(path, flags, mode);
    return real_open64(redir(path, buf), flags, mode);
}

FILE *fopen(const char *path, const char *mode) { char buf[4096]; init_libc(); return real_fopen(redir(path, buf), mode); }
FILE *fopen64(const char *path, const char *mode) { char buf[4096]; init_libc(); return real_fopen64(redir(path, buf), mode); }
DIR *opendir(const char *path) { char buf[4096]; init_libc(); return real_opendir(redir(path, buf)); }
int __xstat(int v, const char *path, struct stat *st) { char buf[4096]; init_libc(); return real_xstat(v, redir(path, buf), st); }
int __xstat64(int v, const char *path, struct stat64 *st) { char buf[4096]; init_libc(); return real_xstat64(v, redir(path, buf), st); }
int access(const char *path, int m) { char buf[4096]; init_libc(); return real_access(redir(path, buf), m); }
int chdir(const char *path) { char buf[4096]; init_libc(); return real_chdir(redir(path, buf)); }

int close(int fd)
{
    int i;
    init_libc();
    if (fd == dsp_fd) dsp_fd = -1;
    for (i = 0; i < n_cd_fds; i++)
        if (cd_fds[i] == fd) { cd_fds[i] = cd_fds[--n_cd_fds]; break; }
    return real_close(fd);
}

int setitimer(__itimer_which_t which, const struct itimerval *nv, struct itimerval *ov)
{
    struct itimerval t;
    const char *s = getenv("THEO_SPEED");
    double k;
    long us;
    init_libc();
    if (which != ITIMER_REAL || !nv || !s || (k = atof(s)) <= 0)
        return real_setitimer(which, nv, ov);
    t = *nv;
    us = (long)((t.it_interval.tv_sec * 1000000L + t.it_interval.tv_usec) / k);
    t.it_interval.tv_sec = us / 1000000; t.it_interval.tv_usec = us % 1000000;
    us = (long)((t.it_value.tv_sec * 1000000L + t.it_value.tv_usec) / k);
    t.it_value.tv_sec = us / 1000000; t.it_value.tv_usec = us % 1000000;
    LOG("THEO_SPEED=%s, такт %ld мкс\n", s, us);
    return real_setitimer(which, &t, ov);
}

int ioctl(int fd, unsigned long req, ...)
{
    va_list ap; void *arg;
    init_libc();
    va_start(ap, req); arg = va_arg(ap, void *); va_end(ap);
    if (fd >= 0 && fd == dsp_fd) return dsp_ioctl(req, arg);
    if (fd >= 0 && is_cd_fd(fd)) return cd_ioctl(req, arg);
    return real_ioctl(fd, req, arg);
}

/* ================================================================ 5. экран: 16 бит → настоящий формат */
static void *hX11, *hXext;
static Display *(*r_XOpenDisplay)(const char *);
static Window (*r_XCreateSimpleWindow)(Display *, Window, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long);
static int (*r_XResizeWindow)(Display *, Window, unsigned, unsigned);
static int (*r_XMoveWindow)(Display *, Window, int, int);
static int (*r_XMapWindow)(Display *, Window);
static int (*r_XSelectInput)(Display *, Window, long);
static int (*r_XNextEvent)(Display *, XEvent *);
static int (*r_XWarpPointer)(Display *, Window, Window, int, int, unsigned, unsigned, int, int);
static int (*r_XSetForeground)(Display *, GC, unsigned long);
static Pixmap (*r_XCreatePixmap)(Display *, Drawable, unsigned, unsigned, unsigned);
static int (*r_XClearWindow)(Display *, Window);
static int (*r_XSetWindowBackground)(Display *, Window, unsigned long);
static Atom (*r_XInternAtom)(Display *, const char *, Bool);
static int (*r_XChangeProperty)(Display *, Window, Atom, Atom, int, int, const unsigned char *, int);
static int (*r_XSync)(Display *, Bool);
static XImage *(*r_XShmCreateImage)(Display *, Visual *, unsigned, int, char *, XShmSegmentInfo *, unsigned, unsigned);
static Bool (*r_XShmAttach)(Display *, XShmSegmentInfo *);
static Bool (*r_XShmDetach)(Display *, XShmSegmentInfo *);
static Bool (*r_XShmPutImage)(Display *, Drawable, GC, XImage *, int, int, int, int, unsigned, unsigned, Bool);
static XErrorHandler (*r_XSetErrorHandler)(XErrorHandler);
static XImage *(*r_XCreateImage)(Display *, Visual *, unsigned, int, int, char *, unsigned, unsigned, int, int);
static int (*r_XPutImage)(Display *, Drawable, GC, XImage *, int, int, int, int, unsigned, unsigned);
static Window (*r_XCreateWindow)(Display *, Window, int, int, unsigned, unsigned, unsigned, int, unsigned, Visual *, unsigned long, XSetWindowAttributes *);
static int (*r_XMoveResizeWindow)(Display *, Window, int, int, unsigned, unsigned);
static int (*r_XGrabPointer)(Display *, Window, Bool, unsigned, int, int, Window, Cursor, Time);
static int (*r_XUngrabPointer)(Display *, Time);
static Cursor (*r_XCreatePixmapCursor)(Display *, Pixmap, Pixmap, XColor *, XColor *, unsigned, unsigned);
static int (*r_XDefineCursor)(Display *, Window, Cursor);

#define R(h, name) (r_##name = dlsym(h, #name))
static void init_x(void)
{
    if (r_XOpenDisplay) return;
    hX11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_GLOBAL);
    hXext = dlopen("libXext.so.6", RTLD_LAZY | RTLD_GLOBAL);
    if (!hX11 || !hXext) { SAY("нет libX11/libXext: %s\n", dlerror()); return; }
    R(hX11, XCreateSimpleWindow); R(hX11, XResizeWindow); R(hX11, XMoveWindow); R(hX11, XMapWindow);
    R(hX11, XNextEvent); R(hX11, XWarpPointer); R(hX11, XSetForeground); R(hX11, XCreatePixmap);
    R(hX11, XSelectInput);
    R(hX11, XClearWindow); R(hX11, XSetWindowBackground); R(hX11, XInternAtom); R(hX11, XChangeProperty);
    R(hX11, XSync); R(hX11, XSetErrorHandler); R(hX11, XCreateImage); R(hX11, XPutImage);
    R(hX11, XCreateWindow); R(hX11, XMoveResizeWindow); R(hX11, XGrabPointer); R(hX11, XUngrabPointer);
    R(hX11, XCreatePixmapCursor); R(hX11, XDefineCursor);
    R(hXext, XShmCreateImage); R(hXext, XShmAttach); R(hXext, XShmDetach); R(hXext, XShmPutImage);
    R(hX11, XOpenDisplay);
}

static int faked = 0;                      /* подменили 16 бит поверх настоящей глубины */
static Visual fake_visual, *real_visual;
static int real_depth;
static int rshift, gshift, bshift, rbits, gbits, bbits;   /* раскладка настоящего пикселя */

static Window gamewin = 0;
static int LW = 640, LH = 480;             /* логический размер окна игры */
static int RW = 640, RH = 480;             /* настоящий размер окна */
static int DW = 640, DH = 480, OX = 0, OY = 0;   /* куда в окне ложится картинка */
static int fullroot = 0, fullscreen = 0;
/* «Загон» для мыши в полноэкранном режиме: невидимое окно над областью картинки (без полей).
 * Указатель захватывается с confine_to на него, а затем переставляется внутрь: курсор X у игры скрыт,
 * и Xwayland на перестановке переводит Wayland-указатель в относительный режим — указатель X упирается
 * в край картинки, а не уезжает в поля (иначе обратно надо было вести его через всё поле). */
static Window areawin = 0;
static int grabbed = 0, mapped = 0;
static int want_confine(void) { return faked && (fullroot || fullscreen) && !getenv("THEO_NOGRAB"); }

static XImage *outimg;                     /* настоящий кадр (наш сегмент shm или обычная память) */
static int out_shm = 0;                    /* 1 — выводим через XShmPutImage, 0 — через XPutImage */
static int x_err;
static int catch_err(Display *d, XErrorEvent *e) { x_err = e->error_code; return 0; }
static XShmSegmentInfo outshm;
static int out_w, out_h;
static int *xmap, *ymap;                   /* выходная координата → логическая */
static unsigned int lut_r[32], lut_g[64], lut_b[32];

#define MAXFAKE 8
static XImage *fake_img[MAXFAKE];
static XShmSegmentInfo *fake_shm[MAXFAKE];

static void mask_info(unsigned long m, int *shift, int *bits)
{
    *shift = 0; *bits = 0;
    if (!m) return;
    while (!(m & 1)) { m >>= 1; (*shift)++; }
    while (m & 1) { m >>= 1; (*bits)++; }
}

static unsigned long conv565(unsigned v)
{
    return lut_r[(v >> 11) & 31] | lut_g[(v >> 5) & 63] | lut_b[v & 31];
}

static void build_luts(void)
{
    int i;
    for (i = 0; i < 32; i++) {
        lut_r[i] = (unsigned)((i * ((1 << rbits) - 1) + 15) / 31) << rshift;
        lut_b[i] = (unsigned)((i * ((1 << bbits) - 1) + 15) / 31) << bshift;
    }
    for (i = 0; i < 64; i++) lut_g[i] = (unsigned)((i * ((1 << gbits) - 1) + 31) / 63) << gshift;
}

/* пересчитать, куда и в каком масштабе ложится картинка LW×LH в окне RW×RH */
static void relayout(Display *d)
{
    int x, y;
    if ((long)RW * LH >= (long)RH * LW) { DH = RH; DW = (int)((long)RH * LW / LH); }
    else { DW = RW; DH = (int)((long)RW * LH / LW); }
    OX = (RW - DW) / 2; OY = (RH - DH) / 2;
    free(xmap); free(ymap);
    xmap = malloc(sizeof(int) * (DW > 0 ? DW : 1));
    ymap = malloc(sizeof(int) * (DH > 0 ? DH : 1));
    for (x = 0; x < DW; x++) xmap[x] = (int)((long)x * LW / DW);
    for (y = 0; y < DH; y++) ymap[y] = (int)((long)y * LH / DH);
    if (outimg && (out_w < RW || out_h < RH)) {
        if (out_shm) { r_XShmDetach(d, &outshm); shmdt(outshm.shmaddr); }
        else free(outimg->data);
        outimg->data = NULL;
        XDestroyImage(outimg);
        outimg = NULL;
    }
    if (!outimg) {
        /* сначала пробуем свой сегмент MIT-SHM; не дали (удалённый X, TCP) — обычный XPutImage */
        XErrorHandler old;
        outimg = r_XShmCreateImage(d, real_visual, real_depth, ZPixmap, NULL, &outshm, RW, RH);
        out_shm = 0;
        if (outimg) {
            outshm.shmid = shmget(IPC_PRIVATE, outimg->bytes_per_line * outimg->height, IPC_CREAT | 0600);
            outshm.shmaddr = outimg->data = shmat(outshm.shmid, NULL, 0);
            outshm.readOnly = False;
            r_XSync(d, False);
            x_err = 0;
            old = r_XSetErrorHandler(catch_err);
            r_XShmAttach(d, &outshm);
            r_XSync(d, False);
            r_XSetErrorHandler(old);
            shmctl(outshm.shmid, IPC_RMID, NULL);
            if (!x_err) out_shm = 1;
            else {
                SAY("MIT-SHM недоступен (ошибка %d) — вывожу через XPutImage\n", x_err);
                shmdt(outshm.shmaddr);
                outimg->data = NULL;
                XDestroyImage(outimg);
                outimg = NULL;
            }
        }
        if (!outimg) {
            int bpl;
            outimg = r_XCreateImage(d, real_visual, real_depth, ZPixmap, 0, NULL, RW, RH, 32, 0);
            bpl = outimg->bytes_per_line;
            outimg->data = malloc(bpl * RH);
        }
        out_w = RW; out_h = RH;
        memset(outimg->data, 0, outimg->bytes_per_line * outimg->height);
    }
    if (gamewin) { r_XClearWindow(d, gamewin); }
    if (areawin) r_XMoveResizeWindow(d, areawin, OX, OY, DW > 0 ? DW : 1, DH > 0 ? DH : 1);
    LOG("окно %dx%d, картинка %dx%d -> %dx%d в (%d,%d)\n", RW, RH, LW, LH, DW, DH, OX, OY);
}

static void confine(Display *d)
{
    if (!want_confine() || !gamewin || !mapped) return;
    if (!areawin) {
        XSetWindowAttributes a;
        Pixmap pm;
        XColor c;
        Cursor blank;
        memset(&a, 0, sizeof a);
        areawin = r_XCreateWindow(d, gamewin, OX, OY, DW > 0 ? DW : 1, DH > 0 ? DH : 1, 0, 0, InputOnly,
                                  CopyFromParent, 0, &a);
        pm = r_XCreatePixmap(d, gamewin, 1, 1, 1);
        memset(&c, 0, sizeof c);
        blank = r_XCreatePixmapCursor(d, pm, pm, &c, &c, 0, 0);
        r_XDefineCursor(d, areawin, blank);
        r_XMapWindow(d, areawin);
    }
    if (!grabbed) {
        int r = r_XGrabPointer(d, gamewin, True, ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                               GrabModeAsync, GrabModeAsync, areawin, None, CurrentTime);
        if (r == GrabSuccess) {
            grabbed = 1;
            r_XWarpPointer(d, None, areawin, 0, 0, 0, 0, DW / 2, DH / 2);
            LOG("мышь заперта в области картинки %dx%d+%d+%d\n", DW, DH, OX, OY);
        } else LOG("захват мыши не удался (%d), попробую позже\n", r);
    }
}

/* в полноэкранном режиме захватом мыши управляет библиотека — свои захваты игры пропускаем */
int XGrabPointer(Display *d, Window w, Bool oe, unsigned mask, int pm, int km, Window confine_to, Cursor cur, Time t)
{
    init_x();
    if (want_confine()) { LOG("игра просит захват мыши — держим свой\n"); confine(d); return GrabSuccess; }
    return r_XGrabPointer(d, w, oe, mask, pm, km, confine_to, cur, t);
}

int XUngrabPointer(Display *d, Time t)
{
    init_x();
    if (want_confine() && grabbed) return 1;
    return r_XUngrabPointer(d, t);
}

Display *XOpenDisplay(const char *name)
{
    Display *d;
    Screen *s;
    init_x();
    if (!r_XOpenDisplay) return NULL;
    d = r_XOpenDisplay(name);
    if (!d) return d;
    s = ScreenOfDisplay(d, DefaultScreen(d));
    fullroot = getenv("THEO_FULLROOT") != NULL;
    fullscreen = getenv("THEO_FULLSCREEN") != NULL;
    if (s->root_depth == 16 || faked) return d;
    real_depth = s->root_depth;
    real_visual = s->root_visual;
    fake_visual = *real_visual;
    fake_visual.red_mask = 0xf800; fake_visual.green_mask = 0x07e0; fake_visual.blue_mask = 0x001f;
    s->root_visual = &fake_visual;
    s->root_depth = 16;
    mask_info(real_visual->red_mask, &rshift, &rbits);
    mask_info(real_visual->green_mask, &gshift, &gbits);
    mask_info(real_visual->blue_mask, &bshift, &bbits);
    build_luts();
    faked = 1;
    SAY("экран %d бит: игра рисует 16 бит (RGB565), перевожу и масштабирую\n", real_depth);
    return d;
}

static int is_fake(XImage *im)
{
    int i;
    for (i = 0; i < MAXFAKE; i++) if (fake_img[i] == im) return i;
    return -1;
}

static int fake_destroy(XImage *im)
{
    int i = is_fake(im);
    if (i >= 0) { fake_img[i] = NULL; fake_shm[i] = NULL; }
    free(im);
    return 1;
}

XImage *XShmCreateImage(Display *d, Visual *v, unsigned depth, int fmt, char *data, XShmSegmentInfo *shm, unsigned w, unsigned h)
{
    XImage *im;
    int i;
    init_x();
    if (!faked || depth != 16) return r_XShmCreateImage(d, v, depth, fmt, data, shm, w, h);
    im = calloc(1, sizeof *im);
    im->width = w; im->height = h; im->format = ZPixmap; im->data = data;
    im->byte_order = LSBFirst; im->bitmap_unit = 32; im->bitmap_bit_order = LSBFirst; im->bitmap_pad = 32;
    im->depth = 16; im->bits_per_pixel = 16; im->bytes_per_line = w * 2;
    im->red_mask = 0xf800; im->green_mask = 0x07e0; im->blue_mask = 0x001f;
    im->obdata = (char *)shm;
    im->f.destroy_image = fake_destroy;
    for (i = 0; i < MAXFAKE; i++) if (!fake_img[i]) { fake_img[i] = im; fake_shm[i] = shm; break; }
    return im;
}

static int is_fake_shm(XShmSegmentInfo *shm)
{
    int i;
    for (i = 0; i < MAXFAKE; i++) if (fake_img[i] && fake_shm[i] == shm) return 1;
    return 0;
}

Bool XShmAttach(Display *d, XShmSegmentInfo *shm) { init_x(); return is_fake_shm(shm) ? True : r_XShmAttach(d, shm); }
Bool XShmDetach(Display *d, XShmSegmentInfo *shm) { init_x(); return is_fake_shm(shm) ? True : r_XShmDetach(d, shm); }

Bool XShmPutImage(Display *d, Drawable dr, GC gc, XImage *im, int sx, int sy, int dx, int dy, unsigned w, unsigned h, Bool ev)
{
    int X0, X1, Y0, Y1, X, Y, bpp;
    init_x();
    if (is_fake(im) < 0 || !im->data) return r_XShmPutImage(d, dr, gc, im, sx, sy, dx, dy, w, h, ev);
    if (!outimg) relayout(d);
    if (!grabbed && mapped && want_confine()) {   /* окно могло стать видимым не сразу (оконный менеджер) */
        static int tries = 0;
        if (tries++ % 30 == 0) confine(d);
    }
    /* логический прямоугольник [dx, dx+w) × [dy, dy+h) → выходной */
    X0 = OX + (int)((long)dx * DW / LW);
    X1 = OX + (int)(((long)(dx + w) * DW + LW - 1) / LW);
    Y0 = OY + (int)((long)dy * DH / LH);
    Y1 = OY + (int)(((long)(dy + h) * DH + LH - 1) / LH);
    if (X1 > OX + DW) X1 = OX + DW;
    if (Y1 > OY + DH) Y1 = OY + DH;
    bpp = outimg->bits_per_pixel;
    for (Y = Y0; Y < Y1; Y++) {
        int ly = ymap[Y - OY], iy = ly - dy + sy;
        const unsigned short *src;
        if (ly < dy || ly >= dy + (int)h) continue;
        src = (const unsigned short *)(im->data + iy * im->bytes_per_line);
        if (bpp == 32) {
            unsigned int *dst = (unsigned int *)(outimg->data + Y * outimg->bytes_per_line);
            for (X = X0; X < X1; X++) {
                int lx = xmap[X - OX];
                if (lx >= dx && lx < dx + (int)w) dst[X] = conv565(src[lx - dx + sx]);
            }
        } else {
            for (X = X0; X < X1; X++) {
                int lx = xmap[X - OX];
                if (lx >= dx && lx < dx + (int)w) XPutPixel(outimg, X, Y, conv565(src[lx - dx + sx]));
            }
        }
    }
    if (X1 > X0 && Y1 > Y0) {
        if (out_shm) r_XShmPutImage(d, dr, gc, outimg, X0, Y0, X0, Y0, X1 - X0, Y1 - Y0, ev);
        else r_XPutImage(d, dr, gc, outimg, X0, Y0, X0, Y0, X1 - X0, Y1 - Y0);
    }
    return True;
}

static void initial_size(Display *d, int w, int h)
{
    Screen *s = ScreenOfDisplay(d, DefaultScreen(d));
    const char *k = getenv("THEO_SCALE");
    int scale;
    if (fullroot) { RW = s->width; RH = s->height; return; }
    /* Оконный менеджер сам выберет монитор и пришлёт настоящий размер.
     * Размер корня X может включать сразу несколько мониторов. */
    if (fullscreen) { RW = w; RH = h; return; }
    scale = k ? atoi(k) : 0;
    if (scale <= 0) {   /* сколько целых раз влезет в 90% экрана */
        scale = 1;
        while ((scale + 1) * w <= s->width * 9 / 10 && (scale + 1) * h <= s->height * 9 / 10) scale++;
    }
    RW = w * scale; RH = h * scale;
}

Window XCreateSimpleWindow(Display *d, Window parent, int x, int y, unsigned w, unsigned h, unsigned bw, unsigned long border, unsigned long bg)
{
    Window win;
    init_x();
    if (!faked) return r_XCreateSimpleWindow(d, parent, x, y, w, h, bw, border, bg);
    LW = w; LH = h;
    initial_size(d, w, h);
    if (fullroot) { x = 0; y = 0; bw = 0; }
    win = r_XCreateSimpleWindow(d, parent, x, y, RW, RH, bw, BlackPixel(d, DefaultScreen(d)), BlackPixel(d, DefaultScreen(d)));
    if (!gamewin) gamewin = win;
    relayout(d);
    return win;
}

int XResizeWindow(Display *d, Window win, unsigned w, unsigned h)
{
    init_x();
    if (!faked || win != gamewin) return r_XResizeWindow(d, win, w, h);
    LW = w; LH = h;
    if (!fullroot && !fullscreen) {
        initial_size(d, w, h);
        r_XResizeWindow(d, win, RW, RH);
    }
    relayout(d);
    return 1;
}

int XMoveWindow(Display *d, Window win, int x, int y)
{
    init_x();
    if (faked && win == gamewin) return 1;   /* место окна решает оконный менеджер / корень */
    return r_XMoveWindow(d, win, x, y);
}

int XSelectInput(Display *d, Window win, long mask)
{
    init_x();
    /* Драйвер игры не подписывается на ConfigureNotify. Без этой подписки
     * кадр и координаты мыши остаются в размере до изменения окна WM. */
    if (faked && win == gamewin) mask |= StructureNotifyMask;
    return r_XSelectInput(d, win, mask);
}

int XMapWindow(Display *d, Window win)
{
    init_x();
    if (faked && win == gamewin && fullscreen && !fullroot) {
        Atom st = r_XInternAtom(d, "_NET_WM_STATE", False);
        Atom fs = r_XInternAtom(d, "_NET_WM_STATE_FULLSCREEN", False);
        r_XChangeProperty(d, win, st, XA_ATOM, 32, PropModeReplace, (unsigned char *)&fs, 1);
    }
    {
        int r = r_XMapWindow(d, win);
        if (faked && win == gamewin) { mapped = 1; r_XSync(d, False); confine(d); }
        return r;
    }
}

/* настоящая координата окна → логическая, с прижатием к краю картинки */
static void to_logical(int *x, int *y)
{
    int lx = DW > 0 ? (int)((long)(*x - OX) * LW / DW) : *x;
    int ly = DH > 0 ? (int)((long)(*y - OY) * LH / DH) : *y;
    if (lx < 0) lx = 0;
    if (lx > LW - 1) lx = LW - 1;
    if (ly < 0) ly = 0;
    if (ly > LH - 1) ly = LH - 1;
    *x = lx; *y = ly;
}

int XNextEvent(Display *d, XEvent *e)
{
    int r;
    init_x();
    r = r_XNextEvent(d, e);
    if (!faked || e->xany.window != gamewin) return r;
    switch (e->type) {
    case MapNotify:
        mapped = 1; confine(d);
        break;
    case ConfigureNotify:
        if (e->xconfigure.width != RW || e->xconfigure.height != RH) {
            RW = e->xconfigure.width; RH = e->xconfigure.height;
            relayout(d);
        }
        e->xconfigure.width = LW; e->xconfigure.height = LH;
        break;
    case Expose:
        if (!mapped) { mapped = 1; }
        if (!grabbed) confine(d);
        e->xexpose.x = 0; e->xexpose.y = 0; e->xexpose.width = LW; e->xexpose.height = LH;
        break;
    case MotionNotify: to_logical(&e->xmotion.x, &e->xmotion.y); break;
    case ButtonPress: case ButtonRelease: to_logical(&e->xbutton.x, &e->xbutton.y); break;
    case KeyPress: case KeyRelease: to_logical(&e->xkey.x, &e->xkey.y); break;
    case EnterNotify: case LeaveNotify: to_logical(&e->xcrossing.x, &e->xcrossing.y); break;
    }
    return r;
}

int XWarpPointer(Display *d, Window src, Window dst, int sx, int sy, unsigned sw, unsigned sh, int x, int y)
{
    init_x();
    if (faked && dst == gamewin && LW > 0 && LH > 0) {
        x = OX + (int)((long)x * DW / LW + DW / LW / 2);
        y = OY + (int)((long)y * DH / LH + DH / LH / 2);
    }
    return r_XWarpPointer(d, src, dst, sx, sy, sw, sh, x, y);
}

int XSetForeground(Display *d, GC gc, unsigned long px)
{
    init_x();
    return r_XSetForeground(d, gc, faked ? conv565((unsigned)px & 0xffff) : px);
}

Pixmap XCreatePixmap(Display *d, Drawable dr, unsigned w, unsigned h, unsigned depth)
{
    init_x();
    return r_XCreatePixmap(d, dr, w, h, (faked && depth == 16) ? (unsigned)real_depth : depth);
}
