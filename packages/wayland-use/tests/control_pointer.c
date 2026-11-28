#define main wayluse_main
#include "../wayluse.c"
#undef main
#include <assert.h>

static void check(char *line, const char *expected)
{
 char out[1024];
 ctl_process(NULL, line, out, sizeof(out));
 assert(!strcmp(out, expected));
}
static void req(struct dump_state *s, uint32_t id, uint32_t op, const void *body, size_t n)
{
 unsigned char b[128]={0}; uint32_t h=(uint32_t)(8+n)<<16|op;
 assert(n+8<=sizeof(b)); memcpy(b,&id,4); memcpy(b+4,&h,4);
 if(n) memcpy(b+8,body,n);
 dump_feed(s,DUMP_REQ,b,n+8,NULL,0);
}
static void bind_iface(struct dump_state *s, uint32_t name, const char *iface, uint32_t id)
{
 unsigned char b[96]={0}; uint32_t len=(uint32_t)strlen(iface)+1, ver=1;
 size_t pad=(len+3)&~3u;
 memcpy(b,&name,4); memcpy(b+4,&len,4); memcpy(b+8,iface,len);
 memcpy(b+8+pad,&ver,4); memcpy(b+12+pad,&id,4);
 req(s,2,0,b,16+pad);
}
static void announce(struct dump_state *s, uint32_t name, const char *iface, uint32_t version)
{
 unsigned char b[80]={0}; uint32_t id=2, len=(uint32_t)strlen(iface)+1;
 size_t pad=(len+3)&~3u; uint32_t header=(uint32_t)(20+pad)<<16;
 memcpy(b,&id,4); memcpy(b+4,&header,4); memcpy(b+8,&name,4);
 memcpy(b+12,&len,4); memcpy(b+16,iface,len); memcpy(b+16+pad,&version,4);
 dump_feed(s,DUMP_EV,b,20+pad,NULL,0);
}
int main(void)
{
 char a[]="pointer create --label Agent One";
 char b[]="pointer create --id 3";
 char c[]="pointer create --id Agent";
 char d[]="pointer list";
 char e[]="pointer hide Agent One";
 char f[]="pointer hide 3";
 char g[]="pointer delete 0";
 char h[]="pointer list";
 check(a,"id 0\n");
 check(b,"id 3\n");
 check(c,"err invalid ID\n");
 check(d,"id=0 label=Agent One\nid=3 label=\nend\n");
 check(e,"err unknown pointer ID\n");
 check(f,"ok\n");
 check(g,"ok\n");
 check(h,"id=3 label=\nend\n");
 struct conn conn={.id=42,.ds=dump_new(42,1)};
 uint32_t id=2; req(conn.ds,1,1,&id,4);
 bind_iface(conn.ds,1,"wl_compositor",3); bind_iface(conn.ds,2,"wl_seat",4);
 bind_iface(conn.ds,3,"xdg_wm_base",5);
 id=6; req(conn.ds,3,0,&id,4);
 id=7; req(conn.ds,4,0,&id,4);
 uint32_t xdg[]={8,6}; req(conn.ds,5,2,xdg,sizeof(xdg));
 id=9; req(conn.ds,8,1,&id,4);
 id=10; req(conn.ds,4,1,&id,4);
 struct dump_target target;
 dump_target_info(conn.ds,&target);
 assert(target.pointer==7 && target.keyboard==10);
 req(conn.ds,7,1,NULL,0); req(conn.ds,10,0,NULL,0);
 dump_target_info(conn.ds,&target);
 if (target.pointer || target.keyboard)
  fprintf(stderr,"released devices still selected: pointer=%u keyboard=%u\n",target.pointer,target.keyboard);
 assert(!target.pointer && !target.keyboard);
 char stale_click[]="click 42 12 34 --pointer 3", reply[1024];
 ctl_process(&conn,stale_click,reply,sizeof(reply));
 assert(strstr(reply,"needs x y and a wl_pointer"));
 id=11; req(conn.ds,4,0,&id,4);
 dump_target_info(conn.ds,&target); assert(target.pointer==11);
 conn.events.guarded_mode=1; conn.events.nids=PROXY_ID_LIMIT;
 char click[]="click 42 12 34 --pointer 3";
 ctl_process(&conn,click,reply,sizeof(reply));
 if (strcmp(reply,"ok pointer-pending: waiting for Wayland globals\n"))
  fprintf(stderr,"unexpected click reply: %s",reply);
 assert(!strcmp(reply,"ok pointer-pending: waiting for Wayland globals\n"));
 announce(conn.ds,4,"wl_subcompositor",1);
 announce(conn.ds,5,"wl_shm",1);
 char no_id[]="click 42 12 34 --pointer 3";
 ctl_process(&conn,no_id,reply,sizeof(reply));
 if (strcmp(reply,"ok pointer-pending: waiting for a reusable Wayland ID\n"))
  fprintf(stderr,"unexpected v1 reply: %s",reply);
 assert(!strcmp(reply,"ok pointer-pending: waiting for a reusable Wayland ID\n"));
 conn.events.guarded_mode=0; conn.events.nids=10;
 char click_again[]="click 42 12 34 --pointer 3";
 ctl_process(&conn,click_again,reply,sizeof(reply));
 if (strcmp(reply,"ok pointer-pending: waiting for Wayland globals\n"))
  fprintf(stderr,"unexpected fallback reply: %s",reply);
 assert(!strcmp(reply,"ok pointer-pending: waiting for Wayland globals\n"));
 conn.events.guarded_mode=0; conn.events.nids=10;
 for (int i=0;i<10;i++) conn.events.ids[i]=100+i;
 conn.events.registry=100; conn.events.compositor_name=1;
 conn.events.shm_name=2; conn.events.subcompositor_name=3;
 struct pointer_overlay overshoot={0};
 assert(pointer_overlay_init(&overshoot,&conn.events,6,overlay_enqueue,&conn)==1);
 overshoot.target_set=1; overshoot.target_parent=overshoot.root_parent=6;
 overshoot.x=-400; overshoot.y=12; overshoot.tx=100; overshoot.ty=12;
 overshoot.angle=-2.236; overshoot.target_angle=0;
 overshoot.moving=overshoot.dirty=1;
 req(conn.ds,6,6,NULL,0); /* parent has no staged application state */
 clock_gettime(CLOCK_MONOTONIC,&overshoot.last_tick);
 overlay_update(&conn,&overshoot);
 assert(overshoot.x<0 && overshoot.moving && !overshoot.dirty);
 int rotated=0;
 for (int i=0; i<300 && overshoot.moving; i++) {
  conn.events.buffer_released[0]=conn.events.buffer_released[1]=1;
  clock_gettime(CLOCK_MONOTONIC,&overshoot.last_tick);
  if (overshoot.last_tick.tv_nsec<16000000) {
   overshoot.last_tick.tv_sec--; overshoot.last_tick.tv_nsec+=1000000000;
  }
  overshoot.last_tick.tv_nsec-=16000000;
  overlay_update(&conn,&overshoot);
  if (fabs(overshoot.angle+2.236)>0.01) rotated=1;
  queue_free(&conn.to_up);
 }
 assert(rotated && !overshoot.moving);
 assert(overshoot.x==overshoot.tx && overshoot.angle==overshoot.target_angle);
 double settled_angle=overshoot.angle;
 overlay_update(&conn,&overshoot);
 assert(overshoot.angle==settled_angle);
 pointer_overlay_free(&overshoot);
 queue_free(&conn.to_cl); queue_free(&conn.to_up); dump_free(conn.ds);
 puts("control socket pointer IDs and labels passed");
}
