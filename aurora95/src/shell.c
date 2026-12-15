#include "kernel.h"

typedef struct {int x,y,w,h,open,mini,max,oldx,oldy,oldw,oldh;} Window;
static Window win[APP_COUNT];
static int order[APP_COUNT],count,menu,selection,drag=-1,capture=-1,dx,dy,theme,tasksel,logtype,scroll;
static char query[64],command[128],notice[90],runmsg[64];
static u32 expiry,clockat;
static int seconds;
static const char*names[]={"Files","Bin","Notes","Paint","Pulse","Relay","Aurora","Basic","DOS","Devices","Web","Tasks","Themes","Run","Logs","Power","About","Native"};
static const char*titles[]={"File Explorer","Recycling Bin","Notes","Paint","Pulse Studio","Relay","Aurora","BASIC Studio","DOS Prompt","Device Manager","Lagoon Web","Task Manager","Themes","Run","Trace Viewer","Shut Down","Welcome to Infinity 95","Program Output"};
static const int apps[]={FILES,BIN,NOTES,PAINT,BASIC,DOS,WEB,PULSE,RELAY,AURORA,DEVICES,TASKS,LOGS,THEMES,ABOUT,RUN,POWER};
static const int desktop[]={FILES,BIN,DOS,BASIC,PAINT,WEB,NOTES,PULSE,RELAY,AURORA};
static const u32 wall[]={0x008080,0x243251,0x684165,0x354330,0x234357,0x303030};
static const u32 inks[]={NAVY,0x184a88,0x602066,0x34502d,0x004960,0x101010};
static const char*skins[]={"Classic","Midnight","Plum","Forest","Ocean","Graphite"};
#define LEN(x) ((int)(sizeof(x)/sizeof((x)[0])))
static int clamp(int x,int low,int hi){return x<low?low:x>hi?hi:x;}
const char*app_name(int i){return i>=0&&i<APP_COUNT?names[i]:"";}
int app_open(int i){return i>=0&&i<APP_COUNT&&win[i].open;}
static void system_event(EVENT_ARGS);
static void event(int i,int ev,int a,int b,int c){
 Window*v=&win[i];
 void(*call)(EVENT_ARGS)=system_event;
 if(i==FILES||i==BIN)call=files_event;
 if(i>=NOTES&&i<=AURORA)call=apps_event;
 if(i==DOS)call=dos_event;
 if(i==BASIC)call=basic_event;
 if(i==DEVICES)call=devices_event;
 if(i==WEB)call=web_event;
 if(i==NATIVE)call=native_event;
 call(i,ev,a,b,c,v->w,v->h);
}
void status(const char*s){copy(notice,s,sizeof notice);expiry=ticks+300;dirty();}
static int top(void){
 for(int i=count-1;i>=0;i--)if(!win[order[i]].mini)return order[i];
 return -1;
}
static void raise_window(int id){
 for(int i=0;i<count;i++)if(order[i]==id){
  for(;i<count-1;i++)order[i]=order[i+1];
  order[count-1]=id;break;
 }
 win[id].mini=0;menu=0;dirty();
}
void close_app(int id){
 if(!app_open(id))return;
 event(id,EV_CLOSE,0,0,0);win[id].open=0;
 if(drag==id)drag=-1;
 if(capture==id)capture=-1;
 for(int i=0;i<count;i++)if(order[i]==id){
  count--;for(;i<count;i++)order[i]=order[i+1];break;
 }
 trace(titles[id]);dirty();
}
void launch(int id,int file){
 if(id<0||id>=APP_COUNT)return;
 Window*v=&win[id];int fresh=!v->open;
 if(fresh){
  int w=512,h=336;
  if(id==ABOUT){w=438;h=254;}
  if(id==RUN||id==POWER){w=404;h=148;}
  if(id==THEMES){w=408;h=204;}
  if(id==NATIVE){w=496;h=290;}
  int d=((count%5)-1)*14;
  *v=(Window){.open=1,.x=clamp((sw-w)/2+d+12,0,sw-w-8),.y=clamp((sh-h-60)/2+d,0,sh-h-63),.w=w,.h=h};
  order[count++]=id;
 }
 raise_window(id);
 char s[72];fmt(s,sizeof s,"Open %s / file %d",titles[id],file);trace(s);
 event(id,EV_OPEN,file,fresh,0);
}
static int suffix(const char*s,const char*end){
 int n=(int)strlen(s)-(int)strlen(end);return n>=0&&ieq(s+n,end);
}
static int appid(const char*s){
 for(int i=0;i<NATIVE;i++)if(ieq(s,names[i])||ieq(s,titles[i]))return i;
 if(ieq(s,"cmd"))return DOS;
 if(ieq(s,"notepad"))return NOTES;
 if(ieq(s,"explorer"))return FILES;
 if(ieq(s,"qbasic"))return BASIC;
 if(ieq(s,"taskmgr"))return TASKS;
 return -1;
}
int open_file(int f){
 if(f<0||f>=MAX_FILES||!files[f].used)return 0;
 const char*n=files[f].name;
 int i=NOTES;
 if(files[f].dir)i=f==RECYCLE?BIN:FILES;
 else if(suffix(n,".app"))i=appid((const char*)fs_data(f));
 else if(suffix(n,".ink")||suffix(n,".bmp"))i=PAINT;
 else if(suffix(n,".seq"))i=PULSE;
 else if(suffix(n,".bas")||suffix(n,".ibc"))i=BASIC;
 else if(suffix(n,".bat"))i=DOS;
 else if(suffix(n,".exe")||suffix(n,".com"))i=NATIVE;
 else if(suffix(n,".dll"))i=-1;
 if(i<0)return 0;
 launch(i,f);return 1;
}
static int soaking;
static u32 start_at,next_frame,next_report,frames,stall,prior_tick;
static const int loads[]={AURORA,BASIC,FILES,RELAY};
static void soak_stop(const char*why){
 soaking=0;trace(why);status(why);
}
static int soak_start(void){
 if(soaking){soak_stop("Workload stopped by operator");return 1;}
 int orbit=fs_find(APPS,"Orbit.ibc");
 if(orbit<0||win[BASIC].open){status("Close BASIC and check Apps for Orbit.ibc");return 1;}
 for(int j=0;j<LEN(loads);j++)launch(loads[j],loads[j]==BASIC?orbit:-1);
 start_at=next_frame=next_report=prior_tick=ticks;
 frames=stall=0;soaking=1;
 trace("SOAK started, nominal 72 hours");
 status("Workload started. Alt+R, soak stops it.");
 return 1;
}
static void workload(void){
 if(!soaking)return;
 u32 now=ticks,age=now-start_at;
 if(now-prior_tick>stall)stall=now-prior_tick;
 prior_tick=now;
 for(int i=0;i<LEN(loads);i++)if(!app_open(loads[i])){soak_stop("SOAK interrupted: workload window closed");return;}
 if((i32)(now-next_report)>=0||age>=25920000){
  char s[128];
  fmt(s,128,"SOAK ticks=%u moves=%u switches=%u monitor=%u gap=%u faults=%d",age,frames,switches,heartbeats,stall,log_count(2));
  trace(s);next_report=now+6000;
 }
 if(age>=25920000){soak_stop("SOAK elapsed. Review serial evidence.");return;}
 if((i32)(now-next_frame)<0||drag>=0||capture>=0||menu)return;
 next_frame=now+10;
 int id=loads[(frames/50)%LEN(loads)];
 Window*v=win+id;
 if(!v->max&&!v->mini){
  v->x=(frames*7)%(sw-v->w-7);
  v->y=(frames*3)%(sh-v->h-62);
 }
 if(frames%50==0&&top()!=POWER&&top()!=RUN)raise_window(id);
 frames++;dirty();
}
int run(const char*s){
 if(!s||!*s)return 0;
 if(ieq(s,"soak"))return soak_start();
 int id=appid(s);if(id>=0){launch(id,-1);return 1;}
 if(strlen(s)>=7&&!memcmp(s,"import ",7)){
  int f=fat_import(s+7,DOCS);status(fat_status());
  if(f>=0)launch(FILES,f);
  return f>=0;
 }
 int dirs[]={ROOT,DOCS,APPS,WINAPPS};
 for(int i=0;i<4;i++){
  int f=fs_resolve(dirs[i],s);if(f>=0)return open_file(f);
 }
 return 0;
}
static void maximize(int i){
 Window*v=&win[i];if(i==ABOUT||i==RUN||i==POWER||i==THEMES)return;
 if(v->max){v->x=v->oldx;v->y=v->oldy;v->w=v->oldw;v->h=v->oldh;}
 else{v->oldx=v->x;v->oldy=v->y;v->oldw=v->w;v->oldh=v->h;v->x=v->y=0;v->w=sw-8;v->h=sh-63;}
 v->max^=1;dirty();
}
static void infinity(int x,int y,int s,u32 color){
 static const int xs[]={0,1,3,6,8,14,16,19,21,22,22,21,19,16,14,8,6,3,1,0,0};
 static const int ys[]={5,3,1,1,2,8,9,9,7,5,4,2,0,0,1,7,8,8,6,4,5};
 for(int i=1;i<LEN(xs);i++){
  int x0=xs[i-1],y0=ys[i-1],x1=xs[i],y1=ys[i];
  for(int k=0;k<=12;k++)rect(x+(x0*12+(x1-x0)*k)*s/12,y+(y0*12+(y1-y0)*k)*s/12,s+1,s+1,color);
 }
}
static void icon(int id,int x,int y){
 #define R(a,b,w,h,c) rect(x+(a),y+(b),w,h,c)
 if(id==FILES){
  R(1,4,14,5,BLACK);R(2,5,11,5,0xffe397);R(0,8,31,21,BLACK);R(1,9,29,19,0xffcc42);
  R(4,6,22,14,BLACK);R(5,7,20,12,WHITE);R(7,9,15,1,0x999999);R(7,11,12,1,0x999999);
  R(2,14,30,15,BLACK);R(3,15,28,13,0xffdc63);R(3,15,27,2,0xfff8bd);R(3,27,27,1,0xc68024);
 }else if(id==BIN){
  R(5,8,22,21,BLACK);R(6,8,20,20,WHITE);R(8,8,17,20,0xcccccc);
  for(int i=9;i<25;i+=4)R(i,10,2,16,0x666666);
  R(10,2,12,5,BLACK);R(11,3,10,3,FACE);R(3,5,26,5,BLACK);R(4,6,24,3,WHITE);
  R(9,13,14,11,WHITE);infinity(x+5,y+13,1,0x008740);
 }else if(id==DOS||id==WEB||id==AURORA){
  R(10,23,12,6,BLACK);R(5,28,22,3,BLACK);R(6,28,19,2,FACE);R(11,23,9,5,FACE);
  R(0,1,32,24,BLACK);R(1,2,30,21,FACE);R(2,2,28,1,WHITE);R(4,5,24,15,id==DOS?BLACK:NAVY);
  if(id==DOS){glyph(x+5,y+4,'>',WHITE);R(14,16,7,1,WHITE);}
  else infinity(x+4,y+7,1,id==WEB?0x62e5ff:0xf66bff);
 }else if(id==PAINT){
  R(1,3,28,25,BLACK);R(2,4,26,23,WHITE);R(4,6,22,14,0x85d6ff);R(4,18,22,7,0x2c9849);R(6,8,5,5,0xffdd00);
  for(int i=0;i<21;i++){R(9+i,26-i,4,4,BLACK);R(10+i,26-i,2,3,i<5?0xcc2436:0xffcc43);}
 }else{
  R(4,2,24,29,BLACK);R(5,3,22,27,WHITE);R(5,3,22,5,id==BASIC?0x3861cc:id==PULSE?0x9f206e:0x01838c);
  for(int i=7;i<26;i+=4)R(i,0,2,5,BLACK);
  if(id==NOTES){for(int j=11;j<28;j+=4)R(8,j,15,1,0x688398);}
  else if(id==PULSE){R(13,12,10,2,BLACK);R(13,12,2,13,BLACK);R(21,12,2,10,BLACK);R(9,23,6,4,BLACK);R(17,20,6,4,BLACK);}
  else if(id==BASIC)text(x+8,y+11,"B+",NAVY);
  else{R(9,12,14,14,0x11445e);R(11,14,4,4,0x6affed);R(17,20,4,4,0xffcf45);}
 }
 #undef R
}
static void home(int ev,int a,int b){
 const int ids[]={FILES,BASIC,DOS,THEMES};
 if(ev==EV_DRAW){
  rect(8,8,422,190,WHITE);rect(8,8,119,190,0x001247);
  for(int i=0;i<105;i++)pixel(12+(i*i*7+i*31)%108,10+((i*97)%184),i%4?0x5582be:WHITE);
  infinity(22,84,4,0x006c9f);infinity(22,80,4,0x5cfff0);
  text(36,146,"I N F 95",WHITE);
  text(146,25,"Welcome to Infinity 95",accent);
  line(146,50,408,50,0xb9c6d2);
  text(146,66,"Open a tool to get started.",BLACK);
  for(int j=0;j<4;j++){
   int x=143+j%2*134,y=96+j/2*43;
   button(x,y,127,35,names[ids[j]],0);
  }
  text(12,217,"F12  Start    Alt+Tab  Switch",BLACK);button(323,211,104,30,"Close",0);
 }else if(ev==EV_DOWN){
  if(b>=211&&a>=323)close_app(ABOUT);
  for(int j=0;j<4;j++){
   int x=143+j%2*134,y=96+j/2*43;
   if(a>=x&&a<x+127&&b>=y&&b<y+35){close_app(ABOUT);launch(ids[j],-1);}
  }
 }else if(ev==EV_KEY&&(a==27||a==13))close_app(ABOUT);
}
static void shutdown(int restart){
 trace("Finishing session");user_stop(0);
 int ok=persist_save();
 origin(0,0,sw,sh);rect(0,0,sw,sh,BLACK);
 text(36,sh/2-32,ok?"Volume saved.":"No volume saved. RAM session ends here.",0xfeb444);
 text(36,sh/2,restart?"Restarting...":"It is safe to switch off this computer.",0xfeb444);
 present();power(restart);
#ifndef HOST
 for(;;)__asm__ volatile("cli;hlt");
#endif
}
static int edit(char*s,int cap,int k){
 int n=strlen(s);
 if(k==8&&n){s[n-1]=0;return 1;}
 if(k>=32&&k<=126&&n<cap-1){s[n]=k;s[n+1]=0;return 1;}
 return 0;
}
static void system_event(EVENT_ARGS){
 char s[144];
 if(id==ABOUT){home(ev,a,b);return;}
 if(ev==EV_KEY&&a==27){close_app(id);return;}
 if(id==POWER){
  if(ev==EV_DRAW){
   text(18,14,"End your Infinity 95 session?",BLACK);
   text(18,42,"RAM files are lost without a data volume.",0x802020);
   text(18,62,"Save any open documents first.",BLACK);
   button(18,102,123,29,"Shut down",0);button(147,102,115,29,"Restart",0);button(268,102,115,29,"Cancel",0);
  }
  if(ev==EV_DOWN&&b>=102&&b<131){
   if(a>=18&&a<141)shutdown(0);
   if(a>=147&&a<262)shutdown(1);
   if(a>=268&&a<383)close_app(id);
  }
 }else if(id==RUN){
  if(ev==EV_OPEN)command[0]=runmsg[0]=0;
  if(ev==EV_DRAW){
   text(16,12,"Type an app name or file path.",BLACK);bevel(15,39,w-30,28,1);rect(17,41,w-34,24,WHITE);
   int off=clamp((int)strlen(command)-43,0,128);
   text(21,45,command+off,BLACK);rect(22+strlen(command+off)*8,45,1,16,BLACK);
   text(16,74,runmsg,0x990000);button(180,102,99,30,"OK",0);button(287,102,99,30,"Cancel",0);
  }
  if(ev==EV_KEY)edit(command,sizeof command,a);
  if(ev==EV_DOWN&&a>=287&&b>=102)close_app(id);
  if((ev==EV_KEY&&a==13)||(ev==EV_DOWN&&b>=102&&a>=180&&a<279)){
   if(run(command)){if(appid(command)!=RUN)close_app(id);}
   else copy(runmsg,"Cannot open this name. Try Files or DOS.",64);
  }
 }else if(id==THEMES){
  if(ev==EV_DRAW)text(14,8,"Choose a desktop and title bar color",BLACK);
  for(int i=0;i<6;i++){
   int x=12+(i%3)*130,y=36+i/3*81;
   if(ev==EV_DRAW){
    bevel(x,y,123,73,i==theme);rect(x+7,y+6,109,39,wall[i]);bevel(x+30,y+12,60,26,0);rect(x+33,y+15,54,8,inks[i]);
    text(x+13,y+49,skins[i],BLACK);
   }
   if(ev==EV_DOWN&&a>=x&&a<x+123&&b>=y&&b<y+73){theme=i;accent=inks[i];reg_set("Desktop.Theme",skins[i]);}
  }
 }else if(id==TASKS){
  tasksel=clamp(tasksel,0,count-1);
  int rows=(h-99)/18,start=clamp(tasksel-rows+1,0,count);
  if(ev==EV_DRAW){
   fmt(s,144,"Uptime %us   Switches %u   Pages %u",ticks/100,switches,demand);text(10,7,s,BLACK);
   fmt(s,144,"Watchdog %u   Jobs %d   PE/COM %s",heartbeats,count,user_state==1?"running":"idle");text(10,26,s,BLACK);
   bevel(8,49,w-16,h-95,1);rect(10,51,w-20,h-99,WHITE);
   for(int j=0;j<rows&&start+j<count;j++){
    int i=start+j,y=52+j*18;
    if(i==tasksel)rect(11,y,w-22,18,accent);
    text(16,y,titles[order[i]],i==tasksel?WHITE:BLACK);
    text(w-136,y,win[order[i]].mini?"Minimized":"Open",i==tasksel?WHITE:BLACK);
   }
   button(w-258,h-36,118,28,"Switch to",0);button(w-132,h-36,122,28,"End task",0);
  }
  if(ev==EV_WHEEL)tasksel=clamp(tasksel+a,0,count-1);
  if(ev==EV_KEY&&(a==K_UP||a==K_DOWN))tasksel=clamp(tasksel+(a==K_DOWN?1:-1),0,count-1);
  if(ev==EV_DOWN&&b>=52&&b<52+rows*18)tasksel=clamp(start+(b-52)/18,0,count-1);
  if((ev==EV_KEY&&a==K_DEL)||(ev==EV_DOWN&&b>=h-36&&a>=w-132))close_app(order[tasksel]);
  else if((ev==EV_KEY&&a==13)||(ev==EV_DOWN&&b>=h-36&&a>=w-258))raise_window(order[tasksel]);
 }else if(id==LOGS){
  if(ev==EV_DOWN&&b<32&&a>=0&&a<306){logtype=a/102;scroll=0;}
  if(ev==EV_WHEEL)scroll-=a;
  if(ev==EV_KEY)scroll+=a==K_PGUP?10:a==K_PGDN?-10:a==K_UP?1:a==K_DOWN?-1:0;
  int rows=(h-42)/16,n=log_count(logtype);
  scroll=clamp(scroll,0,n>rows?n-rows:0);
  if(ev==EV_DRAW){
   for(int i=0;i<3;i++)button(4+i*102,4,98,26,i==0?"System":i==1?"DOS":"Faults",logtype==i);
   rect(5,35,w-10,h-40,0x071a23);int first=clamp(n-rows-scroll,0,n);
   for(int i=0;i<rows&&first+i<n;i++)text(9,38+16*i,log_line(logtype,first+i),0xb9ffda);
  }
 }
}
static void frame(int i,int focus){
 Window*v=win+i;int x=v->x,y=v->y,w=v->w,h=v->h;
 origin(0,0,sw,sh-32);
 bevel(x,y,w+8,h+31,0);
 rect(x+4,y+4,w,21,focus?accent:0x747474);
 infinity(x+8,y+9,1,focus?0x78ffff:WHITE);
 text(x+38,y+6,titles[i],WHITE);
 for(int j=0;j<3;j++){
  int z=x+w-16-j*20;
  bevel(z,y+6,18,17,0);
  if(j==0){for(int k=0;k<2;k++){line(z+5+k,y+10,z+12+k,y+18,BLACK);line(z+5+k,y+18,z+12+k,y+10,BLACK);}}
  if(j==1){rect(z+4,y+10,10,9,BLACK);rect(z+5,y+12,8,6,FACE);}
  if(j==2)rect(z+4,y+17,9,2,BLACK);
 }
 origin(x+4,y+27,w,h);rect(0,0,w,h,FACE);event(i,EV_DRAW,0,0,0);
}
static int results[APP_COUNT+MAX_FILES],nr;
static void search(void){
 nr=0;
 for(int j=0;j<LEN(apps);j++){
  int i=apps[j];
  if(contains(names[i],query)||contains(titles[i],query))results[nr++]=i;
 }
 if(query[0])for(int f=1;f<MAX_FILES;f++)if(files[f].used&&files[f].parent!=RECYCLE&&contains(files[f].name,query))results[nr++]=APP_COUNT+f;
 selection=clamp(selection,0,nr?nr-1:0);
}
static void toggle(void){menu=!menu;query[0]=0;selection=0;search();dirty();}
static void choose(void){
 search();
 if(!nr){status("No matching tool or file");return;}
 int i=results[selection];menu=0;
 if(i<APP_COUNT)launch(i,-1);else open_file(i-APP_COUNT);
}
static int menu_y(void){return sh-32-17*22-44;}
static void startmenu(void){
 search();
 int y=menu_y();bevel(2,y,259,sh-32-y,0);
 rect(5,y+3,26,sh-38-y,0x707070);
 char label[]="INFINITY 95";for(int i=0;label[i];i++)glyph(14,sh-225+i*16,label[i],WHITE);
 bevel(36,y+6,219,28,1);rect(38,y+8,215,24,WHITE);
 text(42,y+12,*query?query+clamp((int)strlen(query)-24,0,63):"Search apps and files...",*query?BLACK:0x737373);
 if(!nr)text(46,y+44,"No results",BLACK);
 int off=selection>=17?selection-16:0;
 for(int j=0;j<17&&j+off<nr;j++){
  int i=results[j+off],p=y+39+j*22,sel=j+off==selection;
  if(sel)rect(33,p,224,22,accent);
  rect(40,p+4,15,14,BLACK);rect(41,p+5,13,12,i>=APP_COUNT?0xffdf80:0xe8eeee);
  rect(41,p+5,13,4,i>=APP_COUNT?0xda9933:inks[(i+1)%6]);
  char s[24];copy(s,i<APP_COUNT?titles[i]:files[i-APP_COUNT].name,sizeof s);
  text(62,p+3,s,sel?WHITE:BLACK);
 }
}
static void cursor(void){
 for(int j=0;j<18;j++){
  int n=j<=12?j:5;
  if(j<=12){rect(mx,my+j,n+1,1,BLACK);if(j>1&&j<12)rect(mx+1,my+j,n-1,1,WHITE);}
  if(j>10){int x=mx+4+(j-10)/2;rect(x,my+j,5,1,BLACK);if(j<17)rect(x+1,my+j,3,1,WHITE);}
 }
}
static int task_width(void){return count?clamp((sw-168)/count,23,134):134;}
static void bar(void){
 int y=sh-32;rect(0,y,sw,32,FACE);rect(0,y,sw,1,WHITE);
 bevel(3,y+4,80,25,menu);infinity(9,y+11,1,accent);text(36,y+8,"Start",BLACK);
 int tw=task_width(),j=0;
 for(int i=0;i<APP_COUNT;i++)if(win[i].open){
  int x=88+j++*tw;bevel(x,y+4,tw-3,25,i==top());
  if(i==top())rect(x+2,y+6,tw-7,21,0xdfdfdf);
  clip(x+4,y+6,tw-11,20);text(x+6,y+8,names[i],BLACK);clip(0,0,sw,sh);
 }
 char s[16];fmt(s,sizeof s,"%02d:%02d",seconds/3600%24,seconds/60%60);
 bevel(sw-75,y+4,72,25,1);text(sw-59,y+8,s,BLACK);
 if(*notice){
  int w=clamp((int)strlen(notice)*8+14,20,sw-8);
  rect(4,y-29,w,26,BLACK);rect(5,y-28,w-2,24,0xffffd2);text(11,y-24,notice,BLACK);
 }
}
static void icon_xy(int i,int*x,int*y){
 int rows=(sh-40)/72;*x=40+(i/rows)*76;*y=12+(i%rows)*72;
}
void render(void){
 origin(0,0,sw,sh);rect(0,0,sw,sh,wall[theme]);
 for(int j=0;j<LEN(desktop);j++){
  int i=desktop[j],x,y;icon_xy(j,&x,&y);
  icon(i,x-16,y);x-=(int)strlen(names[i])*4;
  text(x+1,y+38,names[i],0x143439);text(x,y+37,names[i],WHITE);
 }
 int focused=top();
 for(int j=0;j<count;j++)if(!win[order[j]].mini)frame(order[j],order[j]==focused);
 origin(0,0,sw,sh);bar();if(menu)startmenu();cursor();
}
void input_key(int k,int mods){
 dirty();
 if(k==K_F12||(k==27&&(mods&CTRL))){toggle();return;}
 if(k==K_DEL&&(mods&CTRL)&&(mods&ALT)){launch(TASKS,-1);return;}
 if(k==9&&(mods&ALT)&&count>1){raise_window(order[count-2]);return;}
 if((mods&ALT)&&k==K_F4){if(top()>=0)close_app(top());else launch(POWER,-1);return;}
 if((mods&ALT)&&(k=='r'||k=='R')){launch(RUN,-1);return;}
 if(menu){
  if(k==27){menu=0;return;}
  if(k==13){choose();return;}
  if(k==K_DOWN&&selection+1<nr)selection++;
  if(k==K_UP&&selection>0)selection--;
  if(edit(query,sizeof query,k)){selection=0;search();}
  return;
 }
 int i=top();if(i>=0)event(i,EV_KEY,k,mods,0);
 else if(k==13)toggle();
}
void input_mouse(int x,int y,int mask,int wheel){
 int prev=buttons;buttons=mask;mx=x=clamp(x,0,sw-1);my=y=clamp(y,0,sh-1);dirty();
 int down=mask&&!prev;
 if(capture>=0){
  int id=capture;Window*v=win+id;
  if(!mask)capture=-1;
  event(id,mask?EV_MOVE:EV_UP,x-v->x-4,y-v->y-27,mask);return;
 }
 if(drag>=0){
  Window*v=win+drag;
  v->x=clamp(x-dx,0,sw-v->w-8);v->y=clamp(y-dy,0,sh-v->h-63);
  if(!mask)drag=-1;
  return;
 }
 if(!down&&!wheel)return;
 if(y>=sh-32){
  if(x<84&&down){toggle();return;}
  menu=0;
  if(x>=88&&down){
   for(int i=0,j=0;i<APP_COUNT;i++)if(win[i].open&&j++==(x-88)/task_width()){
    if(i==top())win[i].mini=1;else raise_window(i);break;
   }
  }
  return;
 }
 if(menu){
  if(wheel&&nr)selection=clamp(selection+wheel,0,nr-1);
  if(!down)return;
  int yy=y-menu_y();
  if(x>=2&&x<260&&yy>=0){
   if(yy>=39){int j=(yy-39)/22+(selection>=17?selection-16:0);if(j<nr){selection=j;choose();}}
  }else menu=0;
  return;
 }
 for(int j=count-1;j>=0;j--){
  int i=order[j];Window*v=&win[i];
  int rx=x-v->x,ry=y-v->y;
  if(v->mini||rx<0||ry<0||rx>=v->w+8||ry>=v->h+31)continue;
  if(wheel){event(i,EV_WHEEL,wheel,0,0);return;}
  raise_window(i);
  if(ry<26){
   if(rx>=v->w-16)close_app(i);
   else if(rx>=v->w-36)maximize(i);
   else if(rx>=v->w-56)v->mini=1;
   else if(!v->max){drag=i;dx=rx;dy=ry;}
  }else if(rx>=4&&rx<v->w+4&&ry>=27&&ry<v->h+27){
   capture=i;event(i,EV_DOWN,rx-4,ry-27,mask);
  }
  return;
 }
 if(down){
  for(int j=0;j<LEN(desktop);j++){
   int ix,iy;icon_xy(j,&ix,&iy);
   if(x>=ix-33&&x<ix+33&&y>=iy&&y<iy+58){launch(desktop[j],-1);return;}
  }
  if(mask&2)launch(THEMES,-1);
 }
}
#ifndef HOST
static int rtc(int i){outb(0x70,i);return inb(0x71);}
static int decode(int v,int b){return b&4?v:(v&15)+10*(v>>4);}
static int time_of_day(void){
 int b=rtc(11),hh=rtc(4),mm=rtc(2),ss=rtc(0),h=decode(hh&127,b);
 if(!(b&2))h=h%12+12*(hh>>7);
 return (h*3600+decode(mm,b)*60+decode(ss,b))%86400;
}
#endif
void ui_tick(void){
 workload();
 if(ticks-clockat>=100){clockat+=100;seconds=(seconds+1)%86400;dirty();}
 if(*notice&&(i32)(ticks-expiry)>=0){notice[0]=0;dirty();}
 for(int i=0;i<APP_COUNT;i++)if(win[i].open)event(i,EV_TICK,0,0,0);
}
extern const u8 ne_demo[],ne_end[];
extern const u8 demo_start[],demo_end[],dll_start[],dll_end[],com_start[],com_end[];
static void seed(int d,const char*n,const void*s,int len){
 int f=fs_create(d,n,0);if(f>=0)fs_write(f,s,len);
}
void ui_init(void){
 fs_init();
 if(!persist_load()){
  basic_init();
  seed(WINAPPS,"Demo.exe",demo_start,demo_end-demo_start);
  seed(WINAPPS,"Orbit16.exe",ne_demo,ne_end-ne_demo);
  seed(WINAPPS,"Greeting.dll",dll_start,dll_end-dll_start);
  seed(APPS,"Hello.com",com_start,com_end-com_start);
  static const char help[]="Infinity 95\n===========\nF12 opens Start. Type to search.\nAlt+R opens Run. Alt+Tab switches apps.\nCtrl+Alt+Del opens Tasks. Alt+F4 closes.\nRight-click the desktop for themes.\n\nTry Rain.ibc, Demo.exe and Hello.com.\nUse F1 in BASIC and DOS for help.\nFiles are in RAM unless a dedicated data\nvolume is present. Save documents first.\n";
  seed(DOCS,"Welcome.txt",help,sizeof help-1);
 }
 for(int i=0;i<6;i++)if(ieq(reg_get("Desktop.Theme"),skins[i])){theme=i;accent=inks[i];}
#ifndef HOST
 seconds=time_of_day();
#endif
 clockat=ticks;
 launch(ABOUT,-1);
}
