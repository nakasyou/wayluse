#include "../wayland_bootstrap.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

_Static_assert(WAYLAND_PRIVATE_COUNT == PROXY_ID_LIMIT,
               "private IDs must cover all overlay slots");

int main(void)
{
 struct wayland_bootstrap b={0}; unsigned char buf[1000]; uint32_t expected=2;
 for (;;) {
  size_t n=wayland_bootstrap_requests(&b,buf,sizeof(buf));
  if (!n) break;
  assert(n%12==0);
  for (size_t i=0;i<n;i+=12) {
   uint32_t req[3]; memcpy(req,buf+i,12);
   assert(req[0]==1 && req[1]==12u<<16 && req[2]==expected++);
  }
 }
 assert(expected==WAYLAND_PRIVATE_LAST+1 && !wayland_bootstrap_complete(&b));
 for (uint32_t id=2; id<=WAYLAND_PRIVATE_LAST; id++) {
  uint32_t done[]={id,12u<<16,100};
  uint32_t del[]={1,(12u<<16)|1,id};
  assert(wayland_bootstrap_event(&b,done,sizeof(done))==1);
  assert(wayland_bootstrap_event(&b,del,sizeof(del))==1);
 }
 assert(wayland_bootstrap_complete(&b));
 uint32_t duplicate[]={1,(12u<<16)|1,2};
 assert(wayland_bootstrap_event(&b,duplicate,sizeof(duplicate))==-1);
 struct wayland_bootstrap fragmented={0};
 assert(wayland_bootstrap_requests(&fragmented,buf,12)==12);
 uint32_t done[]={2,12u<<16,17}, del[]={1,(12u<<16)|1,2};
 assert(wayland_bootstrap_feed(&fragmented,done,5)==0);
 assert(fragmented.partial_len==5 && fragmented.outstanding==1);
 assert(wayland_bootstrap_feed(&fragmented,(char *)done+5,7)==0);
 assert(wayland_bootstrap_feed(&fragmented,del,11)==0);
 assert(fragmented.outstanding==1);
 assert(wayland_bootstrap_feed(&fragmented,(char *)del+11,1)==0);
 assert(fragmented.outstanding==0);
 assert(wayland_bootstrap_feed(&fragmented,del,sizeof(del))==-1);
 struct wayland_bootstrap bad={0};
 assert(wayland_bootstrap_requests(&bad,buf,12)==12);
 assert(wayland_bootstrap_feed(&bad,del,sizeof(del))==-1);
 puts("dense bootstrap allocation and delete tracking passed");
}
