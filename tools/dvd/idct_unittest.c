#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recon.h"
extern void rc_idct_ref(rc_s16*); extern void rc_mismatch_ref(rc_s16*);
int main(void){ int t,i; unsigned long bad=0,dcs=0; srand(11); Recon rc; memset(&rc,0,sizeof rc);
 for(t=0;t<3000000;t++){ unsigned char co[40*4]; int cnt=(t%7==0)?1:(t%5==0)?rand()%40:rand()%8, pos=-1; rc_s16 ref[64],got[64]; int type=rand()&1?0:1, nonintra=type;
  memset(ref,0,sizeof ref); rc.alt_scan=rand()&1;
  const rc_u8 *scan=rc.alt_scan?rc_altscan:rc_zigzag;
  for(i=0;i<cnt;i++){ int run=(i==0&&(t%3==0))?0:rand()%12; int val=(rand()%4096)-2048; co[4*i]=run; co[4*i+1]=0; co[4*i+2]=(unsigned char)(val>>8); co[4*i+3]=(unsigned char)val; pos+=run+1; if(pos<=63) ref[scan[pos]]=(rc_s16)val; }
  if(cnt==1&&pos==0) dcs++;
  if(type==0) ref[0]=(rc_s16)(ref[0]+1024);
  { int sum=0; for(i=0;i<64;i++) sum+=ref[i]; if(!(sum&1)) ref[63]^=1; }
  rc_idct_ref(ref);
  rc_decode_block(&rc,co,cnt,type,got);
  if(memcmp(ref,got,sizeof ref)) bad++; }
 printf("mismatches %lu (dc-only cases %lu)\n",bad,dcs); return 0; }
