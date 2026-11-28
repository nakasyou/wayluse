#include "../pointer_registry.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
int main(void)
{
 struct pointer_registry r = {0};
 assert(pointer_registry_create(&r, -1, NULL) == -1 && errno == EINVAL);
 assert(pointer_registry_create(&r, -1, "one") == 0);
 assert(!strcmp(pointer_registry_get(&r, 0)->label, "one"));
 assert(pointer_registry_create(&r, 3, NULL) == 3);
 assert(pointer_registry_create(&r, 3, "duplicate") == -1 && errno == EEXIST);
 assert(pointer_registry_create(&r, -1, "one") == 1);
 assert(pointer_registry_remove(&r, 0) == 0);
 assert(!pointer_registry_get(&r, 0));
 assert(pointer_registry_create(&r, -1, "new") == 0);
 assert(pointer_registry_get(&r, -1) == NULL);
 assert(pointer_registry_get(&r, POINTER_LIMIT) == NULL);
 for (int i=0; i<POINTER_LIMIT; i++)
  if (!pointer_registry_get(&r,i)) assert(pointer_registry_create(&r,i,NULL)==i);
 assert(pointer_registry_create(&r, -1, "full") == -1 && errno == ENOSPC);
 puts("pointer IDs, labels, duplicate IDs and capacity passed");
}
