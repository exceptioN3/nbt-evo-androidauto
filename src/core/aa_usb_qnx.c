/* USB AOA host transport for BMW NBT EVO on QNX Neutrino 6.5.0 (libusbdi.so.2).
 * Ported from bmw-cic-mmi/aa/src/libcicaa/aa_usb_qnx.c and extended for NBT EVO:
 *   - Auto-probes local OMAP io-usb (/dev/io-usb/io-usb) AND Jacinto over qnet
 *     (/net/hu-jacinto/dev/io-usb/io-usb) plus optional usb_path.txt override
 *   - Skips Apple iPhones, hubs, mass storage, HID, audio, Ethernet/RNDIS, and Wi-Fi dongles
 *   - Interruptible wait loop via stop_flag so Disconnect responds immediately
 *   - Handles V59 already-in-accessory-mode AOA restart cleanly
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <pthread.h>
#include "aa_transport.h"

#if defined(__QNXNTO__) && !defined(EVO_HOST_TEST)
#include <sys/usbdi.h>

#define GOOGLE_VID       0x18d1
#define AOA_PID_ACC      0x2d00
#define AOA_PID_ACC_ADB  0x2d01
#define APPLE_VID        0x05ac
#define REALTEK_VID      0x0bda
#define MAXDEV           32

static usbd_device_instance_t g_inst[MAXDEV];
static int g_ninst = 0;
static int g_gen = 0;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static aa_log_fn LG = 0;

static struct usbd_connection *g_conn = 0;
static struct usbd_device *g_acc = 0;
static struct usbd_pipe *g_pin = 0, *g_pout = 0;
static struct usbd_urb *g_urb_in = 0, *g_urb_out = 0;
static unsigned char *g_bin = 0, *g_bout = 0;

typedef struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    volatile int done;
} xw_t;

static xw_t g_wout = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0 };
static xw_t g_win  = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0 };
static int g_in_pending = 0;
static unsigned g_rem_off = 0, g_rem_len = 0;

static void ins_cb(struct usbd_connection *c, usbd_device_instance_t *in) {
    (void)c;
    pthread_mutex_lock(&g_mx);
    if (g_ninst < MAXDEV) g_inst[g_ninst++] = *in;
    ++g_gen;
    pthread_mutex_unlock(&g_mx);
    if (LG) {
        LG("USB INSERT path=%d devno=%d vid=%04x pid=%04x class=%02x/%02x/%02x cfg=%d if=%d",
           in->path, in->devno, (unsigned)in->ident.vendor, (unsigned)in->ident.device,
           (unsigned)in->ident.dclass, (unsigned)in->ident.subclass, (unsigned)in->ident.protocol,
           (int)in->config, (int)in->iface);
    }
}

static void rem_cb(struct usbd_connection *c, usbd_device_instance_t *in) {
    int i;
    (void)c;
    pthread_mutex_lock(&g_mx);
    for (i = 0; i < g_ninst; ++i) {
        if (g_inst[i].path == in->path && g_inst[i].devno == in->devno) {
            g_inst[i] = g_inst[--g_ninst];
            --i;
        }
    }
    ++g_gen;
    pthread_mutex_unlock(&g_mx);
    if (LG) LG("USB REMOVE path=%d devno=%d", in->path, in->devno);
}

static int sleep_interruptible_ms(int total_ms, volatile int *stop_flag) {
    int elapsed = 0;
    while (elapsed < total_ms) {
        if (stop_flag && *stop_flag) return -1;
        usleep(100000); /* 100 ms */
        elapsed += 100;
    }
    return 0;
}

static int ctl(struct usbd_device *dev, struct usbd_pipe *p, int dir_in, int req,
               int val, int idx, void *data, int len) {
    struct usbd_urb *u = usbd_alloc_urb(0);
    unsigned char *b = len ? (unsigned char *)usbd_alloc(len) : 0;
    _uint32 st = 0, got = 0;
    int rc;
    (void)dev;
    if (!u || (len && !b)) {
        if (b) usbd_free(b);
        if (u) usbd_free_urb(u);
        return -100;
    }
    if (!dir_in && len) memcpy(b, data, (size_t)len);
    usbd_setup_vendor(u, dir_in ? URB_DIR_IN : URB_DIR_OUT, req,
                      USB_TYPE_VENDOR | USB_RECIPIENT_DEVICE, val, idx, b, len);
    rc = usbd_io(u, p, 0, 0, 2000);
    usbd_urb_status(u, &st, &got);
    if (dir_in && b && rc == 0) memcpy(data, b, got < (unsigned)len ? got : (unsigned)len);
    if (LG) {
        LG("USB ctl req=%d dir=%s rc=%d status=0x%08x len=%u",
           req, dir_in ? "IN" : "OUT", rc, (unsigned)st, (unsigned)got);
    }
    if (b) usbd_free(b);
    usbd_free_urb(u);
    if (rc) return rc;
    if ((st & USBD_URB_STATUS_MASK) != USBD_STATUS_CMP) return -101;
    return (int)got;
}

