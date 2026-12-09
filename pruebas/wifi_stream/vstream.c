/*
 * vstream.c - Captura V4L2 (multi-planar / single-planar) -> TCP stream
 * Para camara BM Pro 2 (Allwinner V821, RISC-V 32, Tina Linux)
 *
 * Compilar para camara (RISC-V 32 static musl):
 *   vendor\zig\zig.exe cc -target riscv32-linux-musl -static -O2 -s -o pruebas\wifi_stream\vstream pruebas\wifi_stream\vstream.c
 *
 * Uso en la camara:
 *   /tmp/vstream --probe                     (inspecciona /dev/video0..7)
 *   /tmp/vstream [opciones]
 *     --dev /dev/video0   dispositivo V4L2 (default: /dev/video0)
 *     --port 5000         puerto TCP (default: 5000)
 *     --width 1280        ancho solicitado (default: 1280)
 *     --height 720        alto solicitado (default: 720)
 *     --fps 30            limite de FPS enviados (default: 30)
 *     --scale 2           reducir resolucion 1, 2 o 4 veces (default: 2)
 *     --gray              enviar solo luminancia Y
 *     --quality 60        calidad JPEG 1..100 (default: 60)
 *     --raw               enviar YUV sin comprimir (modo antiguo, ~30x mas ancho de banda)
 *     --test              generar imagen de prueba sin hardware V4L2
 *
 * Por defecto cada cuadro se comprime a JPEG (fourcc 'JPEG') con jpeg_enc.h,
 * y siempre se envia el cuadro mas reciente de la camara (se descartan los atrasados).
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <time.h>

#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #pragma comment(lib, "ws2_32.lib")
  typedef int socklen_t;
  #define close_sock closesocket
  #define sleep_ms(ms) Sleep(ms)
#else
  #include <fcntl.h>
  #include <unistd.h>
  #include <sys/ioctl.h>
  #include <sys/mman.h>
  #include <sys/socket.h>
  #include <sys/select.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <linux/videodev2.h>
  #define close_sock close
  #define sleep_ms(ms) usleep((ms) * 1000)
#endif

#include "jpeg_enc.h"

#define NUM_BUFFERS 4
#define HDR_MAGIC   0x52545356U /* "VSTR" en little-endian */

#define FOURCC(a,b,c,d) ((uint32_t)(a) | ((uint32_t)(b)<<8) | ((uint32_t)(c)<<16) | ((uint32_t)(d)<<24))

struct frame_hdr {
    uint32_t magic;
    uint32_t width;
    uint32_t height;
    uint32_t fourcc;
    uint32_t payload;
};

static volatile int g_running = 1;
static void on_sig(int s) { (void)s; g_running = 0; }

static uint64_t now_ms(void) {
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
#endif
}

static int send_all(int fd, const void *buf, size_t len) {
    const char *p = (const char *)buf;
    size_t rem = len;
    while (rem > 0) {
#ifdef _WIN32
        int n = send(fd, p, (int)rem, 0);
#else
        ssize_t n = send(fd, p, rem, MSG_NOSIGNAL);
#endif
        if (n <= 0) return -1;
        p += n;
        rem -= (size_t)n;
    }
    return 0;
}

static void fourcc_str(uint32_t f, char out[5]) {
    out[0] = (char)(f & 0xff);
    out[1] = (char)((f >> 8) & 0xff);
    out[2] = (char)((f >> 16) & 0xff);
    out[3] = (char)((f >> 24) & 0xff);
    out[4] = '\0';
}

