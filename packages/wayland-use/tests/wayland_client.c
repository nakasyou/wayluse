#define _GNU_SOURCE
#include <wayland-client.h>
#include "xdg-shell-client.h"
#include "../wayland_bootstrap.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static struct wl_compositor *compositor;
static struct wl_display *test_display;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct xdg_wm_base *wm;
static struct wl_surface *surface;
static struct wl_buffer *buffer;
static struct xdg_surface *root_xdg, *popup_xdg;
static struct xdg_popup *popup;
static struct wl_surface *popup_surface;
static struct wl_buffer *popup_buffer;
static int popup_enabled, popup_mapped, dismiss_popup;
static struct wl_surface *entered_surface;
static void make_popup(void);
static int configured;
static int buffer_width=400, geometry_x;
static void ping(void *p, struct xdg_wm_base *w, uint32_t serial)
{ (void)p; xdg_wm_base_pong(w, serial); }
static const struct xdg_wm_base_listener wm_listener = {.ping = ping};
static void pointer_enter(void *p, struct wl_pointer *w, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y)
{ (void)p; (void)w; (void)serial; (void)x; (void)y; entered_surface=s; }
static void pointer_leave(void *p, struct wl_pointer *w, uint32_t serial, struct wl_surface *s)
{ (void)p; (void)w; (void)serial; (void)s; }
static void pointer_motion(void *p, struct wl_pointer *w, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{ (void)p; (void)w; (void)t; (void)x; (void)y; }
static void collision_done(void *p, struct wl_callback *c, uint32_t serial)
{ (void)p; (void)serial; wl_callback_destroy(c); puts("collision roundtrip complete"); fflush(stdout); }
static const struct wl_callback_listener collision_listener = {.done=collision_done};
static void pointer_button(void *p, struct wl_pointer *w, uint32_t serial, uint32_t t, uint32_t button, uint32_t state)
{
 (void)p; (void)w; (void)serial; (void)t; (void)button; printf("button %u\n", state); fflush(stdout);
 if (state && getenv("WAYLUSE_TEST_POOL_COLLISION")) {
  wl_surface_damage(surface, WAYLAND_PRIVATE_FIRST + 6, 0, 1, 1);
  wl_surface_damage(surface, WAYLAND_PRIVATE_FIRST + 3, 0, 1, 1);
  wl_surface_damage(surface, WAYLAND_PRIVATE_FIRST + 5, 0, 1, 1);
  wl_surface_commit(surface);
  struct wl_callback *sync = wl_display_sync(test_display);
  wl_callback_add_listener(sync, &collision_listener, NULL);
  puts("pool collision sent"); fflush(stdout);
 }
 if (!state && popup_enabled && !popup) make_popup();
 else if (!state && dismiss_popup && popup && entered_surface == popup_surface) {
  xdg_popup_destroy(popup); xdg_surface_destroy(popup_xdg); wl_surface_destroy(popup_surface);
  popup=NULL; popup_surface=NULL; popup_enabled=0;
  puts("popup dismissed"); fflush(stdout);
 }
}
static void pointer_axis(void *p, struct wl_pointer *w, uint32_t t, uint32_t a, wl_fixed_t v)
{ (void)p; (void)w; (void)t; (void)a; (void)v; }
static const struct wl_pointer_listener pointer_listener = {.enter=pointer_enter,.leave=pointer_leave,.motion=pointer_motion,.button=pointer_button,.axis=pointer_axis};
static void capabilities(void *p, struct wl_seat *s, uint32_t cap)
{ (void)p; if ((cap & WL_SEAT_CAPABILITY_POINTER) && !pointer) { pointer=wl_seat_get_pointer(s); wl_pointer_add_listener(pointer,&pointer_listener,NULL); } }
static const struct wl_seat_listener seat_listener = {.capabilities=capabilities};
static void global(void *p, struct wl_registry *r, uint32_t id, const char *name, uint32_t version)
{
 (void)p; (void)version;
 if (!strcmp(name,"wl_compositor")) compositor=wl_registry_bind(r,id,&wl_compositor_interface,1);
 else if (!strcmp(name,"wl_shm")) shm=wl_registry_bind(r,id,&wl_shm_interface,1);
 else if (!strcmp(name,"wl_seat")) { seat=wl_registry_bind(r,id,&wl_seat_interface,1); wl_seat_add_listener(seat,&seat_listener,NULL); }
 else if (!strcmp(name,"xdg_wm_base")) { wm=wl_registry_bind(r,id,&xdg_wm_base_interface,1); xdg_wm_base_add_listener(wm,&wm_listener,NULL); }
}
static void global_remove(void *p, struct wl_registry *r, uint32_t id) { (void)p;(void)r;(void)id; }
static const struct wl_registry_listener registry_listener={global,global_remove};
static void configure(void *p, struct xdg_surface *x, uint32_t serial)
{ (void)p; xdg_surface_ack_configure(x,serial); if (!configured) { wl_surface_attach(surface,buffer,0,0); wl_surface_damage(surface,0,0,buffer_width,300); configured=1; } wl_surface_commit(surface); }
static const struct xdg_surface_listener surface_listener={.configure=configure};
static void popup_configure(void *p, struct xdg_popup *o, int32_t x, int32_t y, int32_t w, int32_t h)
{ (void)p; (void)o; printf("popup %d %d %d %d\n",x,y,w,h); fflush(stdout); }
static void popup_done(void *p, struct xdg_popup *o) { (void)p; (void)o; }
static const struct xdg_popup_listener popup_listener={.configure=popup_configure,.popup_done=popup_done};
static void popup_surface_configure(void *p, struct xdg_surface *x, uint32_t serial)
{
 (void)p; xdg_surface_ack_configure(x,serial);
 if (!popup_mapped) { wl_surface_attach(popup_surface,popup_buffer,0,0); wl_surface_damage(popup_surface,0,0,100,80); popup_mapped=1; }
 wl_surface_commit(popup_surface);
}
static const struct xdg_surface_listener popup_surface_listener={.configure=popup_surface_configure};
static void make_popup(void)
{
 int fd=memfd_create("test-popup",MFD_CLOEXEC); size_t size=100*80*4;
 if(fd<0 || ftruncate(fd,size)) abort();
 uint32_t *pixels=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
 if(pixels==MAP_FAILED) abort();
 for(int i=0;i<100*80;i++) pixels[i]=0xffeeeeee;
 struct wl_shm_pool *pool=wl_shm_create_pool(shm,fd,size);
 popup_buffer=wl_shm_pool_create_buffer(pool,0,100,80,100*4,WL_SHM_FORMAT_XRGB8888);
 wl_shm_pool_destroy(pool); close(fd);
 popup_surface=wl_compositor_create_surface(compositor);
 popup_xdg=xdg_wm_base_get_xdg_surface(wm,popup_surface);
 xdg_surface_add_listener(popup_xdg,&popup_surface_listener,NULL);
 struct xdg_positioner *pos=xdg_wm_base_create_positioner(wm);
 xdg_positioner_set_size(pos,100,80); xdg_positioner_set_anchor_rect(pos,40,40,1,1);
 xdg_positioner_set_anchor(pos,XDG_POSITIONER_ANCHOR_TOP_LEFT);
 xdg_positioner_set_gravity(pos,XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
 popup=xdg_surface_get_popup(popup_xdg,root_xdg,pos);
 xdg_popup_add_listener(popup,&popup_listener,NULL);
 xdg_positioner_destroy(pos);
 wl_surface_commit(popup_surface);
}
static void done(void *p, struct wl_callback *c, uint32_t serial) { (void)p;(void)serial; wl_callback_destroy(c); }
static const struct wl_callback_listener callback_listener={.done=done};
int main(int argc, char **argv)
{
 if (getenv("WAYLUSE_TEST_WIDE")) { buffer_width=8400; geometry_x=7800; }
 popup_enabled = argc > 2 && !strcmp(argv[2], "popup");
 dismiss_popup = argc > 3 && !strcmp(argv[3], "dismiss");
 struct wl_display *d=wl_display_connect(NULL); if (!d) return 1;
 test_display = d;
 struct wl_registry *r=wl_display_get_registry(d); wl_registry_add_listener(r,&registry_listener,NULL);
 for(int i=0;i<(argc > 1 ? 24 : 0);i++){struct wl_callback *c=wl_display_sync(d);wl_callback_add_listener(c,&callback_listener,NULL);}
 if (wl_display_roundtrip(d)<0 || wl_display_roundtrip(d)<0 || !compositor || !shm || !wm || !pointer) return 2;
 int fd=memfd_create("test-window",MFD_CLOEXEC); size_t size=(size_t)buffer_width*300*4;
 if(fd<0 || ftruncate(fd,size)) return 3;
 uint32_t *pixels=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
 if(pixels==MAP_FAILED) return 4;
 for(int i=0;i<buffer_width*300;i++) pixels[i]=0xff777777;
 struct wl_shm_pool *pool=wl_shm_create_pool(shm,fd,size);
 buffer=wl_shm_pool_create_buffer(pool,0,buffer_width,300,buffer_width*4,WL_SHM_FORMAT_XRGB8888);
 wl_shm_pool_destroy(pool); close(fd);
 surface=wl_compositor_create_surface(compositor);
 struct xdg_surface *xs=xdg_wm_base_get_xdg_surface(wm,surface); root_xdg=xs; xdg_surface_add_listener(xs,&surface_listener,NULL);
 struct xdg_toplevel *tl=xdg_surface_get_toplevel(xs); xdg_toplevel_set_title(tl,"wayluse test fixture"); xdg_toplevel_set_app_id(tl,"wayluse-test-fixture");
 if (geometry_x) xdg_surface_set_window_geometry(xs,geometry_x,0,400,300);
 wl_surface_commit(surface);
 while(wl_display_dispatch(d)>=0) {}
 return 5;
}