static struct usbd_pipe *open_ctl(struct usbd_device *dev) {
    struct usbd_desc_node *node;
    usbd_device_descriptor_t *dd = usbd_device_descriptor(dev, &node);
    struct usbd_pipe *p = 0;
    if (!dd) return 0;
    if (usbd_open_pipe(dev, (usbd_descriptors_t *)dd, &p) != 0) return 0;
    return p;
}

static int find_inst(int vid_acc_only, usbd_device_instance_t *out) {
    int i, found = 0;
    pthread_mutex_lock(&g_mx);
    for (i = 0; i < g_ninst && !found; ++i) {
        usbd_device_instance_t *d = &g_inst[i];
        unsigned v = d->ident.vendor, p = d->ident.device, c = d->ident.dclass;
        if (vid_acc_only) {
            if (v == GOOGLE_VID && (p == AOA_PID_ACC || p == AOA_PID_ACC_ADB) && d->iface == 0) {
                *out = *d;
                found = 1;
            }
        } else {
            /* Skip Apple, Realtek Wi-Fi/NIC, hubs (09), mass storage (08), HID (03),
             * audio (01), CDC/network (02/0a), wireless controller (e0). */
            if (v != APPLE_VID && v != REALTEK_VID &&
                c != 0x09 && c != 0x08 && c != 0x03 && c != 0x01 &&
                c != 0x02 && c != 0x0a && c != 0xe0 &&
                (c == 0x06 || c == 0xff || c == 0x00 || c == 0xef) &&
                d->iface == 0) {
                *out = *d;
                found = 1;
            }
        }
    }
    pthread_mutex_unlock(&g_mx);
    return found;
}

static int aoa_switch(usbd_device_instance_t *in) {
    static const char *ids[6] = {
        "Android",
        "Android Auto",
        "Android Auto",
        "2.0.1",
        "https://www.android.com/auto/",
        "HU-NBTEVO0001"
    };
    struct usbd_device *dev = 0;
    struct usbd_pipe *p;
    unsigned char ver[2] = {0, 0};
    int rc, i, proto;

    rc = usbd_attach(g_conn, in, 0, &dev);
    LG("AOA attach vid=%04x pid=%04x rc=%d",
       (unsigned)in->ident.vendor, (unsigned)in->ident.device, rc);
    if (rc) return -1;
    p = open_ctl(dev);
    if (!p) { LG("AOA no control pipe"); usbd_detach(dev); return -1; }
    rc = ctl(dev, p, 1, 51, 0, 0, ver, 2);
    proto = ver[0] | (ver[1] << 8);
    LG("AOA GET_PROTOCOL rc=%d protocol=%d", rc, proto);
    if (rc < 2 || proto < 1) {
        usbd_close_pipe(p);
        usbd_detach(dev);
        return -2;
    }
    for (i = 0; i < 6; ++i) {
        rc = ctl(dev, p, 0, 52, 0, i, (void *)ids[i], (int)strlen(ids[i]) + 1);
        if (rc < 0) LG("AOA SEND_STRING %d failed %d", i, rc);
    }
    rc = ctl(dev, p, 0, 53, 0, 0, 0, 0);
    LG("AOA START rc=%d", rc);
    usbd_close_pipe(p);
    usbd_detach(dev);
    return proto;
}

static int open_accessory(usbd_device_instance_t *in) {
    struct usbd_desc_node *root = 0, *node;
    usbd_descriptors_t *d;
    int i, rc;

    rc = usbd_attach(g_conn, in, 0, &g_acc);
    LG("ACC attach rc=%d", rc);
    if (rc) return -1;
    usbd_interface_descriptor(g_acc, (_uint8)in->config, (_uint8)in->iface,
                              (_uint8)in->alternate, &root);
    for (i = 0; (d = usbd_parse_descriptors(g_acc, root, USB_DESC_ENDPOINT, i, &node)) != 0; ++i) {
        unsigned addr = d->endpoint.bEndpointAddress, attr = d->endpoint.bmAttributes;
        LG("ACC endpoint addr=0x%02x attr=0x%02x maxpkt=%u",
           addr, attr, (unsigned)d->endpoint.wMaxPacketSize);
        if ((attr & 3) != USB_ATTRIB_BULK) continue;
        if ((addr & USB_ENDPOINT_IN) && !g_pin) usbd_open_pipe(g_acc, d, &g_pin);
        else if (!(addr & USB_ENDPOINT_IN) && !g_pout) usbd_open_pipe(g_acc, d, &g_pout);
    }
    if (!g_pin || !g_pout) return -2;
    g_urb_in  = usbd_alloc_urb(0);
    g_urb_out = usbd_alloc_urb(0);
    g_bin  = (unsigned char *)usbd_alloc(16384);
    g_bout = (unsigned char *)usbd_alloc(16384 + 64);
    return (g_urb_in && g_urb_out && g_bin && g_bout) ? 0 : -3;
}

