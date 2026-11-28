#include "../dump.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void request(struct dump_state *s, uint32_t id, uint16_t op,
                    const uint32_t *args, size_t n)
{
 uint32_t m[16] = {id, (uint32_t)((8 + n * 4) << 16) | op};
 assert(n <= 14);
 if (n) memcpy(m + 2, args, n * 4);
 dump_feed(s, DUMP_REQ, (const uint8_t *)m, 8 + n * 4, NULL, 0);
}
int main(void)
{
 struct dump_state *s = dump_new(1,1);
 assert(!dump_request_fd_order_uncertain(s));
 uint32_t id = 2;
 request(s,1,1,&id,1);
 uint32_t bind[8] = {1,14};
 memcpy(bind + 2,"wl_compositor",14);
 bind[6]=1; bind[7]=3;
 request(s,2,0,bind,8);
 id=4; request(s,3,0,&id,1);
 id=5; request(s,3,0,&id,1);
 request(s,4,6,NULL,0);
 request(s,5,6,NULL,0);
 assert(dump_surface_commit_is_safe(s,4));
 assert(dump_surface_commit_is_safe(s,5));
 uint32_t damage[] = {0,0,10,10};
 request(s,5,2,damage,4);
 assert(dump_surface_commit_is_safe(s,4));
 assert(!dump_surface_commit_is_safe(s,5));
 request(s,5,6,NULL,0);
 uint32_t partial[] = {4,(8u << 16) | 6};
 dump_feed(s,DUMP_REQ,(uint8_t *)partial,4,NULL,0);
 assert(!dump_surface_commit_is_safe(s,4));
 assert(dump_request_fd_order_uncertain(s));
 dump_feed(s,DUMP_REQ,(uint8_t *)partial+4,4,NULL,0);
 assert(dump_surface_commit_is_safe(s,4));
 assert(!dump_request_fd_order_uncertain(s));
 uint32_t bind_sub[9] = {2,17};
 memcpy(bind_sub + 2,"wl_subcompositor",17);
 bind_sub[7]=1; bind_sub[8]=6;
 request(s,2,0,bind_sub,9);
 uint32_t child[] = {7,5,4};
 request(s,6,1,child,3);
 assert(!dump_surface_commit_is_safe(s,4));
 request(s,4,6,NULL,0);
 assert(dump_surface_commit_is_safe(s,4));
 request(s,5,2,damage,4);
 assert(!dump_surface_commit_is_safe(s,4));
 request(s,4,6,NULL,0);
 assert(dump_surface_commit_is_safe(s,4));
 request(s,999,0,NULL,0);
 assert(dump_request_fd_order_uncertain(s));
 assert(!dump_surface_commit_is_safe(s,4));
 assert(!dump_surface_commit_is_safe(s,5));
 dump_free(s);
 /* A known request whose FD has not arrived can still leave the
  * compositor waiting for that FD after the request bytes are sent. */
 s = dump_new(2,1);
 id=2; request(s,1,1,&id,1);
 uint32_t shm_bind[] = {1,7,0x735f6c77,0x00006d68,1,3};
 request(s,2,0,shm_bind,6);
 uint32_t pool[] = {4,4096};
 request(s,3,0,pool,2);
 assert(dump_request_fd_order_uncertain(s));
 dump_free(s);
 /* An incomplete known argument must also be treated as ambiguous. */
 s = dump_new(3,1);
 id=2; request(s,1,1,&id,1);
 request(s,2,0,NULL,0);
 assert(dump_request_fd_order_uncertain(s));
 dump_free(s);
 puts("independent surface commits and partial requests passed");
}
