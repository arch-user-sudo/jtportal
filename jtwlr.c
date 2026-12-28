/*
 * jtwlr.c - ScreenCast portal backend (wlroots) with JT-style chooser.
 *
 * Build:
 *   make jtwlr
 * or:
 *   cc -O2 -Wall -Wextra -std=c11 -o jtwlr jtwlr.c \
 *     protocols/xdg-shell-protocol.c protocols/ext-image-capture-source-v1-protocol.c \
 *     protocols/ext-image-copy-capture-v1-protocol.c protocols/ext-foreign-toplevel-list-v1-protocol.c \
 *     $(pkg-config --cflags --libs cairo pangocairo wayland-client gio-unix-2.0 libpipewire-0.3) -lm -Iprotocols
 */
#define _GNU_SOURCE
#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <gio/gio.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/props.h>
#include <spa/utils/result.h>
#include <wayland-client.h>
#include "protocols/xdg-shell-client-protocol.h"
#include "protocols/ext-image-capture-source-v1-client-protocol.h"
#include "protocols/ext-image-copy-capture-v1-client-protocol.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define BUS_NAME "org.freedesktop.impl.portal.desktop.jtwlr"
#define OBJ_PATH "/org/freedesktop/portal/desktop"
#define REQ_IFACE "org.freedesktop.impl.portal.Request"
#define SESSION_IFACE "org.freedesktop.impl.portal.Session"
#define CAST_IFACE "org.freedesktop.impl.portal.ScreenCast"

typedef struct App App;
typedef struct CastSession CastSession;

typedef struct {
    struct wl_output *output;
    uint32_t global_name;
    char name[64];
    char desc[128];
    int width, height;
} Output;

struct CastSession {
    App *a;
    char session_path[256];
    char app_id[256];
    guint session_reg_id;
    int closed;
    int started;
    uint32_t node_id;

    /* chooser/start */
    GDBusMethodInvocation *start_inv;
    char start_handle[256];
    int pending_start;

    /* pipewire */
    struct pw_thread_loop *pw_loop;
    struct pw_stream *stream;

    /* capture */
    struct ext_image_capture_source_v1 *source;
    struct ext_image_copy_capture_session_v1 *copy_session;
    struct ext_image_copy_capture_frame_v1 *frame;
    struct wl_buffer *wl_buffer;
    struct wl_shm_pool *shm_pool;
    void *buf_data;
    size_t buf_size;
    int buf_stride;
    uint32_t buf_format;
    uint32_t buf_width;
    uint32_t buf_height;
    int shm_fd;
    int configured;
    int width;
    int height;
    int stride;
    Output *output;
};

struct App {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    Output outputs[8];
    int n_outputs;
    struct ext_output_image_capture_source_manager_v1 *src_mgr;
    struct ext_image_copy_capture_manager_v1 *copy_mgr;

    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
    struct wl_buffer *buf;
    void *buf_data;
    size_t buf_size;
    int buf_w, buf_h, buf_stride;
    int configured;
    int running;
    int selected;
    int hover;
    double pointer_x, pointer_y;

    GDBusConnection *bus;
    GMainContext *dbus_ctx;
    GDBusNodeInfo *node_info;
    guint owner_id;

    CastSession *sessions[16];
    int n_sessions;
    CastSession *pending_cast;

    double accent_r, accent_g, accent_b;
};

static const char *portal_xml =
"<node>"
"  <interface name='org.freedesktop.impl.portal.Request'>"
"    <method name='Close'/>"
"  </interface>"
"  <interface name='org.freedesktop.impl.portal.Session'>"
"    <method name='Close'/>"
"    <signal name='Closed'/>"
"    <property name='version' type='u' access='read'/>"
"  </interface>"
"  <interface name='org.freedesktop.impl.portal.ScreenCast'>"
"    <method name='CreateSession'>"
"      <arg type='o' name='handle' direction='in'/>"
"      <arg type='o' name='session_handle' direction='in'/>"
"      <arg type='s' name='app_id' direction='in'/>"
"      <arg type='a{sv}' name='options' direction='in'/>"
"      <arg type='u' name='response' direction='out'/>"
"      <arg type='a{sv}' name='results' direction='out'/>"
"    </method>"
"    <method name='SelectSources'>"
"      <arg type='o' name='handle' direction='in'/>"
"      <arg type='o' name='session_handle' direction='in'/>"
"      <arg type='s' name='app_id' direction='in'/>"
"      <arg type='a{sv}' name='options' direction='in'/>"
"      <arg type='u' name='response' direction='out'/>"
"      <arg type='a{sv}' name='results' direction='out'/>"
"    </method>"
"    <method name='Start'>"
"      <arg type='o' name='handle' direction='in'/>"
"      <arg type='o' name='session_handle' direction='in'/>"
"      <arg type='s' name='app_id' direction='in'/>"
"      <arg type='s' name='parent_window' direction='in'/>"
"      <arg type='a{sv}' name='options' direction='in'/>"
"      <arg type='u' name='response' direction='out'/>"
"      <arg type='a{sv}' name='results' direction='out'/>"
"    </method>"
"    <property name='AvailableSourceTypes' type='u' access='read'/>"
"    <property name='AvailableCursorModes' type='u' access='read'/>"
"    <property name='version' type='u' access='read'/>"
"  </interface>"
"</node>";