static void xfer_cb(struct usbd_urb *u, struct usbd_pipe *p, void *h) {
    xw_t *w = (xw_t *)h;
    (void)u; (void)p;
    pthread_mutex_lock(&w->m);
    w->done = 1;
    pthread_cond_broadcast(&w->c);
    pthread_mutex_unlock(&w->m);
}

static int xw_wait(xw_t *w, int ms) {
    struct timespec ts;
    int r = 0;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec  += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&w->m);
    while (!w->done && r == 0) r = pthread_cond_timedwait(&w->c, &w->m, &ts);
    r = w->done;
    pthread_mutex_unlock(&w->m);
    return r;
}

static int t_send(void *ctx, const unsigned char *b, int n) {
    _uint32 st = 0, got = 0;
    int rc;
    (void)ctx;
    if (n > 16384 + 64) return -1;
    memcpy(g_bout, b, (size_t)n);
    g_wout.done = 0;
    usbd_setup_bulk(g_urb_out, URB_DIR_OUT, g_bout, n);
    rc = usbd_io(g_urb_out, g_pout, xfer_cb, &g_wout, USBD_TIME_INFINITY);
    if (rc) { LG("USB bulk out submit rc=%d", rc); return -1; }
    if (!xw_wait(&g_wout, 5000)) {
        LG("USB bulk out timeout");
        usbd_abort_pipe(g_pout);
        xw_wait(&g_wout, 500);
        return -1;
    }
    usbd_urb_status(g_urb_out, &st, &got);
    if ((st & USBD_URB_STATUS_MASK) != USBD_STATUS_CMP) {
        LG("USB bulk out st=0x%08x", (unsigned)st);
        return -1;
    }
    return (int)got;
}

static int t_recv(void *ctx, unsigned char *b, int n, int timeout_ms) {
    _uint32 st = 0, got = 0;
    int rc;
    (void)ctx;
    if (g_rem_len) {
        int k = ((int)g_rem_len < n) ? (int)g_rem_len : n;
        memcpy(b, g_bin + g_rem_off, (size_t)k);
        g_rem_off += (unsigned)k;
        g_rem_len -= (unsigned)k;
        return k;
    }
    if (!g_in_pending) {
        g_win.done = 0;
        usbd_setup_bulk(g_urb_in, URB_DIR_IN | URB_SHORT_XFER_OK, g_bin, 16384);
        rc = usbd_io(g_urb_in, g_pin, xfer_cb, &g_win, USBD_TIME_INFINITY);
        if (rc) { LG("USB bulk in submit rc=%d", rc); return -1; }
        g_in_pending = 1;
    }
    if (!xw_wait(&g_win, timeout_ms)) return 0;
    g_in_pending = 0;
    usbd_urb_status(g_urb_in, &st, &got);
    if ((st & USBD_URB_STATUS_MASK) != USBD_STATUS_CMP) {
        LG("USB bulk in st=0x%08x", (unsigned)st);
        return -1;
    }
    if ((int)got > n) {
        g_rem_off = (unsigned)n;
        g_rem_len = got - (unsigned)n;
        got = (unsigned)n;
    }
    memcpy(b, g_bin, got);
    return (int)got;
}

static int connect_usb_stack(const char *path, usbd_connect_parm_t *cp, aa_log_fn lg) {
    int rc;
    cp->path = path;
    rc = usbd_connect(cp, &g_conn);
    lg("USB usbd_connect(%s) rc=%d (%s)", path ? path : "<default>", rc, rc ? strerror(rc) : "ok");
    return rc;
}