/* Downscale YUV 4:2:0 semi-planar (NV21/NV12) por factor s (1, 2 o 4) */
static size_t process_nv_frame(const uint8_t *y_src, const uint8_t *uv_src,
                               int w, int h, int stride_y, int stride_uv,
                               int scale, int gray, uint8_t *dst) {
    int dw = w / scale;
    int dh = h / scale;
    dw &= ~1;
    dh &= ~1;

    /* Plano Y */
    if (scale == 1 && stride_y == w) {
        memcpy(dst, y_src, (size_t)dw * dh);
    } else {
        uint8_t *dy = dst;
        for (int y = 0; y < dh; y++) {
            const uint8_t *row = y_src + (size_t)(y * scale) * stride_y;
            if (scale == 1) {
                memcpy(dy, row, (size_t)dw);
            } else {
                for (int x = 0; x < dw; x++)
                    dy[x] = row[x * scale];
            }
            dy += dw;
        }
    }

    size_t y_bytes = (size_t)dw * dh;
    if (gray || !uv_src) return y_bytes;

    /* Plano UV intercalado (half height, same width in bytes) */
    uint8_t *duv = dst + y_bytes;
    int uvh = dh / 2;
    int uvw = dw / 2; /* pares UV */
    if (scale == 1 && stride_uv == w) {
        memcpy(duv, uv_src, (size_t)dw * uvh);
    } else {
        for (int y = 0; y < uvh; y++) {
            const uint8_t *row = uv_src + (size_t)(y * scale) * stride_uv;
            for (int x = 0; x < uvw; x++) {
                int sx = x * scale;
                duv[x * 2]     = row[sx * 2];
                duv[x * 2 + 1] = row[sx * 2 + 1];
            }
            duv += dw;
        }
    }
    return y_bytes + (size_t)dw * uvh;
}

/* Downscale YUYV (4:2:2 packed) */
static size_t process_yuyv_frame(const uint8_t *src, int w, int h, int stride,
                                 int scale, int gray, uint8_t *dst) {
    int dw = (w / scale) & ~1;
    int dh = (h / scale) & ~1;
    if (gray) {
        uint8_t *d = dst;
        for (int y = 0; y < dh; y++) {
            const uint8_t *row = src + (size_t)(y * scale) * stride;
            for (int x = 0; x < dw; x++)
                d[x] = row[(x * scale) * 2];
            d += dw;
        }
        return (size_t)dw * dh;
    }
    if (scale == 1 && stride == w * 2) {
        memcpy(dst, src, (size_t)dw * dh * 2);
        return (size_t)dw * dh * 2;
    }
    uint8_t *d = dst;
    for (int y = 0; y < dh; y++) {
        const uint8_t *row = src + (size_t)(y * scale) * stride;
        for (int x = 0; x < dw; x += 2) {
            int sx0 = (x * scale) & ~1;
            int sx1 = ((x + 1) * scale);
            d[x * 2 + 0] = row[sx0 * 2 + 0];
            d[x * 2 + 1] = row[sx0 * 2 + 1];
            d[x * 2 + 2] = row[sx1 * 2 + 0];
            d[x * 2 + 3] = row[sx0 * 2 + 3];
        }
        d += dw * 2;
    }
    return (size_t)dw * dh * 2;
}

/* YUYV 4:2:2 compacto -> NV12 (4:2:0), para poder comprimirlo a JPEG */
static void yuyv_to_nv12(const uint8_t *src, int w, int h, uint8_t *dst) {
    uint8_t *dy = dst;
    uint8_t *duv = dst + (size_t)w * h;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = src + (size_t)y * w * 2;
        for (int x = 0; x < w; x++) dy[x] = row[x * 2];
        dy += w;
        if ((y & 1) == 0) {
            for (int x = 0; x < w; x += 2) {
                duv[x]     = row[x * 2 + 1];  /* U */
                duv[x + 1] = row[x * 2 + 3];  /* V */
            }
            duv += w;
        }
    }
}

struct out_ctx {
    int jpeg;
    jpeg_enc_t enc;
    uint8_t *jbuf;
    size_t jcap;
    uint8_t *tmp;
};

