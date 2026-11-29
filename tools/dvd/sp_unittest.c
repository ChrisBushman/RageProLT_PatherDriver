/* Host unit test of dvdbundle/sp.c: gcc -I dvdbundle -o sptest tools/dvd/sp_unittest.c dvdbundle/sp.c && ./sptest  (CHG_COLCON multi-group + button override; no disc in hand has them) */
#include <stdio.h>
#include <string.h>
#include "sp.h"
int main(void){
  Sp *s=sp_new(); int i; unsigned char *d=s->D[0], *A=s->A[0];
  for(i=0;i<16;i++) s->pal[i]=(unsigned)((16+i*10)<<16);   /* Y = 16+10*i */
  s->enabled=1; s->display=1; s->cur=0; s->top=10; s->bottom=14; s->left=0; s->right=704;
  s->colors=0x3210u<<16; s->contr=0xffffu;              /* pixel code p -> palette p, opaque */
  /* bitmap: every pixel code 1 in rows 0..3 (word LSB-first: byte3 low bits = pixel 0..3) */
  for(i=0;i<4*192;i++) A[i]=0x55;
  /* plain */
  sp_build(s,64,32,64,32);
  printf("plain: spans %d first alpha %d val %d\n", s->lst[0].n, s->lst[0].v[0].alpha, s->lst[0].v[0].val);
  /* CHG_COLCON at off 0: opcode 7, size 2 bytes, then group: lines 0..1, 1 entry at pixel 8: colours 0x3333, contrast 0x00ff?  second group lines 2..3 pixel 4 colours 0x2222 contrast 0xffff */
  { unsigned char c[]={7,0,0x20, 0,0,0x10,1, 0,8, 0x33,0x33,0x00,0x00, 0,0,0x10,3, 0,4, 0x22,0x22,0xff,0xff, 0x0f,0x0f,0x0f,0x0f}; memcpy(d,c,sizeof c); sp_dcsq(s,0,0,sizeof c); }
  sp_build(s,64,32,64,32);
  { int n=s->lst[0].n,k; printf("colcon: spans %d\n",n); for(k=0;k<n;k++) printf("  off %u len %u a %u v %u\n",s->lst[0].v[k].off,s->lst[0].v[k].len,s->lst[0].v[k].alpha,s->lst[0].v[k].val); }
  memset(s->B[0],0xff,SP_B_BYTES); s->btn_on=1; s->btn_rect[0]=10;s->btn_rect[1]=360;s->btn_rect[2]=12;s->btn_rect[3]=540; s->btn_param=0x7777u<<16|0xffffu; s->dirty=1;
  sp_build(s,704,576,704,352);
  { int n=s->lst[0].n,k; printf("button: spans %d\n",n); for(k=0;k<n&&k<6;k++) printf("  off %u len %u a %u v %u\n",s->lst[0].v[k].off,s->lst[0].v[k].len,s->lst[0].v[k].alpha,s->lst[0].v[k].val); }
  s->btn_on=0; s->dirty=1; sp_build(s,704,576,704,352); printf("button off: spans %d first val %d\n", s->lst[0].n, s->lst[0].v[0].val);
  return 0; }
