#include "schedule.h"
#include <assert.h>
#include <stdio.h>
volatile u32 ticks,switches;
volatile int user_state;
static Frame frames[4];
static int step(void){
 int old=current;
 Frame*f=schedule(frames+current);
 assert(saved[old]==frames+old);
 assert(f==frames+current);
 return current;
}
int main(void){
 for(int i=0;i<4;i++)saved[i]=frames+i;
 gui_at=work_at=11;
 for(int j=0;j<11;j++){ticks=j;assert(step()==2);}
 ticks=11;assert(step()==0);assert(step()==1);
 user_state=1;assert(step()==3);assert(step()==0);
 gui_at=work_at=12;assert(step()==3);user_state=3;assert(step()==2);
 ticks=~0u-2;gui_at=1;work_at=2;
 for(int j=0;j<4;j++){assert(step()==2);ticks++;}
 assert(step()==0);ticks++;assert(step()==1);
 user_state=1;
 for(int j=0;j<1000000;j++){
  ticks++;
  assert(step()==3);assert(step()==0);assert(step()==1);
 }
 user_state=-1;
 assert(step()==0);
 puts("Scheduler passed idle fallback, wakeup, rollover and 3 million contended decisions");
}