/* Comprime (si corresponde) y envia un cuadro ya escalado. Devuelve -1 si el visor se cayo. */
static int emit_frame(int cfd, struct out_ctx *o, uint32_t fourcc, int w, int h,
                      const uint8_t *raw, size_t raw_len) {
    const uint8_t *data = raw;
    size_t len = raw_len;
    uint32_t fcc = fourcc;
    if (o->jpeg) {
        const uint8_t *y = raw, *uv = NULL;
        int vu = 0;
        if (fourcc == FOURCC('N','V','2','1')) { uv = raw + (size_t)w * h; vu = 1; }
        else if (fourcc == FOURCC('N','V','1','2')) { uv = raw + (size_t)w * h; }
        else if (fourcc == FOURCC('Y','U','Y','V')) {
            yuyv_to_nv12(raw, w, h, o->tmp);
            y = o->tmp;
            uv = o->tmp + (size_t)w * h;
        }
        size_t n = jpeg_enc_yuv420(&o->enc, y, w, uv, w, vu, w, h, o->jbuf, o->jcap);
        if (n) { data = o->jbuf; len = n; fcc = FOURCC('J','P','E','G'); }
    }
    struct frame_hdr hdr = { HDR_MAGIC, (uint32_t)w, (uint32_t)h, fcc, (uint32_t)len };
    if (send_all(cfd, &hdr, sizeof(hdr)) < 0 || send_all(cfd, data, len) < 0)
        return -1;
    return 0;
}

#ifndef _WIN32

static int xioctl(int fd, unsigned long req, void *arg) {
    int r;
    do { r = ioctl(fd, req, arg); } while (r == -1 && errno == EINTR);
    return r;
}

static void probe_devices(void) {
    char path[32];
    for (int idx = 0; idx < 10; idx++) {
        snprintf(path, sizeof(path), "/dev/video%d", idx);
        int fd = open(path, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;

        struct v4l2_capability cap;
        memset(&cap, 0, sizeof(cap));
        if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            printf("%s: driver='%s' card='%s' caps=0x%08x%s%s\n",
                   path, cap.driver, cap.card, cap.capabilities,
                   (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE_MPLANE) ? " [MPLANE]" : "",
                   (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) ? " [SINGLE]" : "");

            uint32_t buftype = (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE_MPLANE)
                             ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                             : V4L2_BUF_TYPE_VIDEO_CAPTURE;

            struct v4l2_fmtdesc fdsc;
            memset(&fdsc, 0, sizeof(fdsc));
            fdsc.type = buftype;
            while (xioctl(fd, VIDIOC_ENUM_FMT, &fdsc) == 0) {
                char fcc[5];
                fourcc_str(fdsc.pixelformat, fcc);
                printf("  fmt[%u]: %s (%s)\n", fdsc.index, fcc, fdsc.description);
                fdsc.index++;
            }
        }
        close(fd);
    }
}

struct plane_map {
    void *start;
    size_t length;
};

struct v4l2_ctx {
    int fd;
    int mplane;
    int width;
    int height;
    int nplanes;
    int stride[VIDEO_MAX_PLANES];
    uint32_t pixelformat;
    uint32_t nbufs;
    struct plane_map bufs[NUM_BUFFERS][VIDEO_MAX_PLANES];
};

