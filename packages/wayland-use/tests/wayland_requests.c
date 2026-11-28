#include "../wayland_requests.h"
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
 struct wayland_requests s={0}; unsigned char *out; size_t n;
 uint32_t ids[]={6011,6012};
 uint32_t good[]={2,(12u<<16)|1,5};
 uint32_t bad[]={3,(12u<<16)|2,6012};
 uint32_t tail[]={4,(8u<<16)|1};
 unsigned char stream[sizeof(good)+sizeof(bad)+sizeof(tail)];
 memcpy(stream,good,sizeof(good));
 memcpy(stream+sizeof(good),bad,sizeof(bad));
 memcpy(stream+sizeof(good)+sizeof(bad),tail,sizeof(tail));
 assert(!wayland_requests_feed(&s,stream,5,ids,2,&out,&n) && n==0 && !s.collision); free(out);
 assert(!wayland_requests_feed(&s,stream+5,sizeof(stream)-5,ids,2,&out,&n));
 assert(n==sizeof(good) && !memcmp(out,good,n) && s.collision); free(out);
 assert(!wayland_requests_feed(&s,NULL,0,ids,2,&out,&n) && n==0 && s.collision); free(out);
 assert(!wayland_requests_feed(&s,NULL,0,NULL,0,&out,&n));
 assert(n==sizeof(bad)+sizeof(tail) && !memcmp(out,bad,sizeof(bad)) &&
        !memcmp(out+sizeof(bad),tail,sizeof(tail)) && !s.collision); free(out);
 uint32_t sparse_ids[]={6012,0};
 uint32_t zero_arg[]={3,(12u<<16)|2,0};
 assert(!wayland_requests_feed(&s,zero_arg,sizeof(zero_arg),sparse_ids,2,&out,&n));
 assert(n==sizeof(zero_arg) && !s.collision); free(out);
 uint32_t invalid[]={1,7u<<16};
 assert(wayland_requests_feed(&s,invalid,sizeof(invalid),ids,2,&out,&n)==-1 && errno==EPROTO);
 wayland_requests_free(&s);
 puts("partial requests, guarded ID collision and ordered resume passed");
}