static void load_accent(App *a)
{
    a->accent_r = 0.91; a->accent_g = 0.627; a->accent_b = 0.235; /* #E8A03C */
    FILE *f = fopen("/etc/jt/accent.conf", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s && isspace((unsigned char)*s)) s++;
        if (*s == '#') s++;
        while (*s && isspace((unsigned char)*s)) s++;
        unsigned int rgb = 0;
        if (sscanf(s, "%06x", &rgb) == 1) {
            a->accent_r = ((rgb >> 16) & 0xFF) / 255.0;
            a->accent_g = ((rgb >> 8) & 0xFF) / 255.0;
            a->accent_b = (rgb & 0xFF) / 255.0;
            break;
        }
    }
    fclose(f);
}

static int create_shm_file(size_t size)
{
    char name[] = "/tmp/jtwlr-XXXXXX";
    int fd = mkstemp(name);
    if (fd < 0) return -1;
    unlink(name);
    if (ftruncate(fd, (off_t)size) < 0) { close(fd); return -1; }
    return fd;
}

static void destroy_gui_buffer(App *a)
{
    if (a->buf) { wl_buffer_destroy(a->buf); a->buf = NULL; }
    if (a->buf_data && a->buf_size) { munmap(a->buf_data, a->buf_size); a->buf_data = NULL; a->buf_size = 0; }
}
static void ensure_gui_buffer(App *a, int w, int h)
{
    int stride = w * 4;
    size_t size = (size_t)stride * (size_t)h;
    if (a->buf && a->buf_w == w && a->buf_h == h) return;
    destroy_gui_buffer(a);
    int fd = create_shm_file(size);
    if (fd < 0) return;
    a->buf_data = mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
    if (a->buf_data == MAP_FAILED) { a->buf_data = NULL; close(fd); return; }
    struct wl_shm_pool *pool = wl_shm_create_pool(a->shm, fd, (int)size);
    a->buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    a->buf_size = size; a->buf_w = w; a->buf_h = h; a->buf_stride = stride;
}

static void draw_chooser(App *a)
{
    if (!a->surface || !a->configured) return;
    ensure_gui_buffer(a, a->buf_w > 0 ? a->buf_w : 460, a->buf_h > 0 ? a->buf_h : 280);
    if (!a->buf_data) return;
    int w=a->buf_w,h=a->buf_h;
    cairo_surface_t *cs = cairo_image_surface_create_for_data((unsigned char*)a->buf_data, CAIRO_FORMAT_ARGB32, w, h, a->buf_stride);
    cairo_t *cr = cairo_create(cs);
    cairo_set_source_rgb(cr, 0.012,0.012,0.012); cairo_paint(cr);

    PangoLayout *pl = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_from_string("Liberation Sans 11");
    pango_layout_set_font_description(pl, fd); pango_font_description_free(fd);

    cairo_set_source_rgb(cr,1,1,1); pango_layout_set_text(pl,"Share Screen",-1); cairo_move_to(cr,20,18); pango_cairo_show_layout(cr,pl);
    PangoFontDescription *fd2 = pango_font_description_from_string("Liberation Sans 9");
    pango_layout_set_font_description(pl,fd2); pango_font_description_free(fd2);
    cairo_set_source_rgba(cr,1,1,1,0.7); pango_layout_set_text(pl,"Select an output to share.",-1); cairo_move_to(cr,20,44); pango_cairo_show_layout(cr,pl);

    int y=80;
    for (int i=0;i<a->n_outputs;i++) {
        double row_h=36; int sel=(i==a->selected); int hov=(i==a->hover);
        if (sel) { cairo_set_source_rgba(cr,a->accent_r,a->accent_g,a->accent_b,0.22); cairo_rectangle(cr,16,y-4,w-32,row_h); cairo_fill(cr);
                   cairo_set_source_rgba(cr,a->accent_r,a->accent_g,a->accent_b,0.9); cairo_rectangle(cr,16,y-4,3,row_h); cairo_fill(cr); }
        else if (hov) { cairo_set_source_rgba(cr,1,1,1,0.06); cairo_rectangle(cr,16,y-4,w-32,row_h); cairo_fill(cr); }
        cairo_set_source_rgb(cr,1,1,1);
        char label[160];
        const char *nm = a->outputs[i].name[0]?a->outputs[i].name:"Output";
        if (a->outputs[i].width>0) snprintf(label,sizeof label,"%s (%dx%d)", nm, a->outputs[i].width, a->outputs[i].height);
        else snprintf(label,sizeof label,"%s", nm);
        pango_layout_set_text(pl,label,-1); cairo_move_to(cr,30,y+2); pango_cairo_show_layout(cr,pl);
        y+=42;
    }
    if (a->n_outputs==0) { cairo_set_source_rgba(cr,1,1,1,0.6); pango_layout_set_text(pl,"No outputs found.",-1); cairo_move_to(cr,30,y+2); pango_cairo_show_layout(cr,pl); }

    /* buttons */
    int btn_w=90, btn_h=30; int share_x=w-20-btn_w; int cancel_x=share_x-10-btn_w; int by=h-20-btn_h;
    cairo_set_source_rgba(cr,1,1,1,0.08); cairo_rectangle(cr,cancel_x,by,btn_w,btn_h); cairo_fill(cr);
    cairo_set_source_rgb(cr,1,1,1); pango_layout_set_text(pl,"Cancel",-1); int tw,th; pango_layout_get_pixel_size(pl,&tw,&th);
    cairo_move_to(cr,cancel_x+(btn_w-tw)/2, by+(btn_h-th)/2); pango_cairo_show_layout(cr,pl);
    cairo_set_source_rgba(cr,a->accent_r,a->accent_g,a->accent_b,0.95); cairo_rectangle(cr,share_x,by,btn_w,btn_h); cairo_fill(cr);
    cairo_set_source_rgb(cr,0.02,0.02,0.02); pango_layout_set_text(pl,"Share",-1); pango_layout_get_pixel_size(pl,&tw,&th);
    cairo_move_to(cr,share_x+(btn_w-tw)/2, by+(btn_h-th)/2); pango_cairo_show_layout(cr,pl);

    g_object_unref(pl); cairo_destroy(cr); cairo_surface_destroy(cs);
    wl_surface_attach(a->surface,a->buf,0,0); wl_surface_damage_buffer(a->surface,0,0,w,h); wl_surface_commit(a->surface);
}

