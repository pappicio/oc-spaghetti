#include "detect.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int L;
int det_load(const char*m,int l){(void)m;L=l?2:1;return 0;} void det_unload(void){L=0;} int det_loaded(void){return L;}
int det_score(const unsigned char*j,size_t n,const double q[8],DetResult*r){FILE*f=fopen(getenv("RISK"),"r");(void)j;(void)n;(void)q;memset(r,0,sizeof*r);if(!f||fscanf(f,"%lf",&r->score)!=1)return -2;fclose(f);r->tiles=1;return 0;}
