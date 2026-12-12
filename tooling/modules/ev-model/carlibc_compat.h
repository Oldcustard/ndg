/* Build aid for CAR_LIBS=<dir> (link against the head unit's own glibc 2.25 instead of docker jessie):
 * newer host headers call stat()/fstat() directly (exported only since glibc 2.33); 2.25 exports __xstat. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <sys/stat.h>
extern int __xstat(int, const char *, struct stat *);
extern int __fxstat(int, int, struct stat *);
#define stat(p, b)  __xstat(1, (p), (b))
#define fstat(f, b) __fxstat(1, (f), (b))