static void cast_session_destroy(CastSession *cs);
static void cast_start_stream(App *a, CastSession *cs, Output *out);

static void xdg_surface_configure(void *data, struct xdg_surface *xs, uint32_t serial)
{ App*a=data; xdg_surface_ack_configure(xs,serial); a->configured=1; draw_chooser(a); }
static const struct xdg_surface_listener xdg_surface_listener = { .configure=xdg_surface_configure };
static void xdg_toplevel_configure(void *data, struct xdg_toplevel *tl, int32_t w, int32_t h, struct wl_array *states)
{ (void)tl;(void)states; App*a=data; if(w>0)a->buf_w=w; if(h>0)a->buf_h=h; }
static void xdg_toplevel_close(void *data, struct xdg_toplevel *tl)
{ (void)tl; App*a=data; /* cancel pending */ if(a->pending_cast && a->pending_cast->start_inv){ g_dbus_method_invocation_return_value(a->pending_cast->start_inv,g_variant_new("(ua{sv})",(guint32)1,g_variant_new_array(G_VARIANT_TYPE("{sv}"),NULL,0))); a->pending_cast->start_inv=NULL; a->pending_cast->pending_start=0; a->pending_cast=NULL; }
  if(a->surface){ wl_surface_attach(a->surface,NULL,0,0); wl_surface_commit(a->surface);} }
static const struct xdg_toplevel_listener xdg_toplevel_listener = { .configure=xdg_toplevel_configure, .close=xdg_toplevel_close };

static void wm_base_ping(void *data, struct xdg_wm_base *wm, uint32_t serial){ (void)data; xdg_wm_base_pong(wm, serial); }
static const struct xdg_wm_base_listener wm_base_listener = { .ping = wm_base_ping };

static int pick_row(App *a, double y){ int row_y=80; for(int i=0;i<a->n_outputs;i++){ if(y>=row_y-4 && y<=row_y+32) return i; row_y+=42;} return -1; }
static bool in_rect(double x,double y,double rx,double ry,double rw,double rh){ return x>=rx&&x<=rx+rw&&y>=ry&&y<=ry+rh; }

static void finish_start_success(App *a, CastSession *cs)
{
    if (!cs || !cs->start_inv) return;
    GVariantBuilder rb; g_variant_builder_init(&rb, G_VARIANT_TYPE("a{sv}"));
    GVariantBuilder streams; g_variant_builder_init(&streams, G_VARIANT_TYPE("a(ua{sv})"));
    GVariantBuilder props; g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&props, "{sv}", "size", g_variant_new("(ii)", cs->width, cs->height));
    g_variant_builder_add(&props, "{sv}", "source_type", g_variant_new_uint32(1));
    g_variant_builder_add(&streams, "(ua{sv})", (guint32)cs->node_id, &props);
    g_variant_builder_add(&rb, "{sv}", "streams", g_variant_builder_end(&streams));
    GVariant *results = g_variant_ref_sink(g_variant_builder_end(&rb));
    g_dbus_method_invocation_return_value(cs->start_inv, g_variant_new("(u@a{sv})", (guint32)0, results));
    g_variant_unref(results);
    cs->start_inv = NULL; cs->pending_start = 0; a->pending_cast = NULL;
}

static void finish_start_cancel(App *a, CastSession *cs)
{
    if (!cs || !cs->start_inv) return;
    g_dbus_method_invocation_return_value(cs->start_inv, g_variant_new("(ua{sv})", (guint32)1, g_variant_new_array(G_VARIANT_TYPE("{sv}"), NULL, 0)));
    cs->start_inv = NULL; cs->pending_start = 0; a->pending_cast = NULL;
}

