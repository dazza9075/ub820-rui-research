/* ld-2.20 on the UB820 segfaults applying R_ARM_GLOB_DAT for a libc function stored as a pointer
 * (zig/lld output). libsmb2 stores `free` as a callback; build it with -Dfree=smbfs_free instead. */
#include <stdlib.h>
void smbfs_free(void *p){ free(p); }
