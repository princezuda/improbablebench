#pragma once
#include "kernel.h"
static int current;
static u32 work_at,gui_at;
static Frame *saved[4];
static Frame*schedule(Frame*f){
 saved[current]=f;
 // Slot two is the idle task. Other tasks rotate on each PIT tick or yield.
 int next=2;
 for(int i=1;i<=4;i++){
  int n=(current+i)%4;
  if((n==0&&(i32)(ticks-gui_at)>=0)||(n==1&&(i32)(ticks-work_at)>=0)||(n==3&&user_state==1)){next=n;break;}
 }
 switches+=(next!=current);current=next;
 return saved[next];
}