static void pointer_handle_button(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time, uint32_t button, uint32_t state)
{
    (void)p;(void)serial;(void)time;(void)button;
    App *a=data; if (state!=WL_POINTER_BUTTON_STATE_PRESSED) return;
    int r = pick_row(a, a->pointer_y);
    if (r>=0 && r<a->n_outputs) { a->selected=r; draw_chooser(a); }
    int w=a->buf_w>0?a->buf_w:460, h=a->buf_h>0?a->buf_h:280;
    int btn_w=90,btn_h=30, share_x=w-20-btn_w, cancel_x=share_x-10-btn_w, by=h-20-btn_h;
    if (in_rect(a->pointer_x,a->pointer_y,cancel_x,by,btn_w,btn_h)) {
        if (a->pending_cast) finish_start_cancel(a,a->pending_cast);
        if (a->surface) { wl_surface_attach(a->surface,NULL,0,0); wl_surface_commit(a->surface); }
        return;
    }
    if (in_rect(a->pointer_x,a->pointer_y,share_x,by,btn_w,btn_h)) {
        if (a->pending_cast && a->selected>=0 && a->selected<a->n_outputs) {
            Output *out=&a->outputs[a->selected];
            cast_start_stream(a, a->pending_cast, out);
            if (a->pending_cast->started) finish_start_success(a,a->pending_cast);
            else finish_start_cancel(a,a->pending_cast);
        } else if (a->pending_cast) {
            finish_start_cancel(a,a->pending_cast);
        }
        if (a->surface) { wl_surface_attach(a->surface,NULL,0,0); wl_surface_commit(a->surface); }
        return;
    }
}
static void pointer_handle_motion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t sx, wl_fixed_t sy)
{ (void)p;(void)time; App*a=data; a->pointer_x=wl_fixed_to_double(sx); a->pointer_y=wl_fixed_to_double(sy); int r=pick_row(a,a->pointer_y); if(r!=a->hover){a->hover=r; draw_chooser(a);} }
static void pointer_handle_enter(void*d, struct wl_pointer*p,uint32_t s,struct wl_surface*sf,wl_fixed_t x,wl_fixed_t y){(void)p;(void)s;(void)sf; pointer_handle_motion(d,NULL,0,x,y);} 
static void pointer_handle_leave(void*d, struct wl_pointer*p,uint32_t s,struct wl_surface*sf){(void)p;(void)s;(void)sf; App*a=d; a->hover=-1; draw_chooser(a);} 
static void pointer_handle_axis(void*d,struct wl_pointer*p,uint32_t t,uint32_t ax,wl_fixed_t v){(void)d;(void)p;(void)t;(void)ax;(void)v;}
static void pointer_handle_frame(void*d,struct wl_pointer*p){(void)d;(void)p;}
static void pointer_handle_axis_source(void*d,struct wl_pointer*p,uint32_t s){(void)d;(void)p;(void)s;}
static void pointer_handle_axis_stop(void*d,struct wl_pointer*p,uint32_t t,uint32_t ax){(void)d;(void)p;(void)t;(void)ax;}
static void pointer_handle_axis_discrete(void*d,struct wl_pointer*p,uint32_t ax,int32_t disc){(void)d;(void)p;(void)ax;(void)disc;}
static const struct wl_pointer_listener pointer_listener = {
    .enter=pointer_handle_enter,.leave=pointer_handle_leave,.motion=pointer_handle_motion,
    .button=pointer_handle_button,.axis=pointer_handle_axis,.frame=pointer_handle_frame,
    .axis_source=pointer_handle_axis_source,.axis_stop=pointer_handle_axis_stop,.axis_discrete=pointer_handle_axis_discrete
};
static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps)
{
    App*a=data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !a->pointer) { a->pointer=wl_seat_get_pointer(seat); wl_pointer_add_listener(a->pointer,&pointer_listener,a); }
}
static void seat_name(void*d, struct wl_seat*s, const char*n){(void)d;(void)s;(void)n;}
static const struct wl_seat_listener seat_listener = { .capabilities=seat_capabilities, .name=seat_name };