int evo_usb_open(const char *custom_path, aa_log_fn lg, aa_status_fn st,
                 int wait_s, volatile int *stop_flag, aa_transport_t *t,
                 char *desc_out, size_t desc_cap) {
    static const char *const kDefaultPaths[] = {
        "/dev/io-usb/io-usb",
        "/net/hu-jacinto/dev/io-usb/io-usb",
        "/dev/io-usb-dcd/io-usb",
        0
    };
    usbd_funcs_t funcs = { _USBDI_NFUNCS, ins_cb, rem_cb, 0 };
    usbd_device_ident_t any = {
        USBD_CONNECT_WILDCARD, USBD_CONNECT_WILDCARD, USBD_CONNECT_WILDCARD,
        USBD_CONNECT_WILDCARD, USBD_CONNECT_WILDCARD
    };
    usbd_connect_parm_t cp;
    usbd_hcd_info_t hi;
    usbd_device_instance_t in;
    const char *used_path = 0;
    int rc = -1, s, switched = 0;

    LG = lg;
    g_ninst = 0;
    g_rem_off = g_rem_len = 0;
    g_in_pending = 0;

    memset(&cp, 0, sizeof cp);
    cp.vusb = USB_VERSION;
    cp.vusbd = USBD_VERSION;
    cp.ident = &any;
    cp.funcs = &funcs;
    cp.connect_wait = USBD_CONNECT_WAIT;

    if (custom_path && custom_path[0]) {
        rc = connect_usb_stack(custom_path, &cp, lg);
        if (rc == 0) used_path = custom_path;
    } else {
        int i;
        for (i = 0; kDefaultPaths[i]; ++i) {
            if (access(kDefaultPaths[i], F_OK) != 0) continue;
            rc = connect_usb_stack(kDefaultPaths[i], &cp, lg);
            if (rc == 0) { used_path = kDefaultPaths[i]; break; }
        }
        if (rc != 0) {
            rc = connect_usb_stack(0, &cp, lg);
            if (rc == 0) used_path = "/dev/io-usb/io-usb";
        }
    }
    if (rc != 0) return -1;

    if (desc_out && desc_cap) {
        snprintf(desc_out, desc_cap, "usb:%s", used_path ? used_path : "default");
    }
    memset(&hi, 0, sizeof hi);
    if (usbd_hcd_info(g_conn, &hi) == 0) {
        lg("USB hcd ctrl=%.8s caps=0x%x ndev=%d", hi.controller, (unsigned)hi.capabilities, hi.ndev);
    }

    if (sleep_interruptible_ms(1000, stop_flag) != 0) return -4;

    for (s = 0; s < wait_s; ++s) {
        if (stop_flag && *stop_flag) return -4;

        if (find_inst(1, &in)) {
            if (!switched) {
                lg("USB accessory already active -> AOA restart, wait 6 s");
                rc = aoa_switch(&in);
                switched = 1;
                if (rc > 0) {
                    if (sleep_interruptible_ms(6000, stop_flag) != 0) return -4;
                    continue;
                }
            }
            lg("USB accessory present vid=%04x pid=%04x",
               (unsigned)in.ident.vendor, (unsigned)in.ident.device);
            st("AA: AOA accessory detected");
            if (sleep_interruptible_ms(1000, stop_flag) != 0) return -4;
            if (open_accessory(&in) == 0) {
                t->ctx = 0;
                t->send = t_send;
                t->recv = t_recv;
                return 0;
            }
            return -3;
        }
        if (!switched && find_inst(0, &in)) {
            st("AA: phone detected, switching to AOA");
            rc = aoa_switch(&in);
            if (rc > 0) switched = 1;
            else if (rc == -2) lg("USB device not AOA capable (vid=%04x)", (unsigned)in.ident.vendor);
        }
        if (s % 5 == 0) {
            char m[64];
            snprintf(m, sizeof m, "AA: connect the phone (%d s)", wait_s - s);
            st(m);
        }
        if (sleep_interruptible_ms(1000, stop_flag) != 0) return -4;
    }

    lg("USB no accessory after %d s", wait_s);
    return -2;
}

void evo_usb_close(void) {
    if (g_in_pending && g_pin) {
        usbd_abort_pipe(g_pin);
        xw_wait(&g_win, 500);
        g_in_pending = 0;
    }
    if (g_pin)  usbd_close_pipe(g_pin);
    if (g_pout) usbd_close_pipe(g_pout);
    if (g_acc)  usbd_detach(g_acc);
    if (g_urb_in)  usbd_free_urb(g_urb_in);
    if (g_urb_out) usbd_free_urb(g_urb_out);
    if (g_bin)  usbd_free(g_bin);
    if (g_bout) usbd_free(g_bout);
    g_pin = g_pout = 0;
    g_acc = 0;
    g_urb_in = g_urb_out = 0;
    g_bin = g_bout = 0;
    if (g_conn) usbd_disconnect(g_conn);
    g_conn = 0;
    g_ninst = 0;
}

#else /* Linux host stub */

int evo_usb_open(const char *custom_path, aa_log_fn lg, aa_status_fn st,
                 int wait_s, volatile int *stop_flag, aa_transport_t *t,
                 char *desc_out, size_t desc_cap) {
    (void)custom_path; (void)wait_s; (void)stop_flag; (void)t;
    if (desc_out && desc_cap) snprintf(desc_out, desc_cap, "usb:unavailable(host)");
    if (lg) lg("USB QNX io-usb not available in Linux host build (use tcp transport)");
    if (st) st("USB unavailable on host");
    return -1;
}

void evo_usb_close(void) {}

#endif