static int v4l2_setup(struct v4l2_ctx *ctx, const char *dev, int req_w, int req_h, int fps) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->fd = open(dev, O_RDWR | O_NONBLOCK);
    if (ctx->fd < 0) {
        fprintf(stderr, "ERROR abriendo %s: %s\n", dev, strerror(errno));
        return -1;
    }

    struct v4l2_capability cap;
    memset(&cap, 0, sizeof(cap));
    if (xioctl(ctx->fd, VIDIOC_QUERYCAP, &cap) < 0) {
        perror("VIDIOC_QUERYCAP");
        close(ctx->fd);
        return -1;
    }

    uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
    if (caps & V4L2_CAP_VIDEO_CAPTURE_MPLANE) {
        ctx->mplane = 1;
    } else if (caps & V4L2_CAP_VIDEO_CAPTURE) {
        ctx->mplane = 0;
    } else {
        fprintf(stderr, "ERROR: %s no soporta captura (caps=0x%08x)\n", dev, caps);
        close(ctx->fd);
        return -1;
    }
    fprintf(stderr, "Dispositivo: %s (%s) modo=%s\n",
            cap.card, cap.driver, ctx->mplane ? "MPLANE" : "SINGLE");

    /* Requerido por Allwinner sunxi vin_v4l2 */
    int input = 0;
    if (xioctl(ctx->fd, VIDIOC_S_INPUT, &input) < 0) {
        fprintf(stderr, "Nota: VIDIOC_S_INPUT(0): %s\n", strerror(errno));
    }

    uint32_t buftype = ctx->mplane ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;

    struct v4l2_streamparm parm;
    memset(&parm, 0, sizeof(parm));
    parm.type = buftype;
    parm.parm.capture.timeperframe.numerator = 1;
    parm.parm.capture.timeperframe.denominator = fps > 0 ? (uint32_t)fps : 20;
    if (xioctl(ctx->fd, VIDIOC_S_PARM, &parm) < 0) {
        fprintf(stderr, "Nota: VIDIOC_S_PARM: %s\n", strerror(errno));
    }

    const uint32_t candidates[] = {
        V4L2_PIX_FMT_NV21,
        V4L2_PIX_FMT_NV21M,
        V4L2_PIX_FMT_NV12,
        V4L2_PIX_FMT_NV12M,
        V4L2_PIX_FMT_YUYV,
        V4L2_PIX_FMT_GREY,
        0
    };

    int fmt_ok = 0;
    for (int i = 0; candidates[i]; i++) {
        struct v4l2_format fmt;
        memset(&fmt, 0, sizeof(fmt));
        fmt.type = buftype;
        if (ctx->mplane) {
            fmt.fmt.pix_mp.width = (uint32_t)req_w;
            fmt.fmt.pix_mp.height = (uint32_t)req_h;
            fmt.fmt.pix_mp.pixelformat = candidates[i];
            fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
        } else {
            fmt.fmt.pix.width = (uint32_t)req_w;
            fmt.fmt.pix.height = (uint32_t)req_h;
            fmt.fmt.pix.pixelformat = candidates[i];
            fmt.fmt.pix.field = V4L2_FIELD_NONE;
        }
        if (xioctl(ctx->fd, VIDIOC_S_FMT, &fmt) == 0) {
            if (ctx->mplane) {
                ctx->width = (int)fmt.fmt.pix_mp.width;
                ctx->height = (int)fmt.fmt.pix_mp.height;
                ctx->pixelformat = fmt.fmt.pix_mp.pixelformat;
                ctx->nplanes = fmt.fmt.pix_mp.num_planes;
                if (ctx->nplanes < 1) ctx->nplanes = 1;
                for (int p = 0; p < ctx->nplanes; p++)
                    ctx->stride[p] = (int)fmt.fmt.pix_mp.plane_fmt[p].bytesperline;
            } else {
                ctx->width = (int)fmt.fmt.pix.width;
                ctx->height = (int)fmt.fmt.pix.height;
                ctx->pixelformat = fmt.fmt.pix.pixelformat;
                ctx->nplanes = 1;
                ctx->stride[0] = (int)fmt.fmt.pix.bytesperline;
            }
            fmt_ok = 1;
            break;
        }
    }

    if (!fmt_ok) {
        struct v4l2_format fmt;
        memset(&fmt, 0, sizeof(fmt));
        fmt.type = buftype;
        if (xioctl(ctx->fd, VIDIOC_G_FMT, &fmt) < 0) {
            perror("VIDIOC_G_FMT");
            close(ctx->fd);
            return -1;
        }
        if (ctx->mplane) {
            ctx->width = (int)fmt.fmt.pix_mp.width;
            ctx->height = (int)fmt.fmt.pix_mp.height;
            ctx->pixelformat = fmt.fmt.pix_mp.pixelformat;
            ctx->nplanes = fmt.fmt.pix_mp.num_planes ? fmt.fmt.pix_mp.num_planes : 1;
            for (int p = 0; p < ctx->nplanes; p++)
                ctx->stride[p] = (int)fmt.fmt.pix_mp.plane_fmt[p].bytesperline;
        } else {
            ctx->width = (int)fmt.fmt.pix.width;
            ctx->height = (int)fmt.fmt.pix.height;
            ctx->pixelformat = fmt.fmt.pix.pixelformat;
            ctx->nplanes = 1;
            ctx->stride[0] = (int)fmt.fmt.pix.bytesperline;
        }
    }

    if (ctx->stride[0] <= 0) ctx->stride[0] = ctx->width;
    if (ctx->nplanes > 1 && ctx->stride[1] <= 0) ctx->stride[1] = ctx->width;

    char fcc[5];
    fourcc_str(ctx->pixelformat, fcc);
    fprintf(stderr, "Formato activo: %s %dx%d, planos=%d, stride0=%d\n",
            fcc, ctx->width, ctx->height, ctx->nplanes, ctx->stride[0]);

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = NUM_BUFFERS;
    req.type = buftype;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(ctx->fd, VIDIOC_REQBUFS, &req) < 0 || req.count < 1) {
        perror("VIDIOC_REQBUFS");
        close(ctx->fd);
        return -1;
    }
    ctx->nbufs = req.count > NUM_BUFFERS ? NUM_BUFFERS : req.count;

    for (uint32_t i = 0; i < ctx->nbufs; i++) {
        struct v4l2_buffer buf;
        struct v4l2_plane planes[VIDEO_MAX_PLANES];
        memset(&buf, 0, sizeof(buf));
        memset(planes, 0, sizeof(planes));
        buf.type = buftype;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (ctx->mplane) {
            buf.m.planes = planes;
            buf.length = (uint32_t)ctx->nplanes;
        }
        if (xioctl(ctx->fd, VIDIOC_QUERYBUF, &buf) < 0) {
            perror("VIDIOC_QUERYBUF");
            return -1;
        }
        if (ctx->mplane) {
            for (int p = 0; p < ctx->nplanes; p++) {
                ctx->bufs[i][p].length = planes[p].length;
                ctx->bufs[i][p].start = mmap(NULL, planes[p].length,
                    PROT_READ | PROT_WRITE, MAP_SHARED, ctx->fd, planes[p].m.mem_offset);
                if (ctx->bufs[i][p].start == MAP_FAILED) {
                    perror("mmap plane");
                    return -1;
                }
            }
        } else {
            ctx->bufs[i][0].length = buf.length;
            ctx->bufs[i][0].start = mmap(NULL, buf.length,
                PROT_READ | PROT_WRITE, MAP_SHARED, ctx->fd, buf.m.offset);
            if (ctx->bufs[i][0].start == MAP_FAILED) {
                perror("mmap");
                return -1;
            }
        }
    }

    for (uint32_t i = 0; i < ctx->nbufs; i++) {
        struct v4l2_buffer buf;
        struct v4l2_plane planes[VIDEO_MAX_PLANES];
        memset(&buf, 0, sizeof(buf));
        memset(planes, 0, sizeof(planes));
        buf.type = buftype;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (ctx->mplane) {
            buf.m.planes = planes;
            buf.length = (uint32_t)ctx->nplanes;
        }
        if (xioctl(ctx->fd, VIDIOC_QBUF, &buf) < 0) {
            perror("VIDIOC_QBUF");
            return -1;
        }
    }

    if (xioctl(ctx->fd, VIDIOC_STREAMON, &buftype) < 0) {
        perror("VIDIOC_STREAMON");
        return -1;
    }
    fprintf(stderr, "Captura V4L2 iniciada (%u buffers)\n", ctx->nbufs);
    return 0;
}