static void cast_stream_state_changed(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{ (void)data;(void)old;(void)state;(void)error; }
static const struct pw_stream_events cast_stream_events = { PW_VERSION_STREAM_EVENTS, .state_changed = cast_stream_state_changed };

static void cast_capture_frame(CastSession *cs);

static void cast_frame_ready(void *data, struct ext_image_copy_capture_frame_v1 *frame)
{
    (void)frame; CastSession *cs=data;
    if (!cs || cs->closed || !cs->buf_data) { if(cs && cs->frame){ext_image_copy_capture_frame_v1_destroy(cs->frame); cs->frame=NULL;} return; }
    if (cs->stream && cs->pw_loop) {
        pw_thread_loop_lock(cs->pw_loop);
        struct pw_buffer *b = pw_stream_dequeue_buffer(cs->stream);
        if (b && b->buffer->datas[0].data) {
            struct spa_buffer *buf=b->buffer;
            uint8_t *dst=buf->datas[0].data; int dst_stride=buf->datas[0].chunk->stride; if(dst_stride<=0) dst_stride=(int)cs->buf_width*4;
            int maxsz=(int)buf->datas[0].maxsize; int copy_h=(int)cs->buf_height; if(dst_stride*copy_h>maxsz) copy_h=maxsz/dst_stride;
            for(int y=0;y<copy_h;y++){
                const uint8_t *srow=(const uint8_t*)cs->buf_data + (size_t)y*(size_t)cs->buf_stride;
                uint8_t *drow=dst + y*dst_stride;
                for(uint32_t x=0;x<cs->buf_width;x++){
                    /* assume XR24/XRGB8888 in little endian memory: B,G,R,X */
                    uint8_t b0=srow[x*4+0], g0=srow[x*4+1], r0=srow[x*4+2], a0=srow[x*4+3];
                    drow[x*4+0]=b0; drow[x*4+1]=g0; drow[x*4+2]=r0; drow[x*4+3]= (cs->buf_format==WL_SHM_FORMAT_ARGB8888)?a0:255;
                }
            }
            buf->datas[0].chunk->offset=0; buf->datas[0].chunk->size=(uint32_t)(dst_stride*copy_h); buf->datas[0].chunk->stride=dst_stride;
            pw_stream_queue_buffer(cs->stream,b);
        } else if (b) {
            pw_stream_queue_buffer(cs->stream,b);
        }
        pw_thread_loop_unlock(cs->pw_loop);
    }
    if (cs->frame) { ext_image_copy_capture_frame_v1_destroy(cs->frame); cs->frame=NULL; }
    cast_capture_frame(cs);
}
static void cast_frame_failed(void *data, struct ext_image_copy_capture_frame_v1 *frame, uint32_t reason)
{ (void)frame;(void)reason; CastSession*cs=data; if(!cs) return; if(cs->frame){ext_image_copy_capture_frame_v1_destroy(cs->frame); cs->frame=NULL;} if(!cs->closed) cast_capture_frame(cs); }
static void cast_frame_transform(void*d,struct ext_image_copy_capture_frame_v1*f,uint32_t t){(void)d;(void)f;(void)t;}
static void cast_frame_damage(void*d,struct ext_image_copy_capture_frame_v1*f,int32_t x,int32_t y,int32_t w,int32_t h){(void)d;(void)f;(void)x;(void)y;(void)w;(void)h;}
static void cast_frame_presentation_time(void*d,struct ext_image_copy_capture_frame_v1*f,uint32_t a,uint32_t b,uint32_t c){(void)d;(void)f;(void)a;(void)b;(void)c;}
static const struct ext_image_copy_capture_frame_v1_listener cast_frame_listener = {
    .transform=cast_frame_transform,.damage=cast_frame_damage,.presentation_time=cast_frame_presentation_time,
    .ready=cast_frame_ready,.failed=cast_frame_failed
};

static void cast_capture_frame(CastSession *cs)
{
    if (!cs || cs->closed || !cs->copy_session || !cs->wl_buffer || cs->frame) return;
    cs->frame = ext_image_copy_capture_session_v1_create_frame(cs->copy_session);
    if (!cs->frame) return;
    ext_image_copy_capture_frame_v1_add_listener(cs->frame, &cast_frame_listener, cs);
    ext_image_copy_capture_frame_v1_attach_buffer(cs->frame, cs->wl_buffer);
    ext_image_copy_capture_frame_v1_damage_buffer(cs->frame, 0,0,(int32_t)cs->buf_width,(int32_t)cs->buf_height);
    ext_image_copy_capture_frame_v1_capture(cs->frame);
    wl_display_flush(cs->a->display);
}

static uint32_t normalize_shm_format(uint32_t fmt)
{
    switch(fmt){
    case 0x34325241U: return WL_SHM_FORMAT_ARGB8888; /* AR24 */
    case 0x34325258U: return WL_SHM_FORMAT_XRGB8888; /* XR24 */
    default: return fmt;
    }
}
static void cast_session_buffer_size(void*data,struct ext_image_copy_capture_session_v1*s,uint32_t w,uint32_t h){(void)s; CastSession*cs=data; if(cs){cs->buf_width=w;cs->buf_height=h;}}
static void cast_session_shm_format(void*data,struct ext_image_copy_capture_session_v1*s,uint32_t fmt){(void)s; CastSession*cs=data; if(!cs) return; fmt=normalize_shm_format(fmt); if(cs->buf_format==0||fmt==WL_SHM_FORMAT_XRGB8888||fmt==WL_SHM_FORMAT_ARGB8888) cs->buf_format=fmt; }
static void cast_session_dmabuf_device(void*d,struct ext_image_copy_capture_session_v1*s,struct wl_array*a){(void)d;(void)s;(void)a;}
static void cast_session_dmabuf_format(void*d,struct ext_image_copy_capture_session_v1*s,uint32_t f,struct wl_array*m){(void)d;(void)s;(void)f;(void)m;}
static void cast_session_done(void *data, struct ext_image_copy_capture_session_v1 *session)
{
    (void)session; CastSession *cs=data; if(!cs||cs->configured) return;
    if(cs->buf_width==0||cs->buf_height==0){cs->buf_width=1920;cs->buf_height=1080;}
    if(cs->buf_format==0) cs->buf_format=WL_SHM_FORMAT_XRGB8888;
    cs->buf_stride = (int)cs->buf_width*4; cs->buf_size=(size_t)cs->buf_stride*(size_t)cs->buf_height;
    cs->shm_fd = create_shm_file(cs->buf_size); if(cs->shm_fd<0) return;
    cs->buf_data = mmap(NULL,cs->buf_size,PROT_READ|PROT_WRITE,MAP_SHARED,cs->shm_fd,0);
    if(cs->buf_data==MAP_FAILED){cs->buf_data=NULL; close(cs->shm_fd); cs->shm_fd=-1; return;}
    cs->shm_pool = wl_shm_create_pool(cs->a->shm, cs->shm_fd, (int)cs->buf_size);
    cs->wl_buffer = wl_shm_pool_create_buffer(cs->shm_pool,0,(int32_t)cs->buf_width,(int32_t)cs->buf_height,cs->buf_stride,cs->buf_format);
    cs->configured=1; cs->width=(int)cs->buf_width; cs->height=(int)cs->buf_height; cs->stride=cs->buf_stride;
}
static void cast_session_stopped(void *data, struct ext_image_copy_capture_session_v1 *session){(void)session; CastSession*cs=data; if(cs) cs->closed=1;}
static const struct ext_image_copy_capture_session_v1_listener cast_session_listener = {
    .buffer_size=cast_session_buffer_size,.shm_format=cast_session_shm_format,.dmabuf_device=cast_session_dmabuf_device,
    .dmabuf_format=cast_session_dmabuf_format,.done=cast_session_done,.stopped=cast_session_stopped
};

static void cast_session_destroy(CastSession *cs)
{
    if(!cs) return;
    if(cs->frame){ext_image_copy_capture_frame_v1_destroy(cs->frame); cs->frame=NULL;}
    if(cs->copy_session){ext_image_copy_capture_session_v1_destroy(cs->copy_session); cs->copy_session=NULL;}
    if(cs->source){ext_image_capture_source_v1_destroy(cs->source); cs->source=NULL;}
    if(cs->wl_buffer){wl_buffer_destroy(cs->wl_buffer); cs->wl_buffer=NULL;}
    if(cs->shm_pool){wl_shm_pool_destroy(cs->shm_pool); cs->shm_pool=NULL;}
    if(cs->buf_data && cs->buf_size){munmap(cs->buf_data,cs->buf_size); cs->buf_data=NULL;}
    if(cs->shm_fd>=0){close(cs->shm_fd); cs->shm_fd=-1;}
    if(cs->stream){ if(cs->pw_loop) pw_thread_loop_lock(cs->pw_loop); pw_stream_destroy(cs->stream); if(cs->pw_loop) pw_thread_loop_unlock(cs->pw_loop); cs->stream=NULL; }
    if(cs->pw_loop){ pw_thread_loop_stop(cs->pw_loop); pw_thread_loop_destroy(cs->pw_loop); cs->pw_loop=NULL; }
    if(cs->session_reg_id && cs->a && cs->a->bus) g_dbus_connection_unregister_object(cs->a->bus, cs->session_reg_id);
    free(cs);
}

static void cast_start_stream(App *a, CastSession *cs, Output *out)
{
    static bool pw_inited=false; if(!pw_inited){ pw_init(NULL,NULL); pw_inited=true; }
    if(!a->copy_mgr || !a->src_mgr || !out || !out->output) return;
    cs->output = out; cs->shm_fd = -1;
    cs->source = ext_output_image_capture_source_manager_v1_create_source(a->src_mgr, out->output);
    if(!cs->source) return;
    cs->copy_session = ext_image_copy_capture_manager_v1_create_session(a->copy_mgr, cs->source, 0);
    if(!cs->copy_session) return;
    ext_image_copy_capture_session_v1_add_listener(cs->copy_session, &cast_session_listener, cs);
    wl_display_roundtrip(a->display);
    wl_display_roundtrip(a->display);
    if(!cs->configured || cs->width<=0 || cs->height<=0) return;

    cs->pw_loop = pw_thread_loop_new("jtwlr-screencast", NULL);
    if(!cs->pw_loop) return;
    cs->stream = pw_stream_new_simple(
        pw_thread_loop_get_loop(cs->pw_loop), "jtwlr-screencast",
        pw_properties_new(PW_KEY_MEDIA_TYPE,"Video", PW_KEY_MEDIA_CATEGORY,"Capture", PW_KEY_MEDIA_ROLE,"Screen",
                          PW_KEY_NODE_NAME,"jtwlr-screencast", PW_KEY_NODE_DESCRIPTION,"JTWLr ScreenCast", NULL),
        &cast_stream_events, cs);
    if(!cs->stream) return;

    uint8_t buffer[1024]; struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer,sizeof(buffer));
    struct spa_video_info_raw info = (struct spa_video_info_raw){0};
    info.format = SPA_VIDEO_FORMAT_BGRx;
    info.size.width = (uint32_t)cs->width; info.size.height = (uint32_t)cs->height;
    info.framerate.num = 60; info.framerate.denom = 1;
    const struct spa_pod *params[1]; params[0] = spa_format_video_raw_build(&b, SPA_PARAM_EnumFormat, &info);

    pw_thread_loop_lock(cs->pw_loop);
    int res = pw_stream_connect(cs->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
        (enum pw_stream_flags)(PW_STREAM_FLAG_DRIVER|PW_STREAM_FLAG_MAP_BUFFERS), params, 1);
    if(res < 0){ pw_thread_loop_unlock(cs->pw_loop); return; }
    pw_thread_loop_start(cs->pw_loop);
    pw_thread_loop_unlock(cs->pw_loop);
    for(int i=0;i<50;i++){ cs->node_id = pw_stream_get_node_id(cs->stream); if(cs->node_id!=SPA_ID_INVALID && cs->node_id!=0) break; g_usleep(20000);} 
    cs->node_id = pw_stream_get_node_id(cs->stream);
    if(cs->node_id==SPA_ID_INVALID) cs->node_id=0;

    cast_capture_frame(cs);
    cs->started = 1;
}

