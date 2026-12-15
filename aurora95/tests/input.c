#include <assert.h>
#include <stdio.h>
#include "os.h"
static u8 inb(u16 p){(void)p;return 0;}
static void outb(u16 p,u8 v){(void)p;(void)v;}
#include "../src/input.c"
volatile u32 ticks;
int mx,my,buttons;
static int last,mods,wheel;
void trace(const char*s){(void)s;}
void input_key(int k,int m){last=k;mods=m;}
void input_mouse(int x,int y,int b,int w){mx=x;my=y;buttons=b;wheel=w;}
int main(void){
 keyboard(30);assert(last=='a'&&!mods);
 keyboard(42);keyboard(54);keyboard(170);keyboard(30);assert(last=='A'&&mods==SHIFT);
 keyboard(182);keyboard(29);keyboard(56);keyboard(224);keyboard(83);
 assert(last==K_DEL&&mods==(CTRL|ALT));keyboard(157);keyboard(184);
 keyboard(43);assert(last=='\\'&&!mods);
 keyboard(53);assert(last=='/');
 keyboard(88);assert(last==K_F12);
 packet_len=4;
 queue[0]=256+25;queue[1]=256+251;queue[2]=256+9;queue[3]=256+255;
 head=4;poll_input();assert(mx==-5&&my==-9&&buttons==1&&wheel==-1);
 puts("PS/2 keyboard translation, dual modifiers, pointer signs and wheel packets passed");
}