static void v4l2_cleanup(struct v4l2_ctx *ctx) {
    uint32_t buftype = ctx->mplane ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;
    xioctl(ctx->fd, VIDIOC_STREAMOFF, &buftype);
    for (uint32_t i = 0; i < ctx->nbufs; i++) {
        for (int p = 0; p < ctx->nplanes; p++) {
            if (ctx->bufs[i][p].start && ctx->bufs[i][p].start != MAP_FAILED)
                munmap(ctx->bufs[i][p].start, ctx->bufs[i][p].length);
        }
    }
    close(ctx->fd);
}

#endif /* !_WIN32 */

int main(int argc, char **argv) {
    int port = 5000;
    const char *dev = "/dev/video0";
    int req_w = 1280;
    int req_h = 720;
    int target_fps = 30;
    int scale = 2;
    int gray = 0;
    int test_mode = 0;
    int do_probe = 0;
    int quality = 60;
    int raw = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--probe")) do_probe = 1;
        else if (!strcmp(argv[i], "--test")) test_mode = 1;
        else if (!strcmp(argv[i], "--gray")) gray = 1;
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dev") && i + 1 < argc) dev = argv[++i];
        else if (!strcmp(argv[i], "--width") && i + 1 < argc) req_w = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--height") && i + 1 < argc) req_h = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--fps") && i + 1 < argc) target_fps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--quality") && i + 1 < argc) quality = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--raw")) raw = 1;
    }
    if (scale != 1 && scale != 2 && scale != 4) scale = 2;
    if (target_fps < 1) target_fps = 1;