/* ---- DBus ---- */
static void session_method(GDBusConnection*c,const char*sender,const char*obj,const char*iface,const char*method,GVariant*params,GDBusMethodInvocation*inv,gpointer user)
{ (void)c;(void)sender;(void)obj;(void)iface;(void)params; CastSession*cs=user;
  if(strcmp(method,"Close")==0){ cs->closed=1; g_dbus_method_invocation_return_value(inv,NULL); return; }
  g_dbus_method_invocation_return_error(inv,G_DBUS_ERROR,G_DBUS_ERROR_NOT_SUPPORTED,"nope"); }
static GVariant* session_get_prop(GDBusConnection*c,const char*s,const char*o,const char*i,const char*n,GError**e,gpointer u){(void)c;(void)s;(void)o;(void)i;(void)u;(void)e; if(strcmp(n,"version")==0) return g_variant_new_uint32(1); return NULL;}
static const GDBusInterfaceVTable session_vtable = { session_method, session_get_prop, NULL, {0} };

static CastSession* find_session(App*a, const char*path){ for(int i=0;i<a->n_sessions;i++) if(a->sessions[i] && strcmp(a->sessions[i]->session_path,path)==0) return a->sessions[i]; return NULL; }

static void method_call(GDBusConnection *c, const char *sender, const char *obj, const char *iface,
                        const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer user)
{
    (void)c;(void)sender;(void)obj; App*a=user;
    if (strcmp(iface, CAST_IFACE)==0) {
        if (strcmp(method,"CreateSession")==0) {
            const char *handle=NULL,*session_handle=NULL,*app_id=NULL;
            g_variant_get(params,"(&o&o&s@a{sv})",&handle,&session_handle,&app_id,NULL);
            CastSession *cs=calloc(1,sizeof(*cs)); cs->a=a; cs->shm_fd=-1;
            snprintf(cs->session_path,sizeof cs->session_path,"%s",session_handle);
            snprintf(cs->app_id,sizeof cs->app_id,"%s",app_id?app_id:"");
            GError*err=NULL; GDBusInterfaceInfo *sinfo = g_dbus_node_info_lookup_interface(a->node_info, SESSION_IFACE);
            if(sinfo) cs->session_reg_id = g_dbus_connection_register_object(a->bus, cs->session_path, sinfo, &session_vtable, cs, NULL, &err);
            if(err){ g_error_free(err); err=NULL; }
            if(a->n_sessions < 16) a->sessions[a->n_sessions++]=cs;
            g_dbus_method_invocation_return_value(inv, g_variant_new("(u@a{sv})", (guint32)0, g_variant_new_array(G_VARIANT_TYPE("{sv}"), NULL, 0)));
            return;
        }
        if (strcmp(method,"SelectSources")==0) {
            g_dbus_method_invocation_return_value(inv, g_variant_new("(u@a{sv})", (guint32)0, g_variant_new_array(G_VARIANT_TYPE("{sv}"), NULL, 0)));
            return;
        }
        if (strcmp(method,"Start")==0) {
            const char *handle=NULL,*session_handle=NULL,*app_id=NULL,*parent=NULL; GVariant *opts=NULL;
            g_variant_get(params,"(&o&o&s&s@a{sv})",&handle,&session_handle,&app_id,&parent,&opts); if(opts) g_variant_unref(opts);
            CastSession *cs = find_session(a, session_handle);
            if(!cs){ g_dbus_method_invocation_return_value(inv, g_variant_new("(ua{sv})",(guint32)2,g_variant_new_array(G_VARIANT_TYPE("{sv}"),NULL,0))); return; }
            /* if only one output, auto-select */
            if (a->n_outputs <= 1) {
                Output *out = a->n_outputs>0 ? &a->outputs[0] : NULL;
                if(!out){ g_dbus_method_invocation_return_value(inv, g_variant_new("(ua{sv})",(guint32)2,g_variant_new_array(G_VARIANT_TYPE("{sv}"),NULL,0))); return; }
                cast_start_stream(a, cs, out);
                if(!cs->started){ g_dbus_method_invocation_return_value(inv, g_variant_new("(ua{sv})",(guint32)2,g_variant_new_array(G_VARIANT_TYPE("{sv}"),NULL,0))); return; }
                GVariantBuilder rb; g_variant_builder_init(&rb, G_VARIANT_TYPE("a{sv}"));
                GVariantBuilder streams; g_variant_builder_init(&streams, G_VARIANT_TYPE("a(ua{sv})"));
                GVariantBuilder props; g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
                g_variant_builder_add(&props, "{sv}", "size", g_variant_new("(ii)", cs->width, cs->height));
                g_variant_builder_add(&props, "{sv}", "source_type", g_variant_new_uint32(1));
                g_variant_builder_add(&streams, "(ua{sv})", (guint32)cs->node_id, &props);
                g_variant_builder_add(&rb, "{sv}", "streams", g_variant_builder_end(&streams));
                g_dbus_method_invocation_return_value(inv, g_variant_new("(u@a{sv})", (guint32)0, g_variant_builder_end(&rb)));
                return;
            }
            /* show chooser window and defer response */
            cs->start_inv = inv;
            snprintf(cs->start_handle,sizeof cs->start_handle,"%s",handle);
            cs->pending_start = 1;
            a->pending_cast = cs;
            a->selected = 0;
            wl_surface_attach(a->surface, NULL, 0, 0);
            wl_surface_commit(a->surface); /* ensure mapped */
            draw_chooser(a);
            return;
        }
    }
    if (strcmp(iface, SESSION_IFACE)==0 && strcmp(method,"Close")==0) { g_dbus_method_invocation_return_value(inv,NULL); return; }
    g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_NOT_SUPPORTED, "Not implemented: %s.%s", iface, method);
}
static GVariant *get_prop(GDBusConnection*c,const char*s,const char*o,const char*i,const char*n,GError**e,gpointer u)
{
    (void)c;(void)s;(void)o;(void)u;(void)e;
    if (strcmp(n,"version")==0) { if (strcmp(i,CAST_IFACE)==0) return g_variant_new_uint32(1); if (strcmp(i,SESSION_IFACE)==0) return g_variant_new_uint32(1); }
    if (strcmp(i,CAST_IFACE)==0 && strcmp(n,"AvailableSourceTypes")==0) return g_variant_new_uint32(1);
    if (strcmp(i,CAST_IFACE)==0 && strcmp(n,"AvailableCursorModes")==0) return g_variant_new_uint32(1);
    return NULL;
}
static const GDBusInterfaceVTable vtable = { method_call, get_prop, NULL, {0} };
static void on_bus_acquired(GDBusConnection *c, const char *name, gpointer user)
{
    (void)name; App*a=user; a->bus=c; GError*err=NULL; a->node_info = g_dbus_node_info_new_for_xml(portal_xml,&err);
    if(err){ g_error_free(err); return; }
    for(int i=0;a->node_info->interfaces && a->node_info->interfaces[i];i++) g_dbus_connection_register_object(c, OBJ_PATH, a->node_info->interfaces[i], &vtable, a, NULL, NULL);
}
static void on_name_acquired(GDBusConnection*c,const char*n,gpointer u){(void)c;(void)u; fprintf(stderr,"jtwlr: acquired %s\n",n);} 
static void on_name_lost(GDBusConnection*c,const char*n,gpointer u){(void)c;(void)n;(void)u; fprintf(stderr,"jtwlr: name lost\n");}

