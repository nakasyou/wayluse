#include "../dump.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void msg(struct dump_state *s, int dir, uint32_t id, uint16_t op,
                const void *body, size_t n)
{
 unsigned char b[256]={0}; uint32_t header=(uint32_t)(8+n)<<16 | op;
 assert(n+8<=sizeof(b) && !(n%4));
 memcpy(b,&id,4); memcpy(b+4,&header,4);
 if(n) memcpy(b+8,body,n);
 dump_feed(s,dir,b,n+8,NULL,0);
}
static void bind_interface(struct dump_state *s, uint32_t reg, uint32_t name,
                           const char *iface, uint32_t id)
{
 unsigned char b[128]={0}; uint32_t len=strlen(iface)+1, version=1;
 size_t pad=(len+3)&~3u;
 memcpy(b,&name,4); memcpy(b+4,&len,4); memcpy(b+8,iface,len);
 memcpy(b+8+pad,&version,4); memcpy(b+12+pad,&id,4);
 msg(s,DUMP_REQ,reg,0,b,16+pad);
}
int main(void)
{
 struct dump_state *s=dump_new(1,1); struct dump_globals g;
 uint32_t registry=2;
 msg(s,DUMP_REQ,1,1,&registry,4);
 unsigned char global[64]={0}; uint32_t name=11, len=17, version=1;
 memcpy(global,&name,4); memcpy(global+4,&len,4);
 memcpy(global+8,"wl_subcompositor",17); memcpy(global+28,&version,4);
 msg(s,DUMP_EV,registry,0,global,32);
 unsigned char shm_global[20]={0}; uint32_t shm_name=12, shm_len=7, shm_version=2;
 memcpy(shm_global,&shm_name,4); memcpy(shm_global+4,&shm_len,4);
 memcpy(shm_global+8,"wl_shm",7); memcpy(shm_global+16,&shm_version,4);
 msg(s,DUMP_EV,registry,0,shm_global,sizeof(shm_global));
 bind_interface(s,registry,1,"wl_compositor",3);
 bind_interface(s,registry,2,"wl_shm",4);
 assert(dump_globals_info(s,&g));
 assert(g.registry==2 && g.compositor==3 && g.shm==4 &&
        g.subcompositor_name==11 && g.subcompositor_version==1 &&
        g.shm_name==12 && g.shm_version==2);
 msg(s,DUMP_REQ,3,2,NULL,0); /* wl_compositor.release, version 7 */
 dump_globals_info(s,&g);
 if (g.compositor) fprintf(stderr,"released compositor remains available: %u\n",g.compositor);
 assert(!g.compositor);
 bind_interface(s,registry,1,"wl_compositor",3);
 msg(s,DUMP_REQ,4,1,NULL,0); /* wl_shm.release */
 assert(!dump_globals_info(s,&g) && !g.shm);
 bind_interface(s,registry,2,"wl_shm",5);
 assert(dump_globals_info(s,&g) && g.shm==5);
 msg(s,DUMP_EV,registry,1,&shm_name,4);
 dump_globals_info(s,&g);
 assert(!g.shm_name && !g.shm_version && g.shm==5);
 bind_interface(s,registry,3,"wl_fixes",6);
 msg(s,DUMP_REQ,6,1,&registry,4); /* wl_fixes.destroy_registry */
 dump_globals_info(s,&g);
 if (g.registry) fprintf(stderr,"destroyed registry remains available: %u\n",g.registry);
 assert(!g.registry);
 msg(s,DUMP_EV,registry,1,&name,4);
 assert(!dump_globals_info(s,&g) && !g.registry);
 dump_free(s);
 puts("live compositor, shm and subcompositor global discovery passed");
}