#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    test_mode = 1;
#else
    signal(SIGPIPE, SIG_IGN);
    if (do_probe) {
        probe_devices();
        return 0;
    }
#endif
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    int out_w = (req_w / scale) & ~1;
    int out_h = (req_h / scale) & ~1;
    uint32_t out_fourcc = gray ? FOURCC('G','R','E','Y') : FOURCC('N','V','2','1');

#ifndef _WIN32
    struct v4l2_ctx vctx;
    if (!test_mode) {
        if (v4l2_setup(&vctx, dev, req_w, req_h, target_fps) < 0)
            return 1;
        out_w = (vctx.width / scale) & ~1;
        out_h = (vctx.height / scale) & ~1;
        if (gray) {
            out_fourcc = FOURCC('G','R','E','Y');
        } else if (vctx.pixelformat == V4L2_PIX_FMT_NV12 || vctx.pixelformat == V4L2_PIX_FMT_NV12M) {
            out_fourcc = FOURCC('N','V','1','2');
        } else if (vctx.pixelformat == V4L2_PIX_FMT_YUYV) {
            out_fourcc = FOURCC('Y','U','Y','V');
        } else if (vctx.pixelformat == V4L2_PIX_FMT_GREY) {
            out_fourcc = FOURCC('G','R','E','Y');
        } else {
            out_fourcc = FOURCC('N','V','2','1');
        }
    }