static void registry_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    (void)ver; App *a=data;
    if (strcmp(iface, wl_compositor_interface.name)==0) a->compositor = wl_registry_bind(reg,name,&wl_compositor_interface,4);
    else if (strcmp(iface, wl_shm_interface.name)==0) a->shm = wl_registry_bind(reg,name,&wl_shm_interface,1);
    else if (strcmp(iface, xdg_wm_base_interface.name)==0) { a->wm_base = wl_registry_bind(reg,name,&xdg_wm_base_interface,1); xdg_wm_base_add_listener(a->wm_base,&wm_base_listener,a); }
    else if (strcmp(iface, wl_seat_interface.name)==0) { a->seat = wl_registry_bind(reg,name,&wl_seat_interface,5); wl_seat_add_listener(a->seat,&seat_listener,a); }
    else if (strcmp(iface, wl_output_interface.name)==0) {
        if (a->n_outputs < 8) { Output *o=&a->outputs[a->n_outputs++]; memset(o,0,sizeof(*o)); o->output=wl_registry_bind(reg,name,&wl_output_interface,2); o->global_name=name; snprintf(o->name,sizeof o->name,"output-%u",name); }
    } else if (strcmp(iface, ext_output_image_capture_source_manager_v1_interface.name)==0)
        a->src_mgr = wl_registry_bind(reg,name,&ext_output_image_capture_source_manager_v1_interface,1);
    else if (strcmp(iface, ext_image_copy_capture_manager_v1_interface.name)==0)
        a->copy_mgr = wl_registry_bind(reg,name,&ext_image_copy_capture_manager_v1_interface,1);
}
static void registry_remove(void*d, struct wl_registry*r, uint32_t n){(void)d;(void)r;(void)n;}
static const struct wl_registry_listener registry_listener = { .global=registry_global, .global_remove=registry_remove };

