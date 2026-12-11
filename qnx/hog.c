/* hog: competing load. c = spin; m = stream 32 MB through memcpy forever (evicts the decoder's caches) */
#include <stdlib.h>
#include <string.h>
int main(int argc,char**argv){ if(argc>1&&argv[1][0]=='m'){ size_t n=32u<<20; char*a=malloc(n),*b=malloc(n); memset(a,1,n); for(;;){memcpy(b,a,n); memcpy(a,b,n);} }
  volatile unsigned long x=0; for(;;) x++; }