#endif

    size_t max_payload = (size_t)out_w * out_h * 2 + 64;
    uint8_t *send_buf = (uint8_t *)malloc(max_payload);
    struct out_ctx octx;
    memset(&octx, 0, sizeof(octx));
    octx.jpeg = !raw;
    jpeg_enc_init(&octx.enc, quality);
    octx.jcap = max_payload + 4096;
    octx.jbuf = (uint8_t *)malloc(octx.jcap);
    octx.tmp = (uint8_t *)malloc(max_payload);
    if (!send_buf || !octx.jbuf || !octx.tmp) {
        fprintf(stderr, "ERROR sin memoria\n");
        return 1;
    }

    int sfd = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) { perror("socket"); return 1; }
    int opt = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }
    listen(sfd, 1);

    char fcc[5];
    fourcc_str(out_fourcc, fcc);
    if (octx.jpeg)
        fprintf(stderr, "=== vstream listo en puerto %d (JPEG q=%d desde %s %dx%d @ %dfps max, scale=%d) ===\n",
                port, quality, fcc, out_w, out_h, target_fps, scale);
    else
        fprintf(stderr, "=== vstream listo en puerto %d (%s %dx%d @ %dfps max, scale=%d, sin comprimir) ===\n",
                port, fcc, out_w, out_h, target_fps, scale);
    fflush(stderr);

    uint64_t frame_interval_ms = 1000ULL / (uint64_t)target_fps;
    uint32_t seq = 0;

    while (g_running) {
        int cfd = (int)accept(sfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int nodelay = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
        fprintf(stderr, "Visor conectado\n");
        fflush(stderr);

        uint64_t last_sent = 0;
        while (g_running) {
            if (test_mode) {
                uint64_t t = now_ms();
                if (t - last_sent < frame_interval_ms) {
                    sleep_ms(5);
                    continue;
                }
                last_sent = t;

                size_t ysz = (size_t)out_w * out_h;
                for (int y = 0; y < out_h; y++) {
                    for (int x = 0; x < out_w; x++) {
                        send_buf[y * out_w + x] = (uint8_t)((x + y + seq * 4) & 0xff);
                    }
                }
                size_t payload = ysz;
                if (!gray) {
                    size_t uvsz = ysz / 2;
                    for (size_t k = 0; k < uvsz; k += 2) {
                        send_buf[ysz + k]     = (uint8_t)(80 + ((seq * 2) & 0x7f));
                        send_buf[ysz + k + 1] = (uint8_t)(180 - ((seq * 2) & 0x7f));
                    }
                    payload += uvsz;
                }
                if (emit_frame(cfd, &octx, out_fourcc, out_w, out_h, send_buf, payload) < 0)
                    break;
                seq++;
                continue;
            }

#ifndef _WIN32
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(vctx.fd, &fds);
            struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
            int r = select(vctx.fd + 1, &fds, NULL, NULL, &tv);
            if (r <= 0) {
                if (r < 0 && errno == EINTR) continue;
                if (r < 0) break;
                continue;
            }

            struct v4l2_buffer buf;
            struct v4l2_plane planes[VIDEO_MAX_PLANES];
            memset(&buf, 0, sizeof(buf));
            memset(planes, 0, sizeof(planes));
            uint32_t buftype = vctx.mplane ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buf.type = buftype;
            buf.memory = V4L2_MEMORY_MMAP;
            if (vctx.mplane) {
                buf.m.planes = planes;
                buf.length = (uint32_t)vctx.nplanes;
            }
            if (xioctl(vctx.fd, VIDIOC_DQBUF, &buf) < 0) {
                if (errno == EAGAIN) continue;
                perror("VIDIOC_DQBUF");
                break;
            }

            /* Quedarse con el cuadro mas reciente: devolver los atrasados al driver */
            for (;;) {
                struct v4l2_buffer nb;
                struct v4l2_plane nplanes[VIDEO_MAX_PLANES];
                memset(&nb, 0, sizeof(nb));
                memset(nplanes, 0, sizeof(nplanes));
                nb.type = buftype;
                nb.memory = V4L2_MEMORY_MMAP;
                if (vctx.mplane) {
                    nb.m.planes = nplanes;
                    nb.length = (uint32_t)vctx.nplanes;
                }
                if (xioctl(vctx.fd, VIDIOC_DQBUF, &nb) < 0) break;
                xioctl(vctx.fd, VIDIOC_QBUF, &buf);
                buf = nb;
                memcpy(planes, nplanes, sizeof(planes));
                if (vctx.mplane) buf.m.planes = planes;
            }

            uint64_t t = now_ms();
            int broken = 0;
            if (t - last_sent >= frame_interval_ms) {
                last_sent = t;
                const uint8_t *p0 = (const uint8_t *)vctx.bufs[buf.index][0].start;
                const uint8_t *p1 = NULL;
                int s0 = vctx.stride[0];
                int s1 = vctx.stride[0];

                if (vctx.pixelformat == V4L2_PIX_FMT_YUYV) {
                    size_t payload = process_yuyv_frame(p0, vctx.width, vctx.height, s0, scale, gray, send_buf);
                    if (emit_frame(cfd, &octx, out_fourcc, out_w, out_h, send_buf, payload) < 0)
                        broken = 1;
                } else {
                    if (vctx.mplane && vctx.nplanes >= 2) {
                        p1 = (const uint8_t *)vctx.bufs[buf.index][1].start;
                        s1 = vctx.stride[1];
                    } else if (vctx.pixelformat != V4L2_PIX_FMT_GREY) {
                        p1 = p0 + (size_t)s0 * vctx.height;
                    }
                    size_t payload = process_nv_frame(p0, p1, vctx.width, vctx.height, s0, s1, scale, gray, send_buf);
                    if (emit_frame(cfd, &octx, out_fourcc, out_w, out_h, send_buf, payload) < 0)
                        broken = 1;
                }
                seq++;
            }

            if (xioctl(vctx.fd, VIDIOC_QBUF, &buf) < 0) {
                perror("VIDIOC_QBUF");
                break;
            }
            if (broken) break;
#endif
        }
        fprintf(stderr, "Visor desconectado\n");
        fflush(stderr);
        close_sock(cfd);
    }

#ifndef _WIN32
    if (!test_mode) v4l2_cleanup(&vctx);
#endif
    close_sock(sfd);
    free(send_buf);
    free(octx.jbuf);
    free(octx.tmp);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