int main(void)
{
    App a; memset(&a,0,sizeof a); a.running=1; a.hover=-1; a.selected=0;
    load_accent(&a);
    a.display = wl_display_connect(NULL);
    if(!a.display){ fprintf(stderr,"jtwlr: cannot connect to Wayland display\n"); return 1; }
    a.registry = wl_display_get_registry(a.display);
    wl_registry_add_listener(a.registry,&registry_listener,&a);
    wl_display_roundtrip(a.display);
    wl_display_roundtrip(a.display);

    a.buf_w=460; a.buf_h=280;
    a.surface = wl_compositor_create_surface(a.compositor);
    a.xdg_surface = xdg_wm_base_get_xdg_surface(a.wm_base, a.surface);
    xdg_surface_add_listener(a.xdg_surface,&xdg_surface_listener,&a);
    a.toplevel = xdg_surface_get_toplevel(a.xdg_surface);
    xdg_toplevel_add_listener(a.toplevel,&xdg_toplevel_listener,&a);
    xdg_toplevel_set_title(a.toplevel,"Share Screen");
    xdg_toplevel_set_app_id(a.toplevel,"jtwlr");
    /* window is mapped when a chooser is needed */

    a.dbus_ctx = g_main_context_default();
    a.owner_id = g_bus_own_name(G_BUS_TYPE_SESSION, BUS_NAME, G_BUS_NAME_OWNER_FLAGS_NONE,
        on_bus_acquired, on_name_acquired, on_name_lost, &a, NULL);

    while(a.running){
        while (g_main_context_pending(a.dbus_ctx)) g_main_context_iteration(a.dbus_ctx, FALSE);
        wl_display_dispatch_pending(a.display);
        wl_display_flush(a.display);
        struct pollfd pfd = { .fd = wl_display_get_fd(a.display), .events = POLLIN };
        poll(&pfd, 1, 16);
        if (pfd.revents & POLLIN) wl_display_dispatch(a.display);
    }

    for(int i=0;i<a.n_sessions;i++) if(a.sessions[i]) cast_session_destroy(a.sessions[i]);
    if(a.owner_id) g_bus_unown_name(a.owner_id);
    destroy_gui_buffer(&a);
    if(a.display) wl_display_disconnect(a.display);
    return 0;
}
