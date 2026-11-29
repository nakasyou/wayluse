#include "../pointer_overlay.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct sent { unsigned char data[128]; size_t len; int had_fd; };
struct sink { struct sent messages[128]; int count; };
static int record(void *ctx, const void *data, size_t len, int fd)
{
 struct sink *s = ctx;
 assert(s->count < 128 && len <= sizeof(s->messages[0].data));
 struct sent *m = &s->messages[s->count++];
 memcpy(m->data, data, len); m->len = len; m->had_fd = fd >= 0;
 return 0;
}
static int reject(void *ctx, const void *data, size_t len, int fd)
{
 (void)ctx; (void)data; (void)len; (void)fd;
 return -1;
}
static uint32_t word(struct sent *m, int i)
{
 uint32_t n; memcpy(&n, m->data + 4 * i, 4); return n;
}
int main(void)
{
 struct pointer_overlay o = {0}; struct wayland_events e = {0}; struct sink s = {0};
 for (int i = 0; i < 10; i++) e.ids[i] = i + 10;
 e.nids=10; e.registry=e.ids[0]; e.compositor_name=2; e.shm_name=3; e.subcompositor_name=4;
 assert(pointer_overlay_init(&o,&e,55,0,record,&s)==1);
 assert(o.ready && o.parent==55 && o.needs_parent_commit);
 int has_pool_fd=0;
 for (int i=0;i<s.count;i++) if (s.messages[i].had_fd) has_pool_fd++;
 assert(has_pool_fd==1);
 assert(pointer_overlay_draw(&o,&e,0,0,-2.236,0,record,&s)==1);
 assert(o.had_last && o.last_x>0 && o.last_y>0);
 assert(pointer_overlay_draw(&o,&e,100,100,0,0,record,&s)==1);
 assert(pointer_overlay_draw(&o,&e,200,200,0,0,record,&s)==0);
 e.buffer_released[0]=1;
 assert(pointer_overlay_draw(&o,&e,200,200,0,0,record,&s)==1);
 int n=s.count;
 assert(pointer_overlay_reparent(&o,&e,56,0,record,&s)==0 && s.count==n);
 e.id_released[7]=1;
 assert(pointer_overlay_reparent(&o,&e,56,0,record,&s)==0);
 assert(s.count==n+2 && word(&s.messages[n],0)==e.ids[5] && (word(&s.messages[n],1)&65535)==0);
 assert(pointer_overlay_reparent(&o,&e,56,0,record,&s)==0);
 e.id_released[5]=1;
 assert(pointer_overlay_reparent(&o,&e,56,0,record,&s)==1);
 assert(o.parent==56 && !o.reparenting && o.needs_parent_commit);
 int previous_x=o.last_x, previous_y=o.last_y;
 e.buffer_released[1]=1;
 int redraw=s.count;
 assert(pointer_overlay_draw(&o,&e,10,10,-2.236,0,record,&s)==1);
 struct sent *damage=&s.messages[redraw+1];
 int32_t dx=(int32_t)word(damage,2), dy=(int32_t)word(damage,3);
 assert(dx <= previous_x && dy <= previous_y);
 assert((int64_t)dx + word(damage,4) > previous_x);
 assert((int64_t)dy + word(damage,5) > previous_y);
 assert(pointer_overlay_hide(&o,0,record,&s)==0 && o.had_last);
 struct pointer_overlay second = {.slot=1};
 assert(pointer_overlay_init(&second,&e,55,0,record,&s)==0);
 for (int i=10;i<16;i++) e.ids[i]=i+10;
 e.nids=16;
 int prior=s.count;
 assert(pointer_overlay_init(&second,&e,55,0,record,&s)==1);
 assert(word(&s.messages[prior],0)==e.ids[1]); /* globals already bound */
 assert(second.surface==e.ids[10] && e.buffer_ids[2]==e.ids[14]);
 assert(pointer_overlay_draw(&second,&e,20,20,0,0,record,&s)==1);
 assert(e.buffer_released[0]==0 && e.buffer_released[2]==0);
 pointer_overlay_free(&second);
	/* Rebase the subsurface for coordinates beyond the backing buffer. */
	e.buffer_released[0]=1;
	int rebase=s.count;
	assert(pointer_overlay_needs_rebase(&o,8000,9000));
	assert(pointer_overlay_draw(&o,&e,8000,9000,0,0,record,&s)==1);
	assert(s.count==rebase+4 && word(&s.messages[rebase],0)==e.ids[5]);
	assert((word(&s.messages[rebase],1)&65535)==1);
	assert(o.origin_x==5952 && o.origin_y==6952 && o.needs_parent_commit);
	assert(!pointer_overlay_needs_rebase(&o,8000,9000));
	e.buffer_released[1]=1;
	assert(pointer_overlay_draw(&o,&e,100,100,0,0,record,&s)==1);
	assert(o.origin_x==0 && o.origin_y==0);
 pointer_overlay_free(&o);
 struct pointer_overlay borrowed = {0};
 struct wayland_events b = {.nids=10,.registry=100,.borrowed_compositor=101,
                            .borrowed_shm=102,.subcompositor_name=9,.guarded_mode=1};
 struct sink t = {0};
 for (int i=0;i<10;i++) b.ids[i]=200+i;
 assert(pointer_overlay_init(&borrowed,&b,55,record,&t)==0);
 assert(pointer_overlay_prepare(&borrowed,&b,record,&t)==1);
 assert(pointer_overlay_init(&borrowed,&b,55,record,&t)==1);
 assert(t.count > 3 && word(&t.messages[1],0)==100);
 assert(strstr((const char *)t.messages[1].data+16,"wl_subcompositor"));
 assert(word(&t.messages[2],0)==101); /* no private compositor or shm bind */
 int found_shm=0;
 for (int i=0;i<t.count;i++) if (t.messages[i].had_fd) {
  assert(word(&t.messages[i],0)==102); found_shm++;
 }
 assert(found_shm==1 && b.guarded_live[3]);
 for (int i=4;i<10;i++) assert(b.guarded_live[i] && !b.id_released[i]);
 borrowed.target_set=1;
 int release_start=t.count;
 assert(pointer_overlay_release(&borrowed,&b,reject,NULL)==-1);
 assert(borrowed.ready && borrowed.target_set && borrowed.pixels[0]);
 assert(t.count==release_start);
 assert(pointer_overlay_release(&borrowed,&b,record,&t)==0);
 assert(!borrowed.ready && borrowed.target_set && !borrowed.pixels[0]);
 assert(t.count==release_start+1);
 assert(word(&t.messages[release_start],0)==b.ids[5]);
 assert((word(&t.messages[release_start],1)&65535)==0);
 assert(t.messages[release_start].len==32); /* pool was destroyed at setup */
 pointer_overlay_free(&borrowed);
 struct pointer_overlay early = {.slot=1};
 struct wayland_events g = {.nids=16,.registry=100,.borrowed_compositor=101,
                           .borrowed_shm=102,.subcompositor_name=9,.guarded_mode=1};
 struct sink u = {0};
 for (int i=0;i<16;i++) g.ids[i]=300+i;
 assert(pointer_overlay_prepare(&early,&g,record,&u)==1);
 assert(u.count==1 && u.messages[0].had_fd && u.messages[0].len==88);
 assert(word(&u.messages[0],0)==102 && word(&u.messages[0],2)==g.ids[12]);
 assert(word(&u.messages[0],20)==g.ids[12] && word(&u.messages[0],21)==((8u<<16)|1));
 assert(g.guarded_live[12] && g.guarded_live[14] && g.guarded_live[15]);
 g.borrowed_shm=0; /* private wl_shm can be released after pool setup */
 assert(pointer_overlay_init(&early,&g,55,record,&u)==1);
 for (int i=1;i<u.count;i++) assert(!u.messages[i].had_fd);
 assert(pointer_overlay_release(&early,&g,record,&u)==0);
 g.borrowed_shm=102;
 assert(pointer_overlay_prepare(&early,&g,record,&u)==1);
 int prepared_release=u.count;
 assert(pointer_overlay_release(&early,&g,record,&u)==0);
 assert(u.count==prepared_release+1 && u.messages[prepared_release].len==16);
 pointer_overlay_free(&early);
 puts("overlay setup, double buffering, bounds and reparenting passed");
}
